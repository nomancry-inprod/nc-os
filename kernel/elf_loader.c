#include "ncos.h"

/*
 * NC-OS Minimal ELF64 Validator & Loader + Embedded Ring-3 Agent Builder
 * Strictly validates ELF64 header, x86_64 machine type, and PT_LOAD bounds.
 */

#define ELF_CLASS_64 2U
#define ELF_DATA_LE  1U
#define ET_EXEC      2U
#define EM_X86_64    62U
#define PT_LOAD      1U

typedef struct __attribute__((packed)) {
    uint8_t  e_ident[16];
    uint16_t e_type;
    uint16_t e_machine;
    uint32_t e_version;
    uint64_t e_entry;
    uint64_t e_phoff;
    uint64_t e_shoff;
    uint32_t e_flags;
    uint16_t e_ehsize;
    uint16_t e_phentsize;
    uint16_t e_phnum;
    uint16_t e_shentsize;
    uint16_t e_shnum;
    uint16_t e_shstrndx;
} elf64_ehdr_t;

typedef struct __attribute__((packed)) {
    uint32_t p_type;
    uint32_t p_flags;
    uint64_t p_offset;
    uint64_t p_vaddr;
    uint64_t p_paddr;
    uint64_t p_filesz;
    uint64_t p_memsz;
    uint64_t p_align;
} elf64_phdr_t;

#define USER_ARENA_SIZE 16384U
static uint8_t g_user_arena[USER_ARENA_SIZE] __attribute__((aligned(4096)));

uint64_t elf_user_arena_base(void) {
    return (uint64_t)(uintptr_t)&g_user_arena[0];
}

bool elf64_load_into_arena(const uint8_t *img, size_t img_len, uint64_t *out_entry) {
    elf64_ehdr_t eh;
    uint64_t arena_lo = (uint64_t)(uintptr_t)&g_user_arena[0];
    uint64_t arena_hi = arena_lo + USER_ARENA_SIZE;
    uint16_t i;
    bool loaded_any = false;

    if (!img || !out_entry || img_len < sizeof(elf64_ehdr_t)) {
        return false;
    }

    kmemcpy(&eh, img, sizeof(eh));
    if (eh.e_ident[0] != 0x7FU || eh.e_ident[1] != 'E' ||
        eh.e_ident[2] != 'L'  || eh.e_ident[3] != 'F') {
        return false;
    }
    if (eh.e_ident[4] != ELF_CLASS_64 || eh.e_ident[5] != ELF_DATA_LE) {
        return false;
    }
    if (eh.e_type != ET_EXEC || eh.e_machine != EM_X86_64) {
        return false;
    }
    if (eh.e_phnum == 0U || eh.e_phnum > 16U || eh.e_phentsize != sizeof(elf64_phdr_t)) {
        return false;
    }
    if (eh.e_phoff > img_len || (size_t)eh.e_phnum * sizeof(elf64_phdr_t) > img_len - (size_t)eh.e_phoff) {
        return false;
    }

    kmemset(g_user_arena, 0, sizeof(g_user_arena));

    for (i = 0; i < eh.e_phnum; i++) {
        elf64_phdr_t ph;
        size_t ph_off = (size_t)eh.e_phoff + (size_t)i * sizeof(elf64_phdr_t);
        kmemcpy(&ph, img + ph_off, sizeof(ph));

        if (ph.p_type != PT_LOAD) {
            continue;
        }
        if (ph.p_memsz < ph.p_filesz) {
            return false;
        }
        if (ph.p_offset > img_len || ph.p_filesz > img_len - ph.p_offset) {
            return false;
        }
        if (ph.p_vaddr >= VMM_USER_VADDR && ph.p_vaddr < VMM_USER_VADDR + USER_ARENA_SIZE &&
            ph.p_memsz <= (VMM_USER_VADDR + USER_ARENA_SIZE) - ph.p_vaddr) {
            size_t off = (size_t)(ph.p_vaddr - VMM_USER_VADDR);
            if (ph.p_filesz > 0U) {
                kmemcpy(&g_user_arena[off], img + ph.p_offset, (size_t)ph.p_filesz);
            }
        } else if (ph.p_vaddr >= arena_lo && ph.p_vaddr < arena_hi &&
                   ph.p_memsz <= arena_hi - ph.p_vaddr) {
            if (ph.p_filesz > 0U) {
                kmemcpy((void *)(uintptr_t)ph.p_vaddr, img + ph.p_offset, (size_t)ph.p_filesz);
            }
        } else {
            return false;
        }
        loaded_any = true;
    }

    if (!loaded_any) {
        return false;
    }
    if (!((eh.e_entry >= VMM_USER_VADDR && eh.e_entry < VMM_USER_VADDR + USER_ARENA_SIZE) ||
          (eh.e_entry >= arena_lo && eh.e_entry < arena_hi))) {
        return false;
    }

    *out_entry = eh.e_entry;
    return true;
}

/*
 * Builds a genuine x86_64 ELF64 binary that runs in Ring-3 (CPL=3):
 *   1. Reads CS into rdi (`mov %cs, %ax; and $3, %eax`) -> verifies CPL == 3
 *   2. Calls int $0x80 SYS_PRINT (rax=5, rdi=msg_addr)
 *   3. Calls int $0x80 SYS_EXIT  (rax=6, rdi=40 + cpl) -> exits with 43 if Ring-3!
 */
size_t elf64_build_ring3_demo(uint8_t *out_buf, size_t cap) {
    elf64_ehdr_t eh;
    elf64_phdr_t ph;
    uint64_t load_addr = VMM_USER_VADDR;
    static const char msg[] = "[ring3-elf] hello from Ring-3 user-mode via int 0x80!\n";
    uint8_t code[64];
    size_t pos = 0U;
    uint64_t msg_vaddr = load_addr + 64U;
    size_t code_and_data_sz = 64U + sizeof(msg);
    size_t payload_off = sizeof(elf64_ehdr_t) + sizeof(elf64_phdr_t);
    size_t total = payload_off + code_and_data_sz;

    if (!out_buf || cap < total) {
        return 0U;
    }

    /* Emit real x86_64 machine code:
     *   b8 05 00 00 00           mov $5, %eax          (SYS_PRINT)
     *   48 bf <8-byte msg_vaddr> movabs $msg_vaddr, %rdi
     *   cd 80                    int $0x80
     *   8c c8                    mov %cs, %eax
     *   83 e0 03                 and $3, %eax          (CPL = CS & 3 -> 3 in Ring-3!)
     *   83 c0 28                 add $40, %eax         (40 + 3 = 43)
     *   48 89 c7                 mov %rax, %rdi
     *   b8 06 00 00 00           mov $6, %eax          (SYS_EXIT)
     *   cd 80                    int $0x80
     *   eb fe                    jmp .
     */
    kmemset(code, 0x90, sizeof(code));
    code[pos++] = 0xB8U; code[pos++] = 0x05U; code[pos++] = 0x00U; code[pos++] = 0x00U; code[pos++] = 0x00U;
    code[pos++] = 0x48U; code[pos++] = 0xBFU;
    kmemcpy(&code[pos], &msg_vaddr, 8U);
    pos += 8U;
    code[pos++] = 0xCDU; code[pos++] = 0x80U;
    code[pos++] = 0x8CU; code[pos++] = 0xC8U;
    code[pos++] = 0x83U; code[pos++] = 0xE0U; code[pos++] = 0x03U;
    code[pos++] = 0x83U; code[pos++] = 0xC0U; code[pos++] = 0x28U;
    code[pos++] = 0x48U; code[pos++] = 0x89U; code[pos++] = 0xC7U;
    code[pos++] = 0xB8U; code[pos++] = 0x06U; code[pos++] = 0x00U; code[pos++] = 0x00U; code[pos++] = 0x00U;
    code[pos++] = 0xCDU; code[pos++] = 0x80U;
    code[pos++] = 0xEBU; code[pos++] = 0xFEU;

    kmemset(&eh, 0, sizeof(eh));
    eh.e_ident[0]  = 0x7FU;
    eh.e_ident[1]  = 'E';
    eh.e_ident[2]  = 'L';
    eh.e_ident[3]  = 'F';
    eh.e_ident[4]  = ELF_CLASS_64;
    eh.e_ident[5]  = ELF_DATA_LE;
    eh.e_ident[6]  = 1U;
    eh.e_type      = ET_EXEC;
    eh.e_machine   = EM_X86_64;
    eh.e_version   = 1U;
    eh.e_entry     = load_addr;
    eh.e_phoff     = sizeof(elf64_ehdr_t);
    eh.e_ehsize    = (uint16_t)sizeof(elf64_ehdr_t);
    eh.e_phentsize = (uint16_t)sizeof(elf64_phdr_t);
    eh.e_phnum     = 1U;

    kmemset(&ph, 0, sizeof(ph));
    ph.p_type   = PT_LOAD;
    ph.p_flags  = 5U; /* PF_R | PF_X */
    ph.p_offset = payload_off;
    ph.p_vaddr  = load_addr;
    ph.p_paddr  = load_addr;
    ph.p_filesz = code_and_data_sz;
    ph.p_memsz  = code_and_data_sz;
    ph.p_align  = 4096U;

    kmemcpy(out_buf, &eh, sizeof(eh));
    kmemcpy(out_buf + sizeof(eh), &ph, sizeof(ph));
    kmemcpy(out_buf + payload_off, code, sizeof(code));
    kmemcpy(out_buf + payload_off + 64U, msg, sizeof(msg));
    return total;
}

/*
 * Builds a second standalone Ring-3 ELF64 binary linked at VMM_USER_VADDR (0x40000000)
 * suitable for storing on NCFS disk and running via `exec`:
 *   1. Calls int $0x80 SYS_PRINT (rax=5, rdi=0x40000040)
 *   2. Calls int $0x80 SYS_ACTIVE_TASKS (rax=3) -> returns live task count in rax
 *   3. Calls int $0x80 SYS_EXIT (rax=6, rdi=70 + active_tasks)
 */
size_t elf64_build_ring3_probe(uint8_t *out_buf, size_t cap) {
    elf64_ehdr_t eh;
    elf64_phdr_t ph;
    uint64_t load_addr = VMM_USER_VADDR;
    static const char msg[] = "[ring3-probe] loaded from NCFS disk -> querying kernel via int 0x80!\n";
    uint8_t code[64];
    size_t pos = 0U;
    uint64_t msg_vaddr = load_addr + 64U;
    size_t code_and_data_sz = 64U + sizeof(msg);
    size_t payload_off = sizeof(elf64_ehdr_t) + sizeof(elf64_phdr_t);
    size_t total = payload_off + code_and_data_sz;

    if (!out_buf || cap < total) {
        return 0U;
    }

    /* Machine code:
     *   b8 05 00 00 00           mov $5, %eax         (SYS_PRINT)
     *   48 bf <msg_vaddr>        movabs $msg, %rdi
     *   cd 80                    int $0x80
     *   b8 03 00 00 00           mov $3, %eax         (SYS_ACTIVE_TASKS)
     *   cd 80                    int $0x80
     *   83 c0 46                 add $70, %eax        (70 + tasks)
     *   48 89 c7                 mov %rax, %rdi
     *   b8 06 00 00 00           mov $6, %eax         (SYS_EXIT)
     *   cd 80                    int $0x80
     *   eb fe                    jmp .
     */
    kmemset(code, 0x90, sizeof(code));
    code[pos++] = 0xB8U; code[pos++] = 0x05U; code[pos++] = 0x00U; code[pos++] = 0x00U; code[pos++] = 0x00U;
    code[pos++] = 0x48U; code[pos++] = 0xBFU;
    kmemcpy(&code[pos], &msg_vaddr, 8U);
    pos += 8U;
    code[pos++] = 0xCDU; code[pos++] = 0x80U;
    code[pos++] = 0xB8U; code[pos++] = 0x03U; code[pos++] = 0x00U; code[pos++] = 0x00U; code[pos++] = 0x00U;
    code[pos++] = 0xCDU; code[pos++] = 0x80U;
    code[pos++] = 0x83U; code[pos++] = 0xC0U; code[pos++] = 0x46U;
    code[pos++] = 0x48U; code[pos++] = 0x89U; code[pos++] = 0xC7U;
    code[pos++] = 0xB8U; code[pos++] = 0x06U; code[pos++] = 0x00U; code[pos++] = 0x00U; code[pos++] = 0x00U;
    code[pos++] = 0xCDU; code[pos++] = 0x80U;
    code[pos++] = 0xEBU; code[pos++] = 0xFEU;

    kmemset(&eh, 0, sizeof(eh));
    eh.e_ident[0]  = 0x7FU;
    eh.e_ident[1]  = 'E';
    eh.e_ident[2]  = 'L';
    eh.e_ident[3]  = 'F';
    eh.e_ident[4]  = ELF_CLASS_64;
    eh.e_ident[5]  = ELF_DATA_LE;
    eh.e_ident[6]  = 1U;
    eh.e_type      = ET_EXEC;
    eh.e_machine   = EM_X86_64;
    eh.e_version   = 1U;
    eh.e_entry     = load_addr;
    eh.e_phoff     = sizeof(elf64_ehdr_t);
    eh.e_ehsize    = (uint16_t)sizeof(elf64_ehdr_t);
    eh.e_phentsize = (uint16_t)sizeof(elf64_phdr_t);
    eh.e_phnum     = 1U;

    kmemset(&ph, 0, sizeof(ph));
    ph.p_type   = PT_LOAD;
    ph.p_flags  = 5U;
    ph.p_offset = payload_off;
    ph.p_vaddr  = load_addr;
    ph.p_paddr  = load_addr;
    ph.p_filesz = code_and_data_sz;
    ph.p_memsz  = code_and_data_sz;
    ph.p_align  = 4096U;

    kmemcpy(out_buf, &eh, sizeof(eh));
    kmemcpy(out_buf + sizeof(eh), &ph, sizeof(ph));
    kmemcpy(out_buf + payload_off, code, sizeof(code));
    kmemcpy(out_buf + payload_off + 64U, msg, sizeof(msg));
    return total;
}
