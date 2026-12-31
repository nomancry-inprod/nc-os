#include "ncos.h"
#include "ncos_cap.h"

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
    cap_set_current(cap_parse_elf_trailer(img, img_len));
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
    ph.p_flags  = 5U; /* 5U */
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

/*
 * Builds a Ring-3 ELF64 W^X fault-test binary linked at VMM_USER_VADDR (0x40000000):
 *   1. Prints diagnostic via SYS_PRINT
 *   2. Attempts illegal byte write to its own Read-Only code page (0x40000000)
 *   3. Triggers hardware #PF (vec=14, err=0x7) -> kernel safely kills user process with code=-14!
 */
size_t elf64_build_ring3_fault(uint8_t *out_buf, size_t cap) {
    elf64_ehdr_t eh;
    elf64_phdr_t ph;
    uint64_t load_addr = VMM_USER_VADDR;
    static const char msg[] = "[ring3-fault-test] writing to RO code page 0x40000000...\n";
    uint8_t code[64];
    size_t pos = 0U;
    uint64_t msg_vaddr = load_addr + 64U;
    size_t code_and_data_sz = 64U + sizeof(msg);
    size_t payload_off = sizeof(elf64_ehdr_t) + sizeof(elf64_phdr_t);
    size_t total = payload_off + code_and_data_sz;

    if (!out_buf || cap < total) {
        return 0U;
    }

    kmemset(code, 0x90, sizeof(code));
    /* SYS_PRINT(msg_vaddr) */
    code[pos++] = 0xB8U; code[pos++] = 0x05U; code[pos++] = 0x00U; code[pos++] = 0x00U; code[pos++] = 0x00U;
    code[pos++] = 0x48U; code[pos++] = 0xBFU;
    kmemcpy(&code[pos], &msg_vaddr, 8U);
    pos += 8U;
    code[pos++] = 0xCDU; code[pos++] = 0x80U;
    /* movabs $0x40000000, %rbx; movb $0x90, (%rbx) -> hardware W^X #PF! */
    code[pos++] = 0x48U; code[pos++] = 0xBBU;
    kmemcpy(&code[pos], &load_addr, 8U);
    pos += 8U;
    code[pos++] = 0xC6U; code[pos++] = 0x03U; code[pos++] = 0x90U;
    /* Unreachable fallback: SYS_EXIT(99) */
    code[pos++] = 0xBFU; code[pos++] = 0x63U; code[pos++] = 0x00U; code[pos++] = 0x00U; code[pos++] = 0x00U;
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
    ph.p_flags  = 5U; /* 5U */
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
 * Builds a Ring-3 ELF64 POSIX File I/O binary linked at VMM_USER_VADDR (0x40000000):
 *   1. SYS_OPEN("/tmp/r3.txt", O_WRONLY|O_CREAT|O_TRUNC) -> fd
 *   2. SYS_WRITE(fd, payload, payload_len)
 *   3. SYS_CLOSE(fd)
 *   4. SYS_OPEN("/tmp/r3.txt", O_RDONLY) -> fd
 *   5. SYS_READ(fd, 0x40001800 [RW+NX page 1], 64) -> nread
 *   6. SYS_WRITE(1 [stdout], 0x40001800, nread)
 *   7. SYS_CLOSE(fd)
 *   8. SYS_EXIT(nread) -> exits with code=45!
 */
size_t elf64_build_ring3_fsio(uint8_t *out_buf, size_t cap) {
    elf64_ehdr_t eh;
    elf64_phdr_t ph;
    uint64_t load_addr  = VMM_USER_VADDR;
    uint64_t path_vaddr = load_addr + 192U;
    uint64_t data_vaddr = load_addr + 224U;
    uint64_t rw_buf     = load_addr + 0x1800ULL; /* Page 1: RW + NX */
    static const char path_str[] = "/tmp/r3.txt";
    static const char data_str[] = "[ring3-fsio] POSIX open/write/read/close OK!\n";
    uint32_t data_len = (uint32_t)(sizeof(data_str) - 1U);
    uint8_t code[192];
    uint8_t rodata[96];
    size_t pos = 0U;
    size_t code_and_data_sz = sizeof(code) + sizeof(rodata);
    size_t payload_off = sizeof(elf64_ehdr_t) + sizeof(elf64_phdr_t);
    size_t total = payload_off + code_and_data_sz;

    if (!out_buf || cap < total) {
        return 0U;
    }

    kmemset(code, 0x90, sizeof(code));
    kmemset(rodata, 0, sizeof(rodata));
    kmemcpy(&rodata[0], path_str, sizeof(path_str));
    kmemcpy(&rodata[32], data_str, sizeof(data_str));

    /* 1. SYS_OPEN(path, 7) -> %r12 */
    code[pos++] = 0xB8U; code[pos++] = 0x07U; code[pos++] = 0x00U; code[pos++] = 0x00U; code[pos++] = 0x00U;
    code[pos++] = 0x48U; code[pos++] = 0xBFU;
    kmemcpy(&code[pos], &path_vaddr, 8U); pos += 8U;
    code[pos++] = 0xBEU; code[pos++] = 0x07U; code[pos++] = 0x00U; code[pos++] = 0x00U; code[pos++] = 0x00U;
    code[pos++] = 0xCDU; code[pos++] = 0x80U;
    code[pos++] = 0x49U; code[pos++] = 0x89U; code[pos++] = 0xC4U; /* mov %rax, %r12 */

    /* 2. SYS_WRITE(%r12, data_vaddr, data_len) */
    code[pos++] = 0xB8U; code[pos++] = 0x09U; code[pos++] = 0x00U; code[pos++] = 0x00U; code[pos++] = 0x00U;
    code[pos++] = 0x4CU; code[pos++] = 0x89U; code[pos++] = 0xE7U; /* mov %r12, %rdi */
    code[pos++] = 0x48U; code[pos++] = 0xBEU;
    kmemcpy(&code[pos], &data_vaddr, 8U); pos += 8U;
    code[pos++] = 0xBAU;
    kmemcpy(&code[pos], &data_len, 4U); pos += 4U;
    code[pos++] = 0xCDU; code[pos++] = 0x80U;

    /* 3. SYS_CLOSE(%r12) */
    code[pos++] = 0xB8U; code[pos++] = 0x0AU; code[pos++] = 0x00U; code[pos++] = 0x00U; code[pos++] = 0x00U;
    code[pos++] = 0x4CU; code[pos++] = 0x89U; code[pos++] = 0xE7U;
    code[pos++] = 0xCDU; code[pos++] = 0x80U;

    /* 4. SYS_OPEN(path, 0) -> %r12 */
    code[pos++] = 0xB8U; code[pos++] = 0x07U; code[pos++] = 0x00U; code[pos++] = 0x00U; code[pos++] = 0x00U;
    code[pos++] = 0x48U; code[pos++] = 0xBFU;
    kmemcpy(&code[pos], &path_vaddr, 8U); pos += 8U;
    code[pos++] = 0x31U; code[pos++] = 0xF6U; /* xor %esi, %esi */
    code[pos++] = 0xCDU; code[pos++] = 0x80U;
    code[pos++] = 0x49U; code[pos++] = 0x89U; code[pos++] = 0xC4U;

    /* 5. SYS_READ(%r12, rw_buf, 64) -> %r13 */
    code[pos++] = 0xB8U; code[pos++] = 0x08U; code[pos++] = 0x00U; code[pos++] = 0x00U; code[pos++] = 0x00U;
    code[pos++] = 0x4CU; code[pos++] = 0x89U; code[pos++] = 0xE7U;
    code[pos++] = 0x48U; code[pos++] = 0xBEU;
    kmemcpy(&code[pos], &rw_buf, 8U); pos += 8U;
    code[pos++] = 0xBAU; code[pos++] = 0x40U; code[pos++] = 0x00U; code[pos++] = 0x00U; code[pos++] = 0x00U;
    code[pos++] = 0xCDU; code[pos++] = 0x80U;
    code[pos++] = 0x49U; code[pos++] = 0x89U; code[pos++] = 0xC5U; /* mov %rax, %r13 */

    /* 6. SYS_WRITE(1, rw_buf, %r13) */
    code[pos++] = 0xB8U; code[pos++] = 0x09U; code[pos++] = 0x00U; code[pos++] = 0x00U; code[pos++] = 0x00U;
    code[pos++] = 0xBFU; code[pos++] = 0x01U; code[pos++] = 0x00U; code[pos++] = 0x00U; code[pos++] = 0x00U;
    code[pos++] = 0x48U; code[pos++] = 0xBEU;
    kmemcpy(&code[pos], &rw_buf, 8U); pos += 8U;
    code[pos++] = 0x4CU; code[pos++] = 0x89U; code[pos++] = 0xEAU; /* mov %r13, %rdx */
    code[pos++] = 0xCDU; code[pos++] = 0x80U;

    /* 7. SYS_CLOSE(%r12) */
    code[pos++] = 0xB8U; code[pos++] = 0x0AU; code[pos++] = 0x00U; code[pos++] = 0x00U; code[pos++] = 0x00U;
    code[pos++] = 0x4CU; code[pos++] = 0x89U; code[pos++] = 0xE7U;
    code[pos++] = 0xCDU; code[pos++] = 0x80U;

    /* 8. SYS_EXIT(%r13) */
    code[pos++] = 0xB8U; code[pos++] = 0x06U; code[pos++] = 0x00U; code[pos++] = 0x00U; code[pos++] = 0x00U;
    code[pos++] = 0x4CU; code[pos++] = 0x89U; code[pos++] = 0xEFU; /* mov %r13, %rdi */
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
    ph.p_flags  = 5U; /* 5U */
    ph.p_offset = payload_off;
    ph.p_vaddr  = load_addr;
    ph.p_paddr  = load_addr;
    ph.p_filesz = code_and_data_sz;
    ph.p_memsz  = code_and_data_sz;
    ph.p_align  = 4096U;

    kmemcpy(out_buf, &eh, sizeof(eh));
    kmemcpy(out_buf + sizeof(eh), &ph, sizeof(ph));
    kmemcpy(out_buf + payload_off, code, sizeof(code));
    kmemcpy(out_buf + payload_off + sizeof(code), rodata, sizeof(rodata));
    return total;
}

bool elf64_load_into_pages(const uint8_t *img, size_t img_len,
                           void *const *pages, size_t num_pages, uint64_t *out_entry) {
    elf64_ehdr_t eh;
    size_t window_sz;
    uint16_t i;
    bool loaded_any = false;

    if (!img || !pages || !out_entry || num_pages == 0U || img_len < sizeof(elf64_ehdr_t)) {
        return false;
    }
    window_sz = num_pages * 4096U;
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

    for (i = 0U; i < num_pages; i++) {
        if (!pages[i]) {
            return false;
        }
        kmemset(pages[i], 0, 4096U);
    }

    for (i = 0U; i < eh.e_phnum; i++) {
        elf64_phdr_t ph;
        size_t ph_off = (size_t)eh.e_phoff + (size_t)i * sizeof(elf64_phdr_t);
        size_t copied = 0U;
        kmemcpy(&ph, img + ph_off, sizeof(ph));
        if (ph.p_type != PT_LOAD) {
            continue;
        }
        if (ph.p_memsz < ph.p_filesz ||
            ph.p_offset > img_len || ph.p_filesz > img_len - ph.p_offset) {
            return false;
        }
        if (ph.p_vaddr < VMM_USER_VADDR || ph.p_vaddr >= VMM_USER_VADDR + window_sz ||
            ph.p_memsz > (VMM_USER_VADDR + window_sz) - ph.p_vaddr) {
            return false;
        }
        while (copied < (size_t)ph.p_filesz) {
            size_t off = (size_t)(ph.p_vaddr - VMM_USER_VADDR) + copied;
            size_t pg  = off >> 12;
            size_t po  = off & 0xFFFU;
            size_t chunk = 4096U - po;
            if (chunk > (size_t)ph.p_filesz - copied) {
                chunk = (size_t)ph.p_filesz - copied;
            }
            kmemcpy((uint8_t *)pages[pg] + po, img + ph.p_offset + copied, chunk);
            copied += chunk;
        }
        loaded_any = true;
    }

    if (!loaded_any || eh.e_entry < VMM_USER_VADDR || eh.e_entry >= VMM_USER_VADDR + window_sz) {
        return false;
    }
    *out_entry = eh.e_entry;
    cap_set_current(cap_parse_elf_trailer(img, img_len));
    return true;
}

/*
 * Builds a Ring-3 ELF64 Demand-Paging / SYS_BRK binary:
 *   1. Calls SYS_BRK(0x40006000) to lazily reserve 2 heap pages (8 KiB)
 *   2. Copies message to 0x40004000 (triggers hardware #PF #1 -> lazy frame map)
 *   3. Writes 0x42 to 0x40005000 (triggers hardware #PF #2 -> lazy frame map) & reads it back
 *   4. Calls SYS_WRITE(1, 0x40004000, msg_len)
 *   5. Calls SYS_EXIT(0x42 = 66)
 */
size_t elf64_build_ring3_brk(uint8_t *out_buf, size_t cap) {
    elf64_ehdr_t eh;
    elf64_phdr_t ph;
    uint64_t load_addr = VMM_USER_VADDR;
    uint64_t msg_vaddr = load_addr + 128U;
    uint64_t heap_p0   = VMM_USER_VADDR + 0x4000ULL;
    uint64_t heap_p1   = VMM_USER_VADDR + 0x5000ULL;
    uint64_t new_brk   = VMM_USER_VADDR + 0x6000ULL;
    static const char msg[] = "[ring3-brk] demand-paged heap OK!\n";
    uint32_t msg_len = (uint32_t)(sizeof(msg) - 1U);
    uint8_t code[128];
    size_t pos = 0U;
    size_t code_and_data_sz = sizeof(code) + sizeof(msg);
    size_t payload_off = sizeof(elf64_ehdr_t) + sizeof(elf64_phdr_t);
    size_t total = payload_off + code_and_data_sz;

    if (!out_buf || cap < total) {
        return 0U;
    }

    kmemset(code, 0x90, sizeof(code));
    /* 1. SYS_BRK(new_brk) */
    code[pos++] = 0xB8U; code[pos++] = 0x0BU; code[pos++] = 0x00U; code[pos++] = 0x00U; code[pos++] = 0x00U;
    code[pos++] = 0x48U; code[pos++] = 0xBFU;
    kmemcpy(&code[pos], &new_brk, 8U); pos += 8U;
    code[pos++] = 0xCDU; code[pos++] = 0x80U;

    /* 2. rep movsb: msg_vaddr -> heap_p0 (triggers #PF #1!) */
    code[pos++] = 0x48U; code[pos++] = 0xBEU;
    kmemcpy(&code[pos], &msg_vaddr, 8U); pos += 8U;
    code[pos++] = 0x48U; code[pos++] = 0xBFU;
    kmemcpy(&code[pos], &heap_p0, 8U); pos += 8U;
    code[pos++] = 0xB9U;
    kmemcpy(&code[pos], &msg_len, 4U); pos += 4U;
    code[pos++] = 0xFCU; /* cld */
    code[pos++] = 0xF3U; code[pos++] = 0xA4U; /* rep movsb */

    /* 3. Write 0x42 to heap_p1 (triggers #PF #2!) and read back into %ebx */
    code[pos++] = 0x48U; code[pos++] = 0xBBU;
    kmemcpy(&code[pos], &heap_p1, 8U); pos += 8U;
    code[pos++] = 0xC6U; code[pos++] = 0x03U; code[pos++] = 0x42U;
    code[pos++] = 0x0FU; code[pos++] = 0xB6U; code[pos++] = 0x1BU;

    /* 4. SYS_WRITE(1, heap_p0, msg_len) */
    code[pos++] = 0xB8U; code[pos++] = 0x09U; code[pos++] = 0x00U; code[pos++] = 0x00U; code[pos++] = 0x00U;
    code[pos++] = 0xBFU; code[pos++] = 0x01U; code[pos++] = 0x00U; code[pos++] = 0x00U; code[pos++] = 0x00U;
    code[pos++] = 0x48U; code[pos++] = 0xBEU;
    kmemcpy(&code[pos], &heap_p0, 8U); pos += 8U;
    code[pos++] = 0xBAU;
    kmemcpy(&code[pos], &msg_len, 4U); pos += 4U;
    code[pos++] = 0xCDU; code[pos++] = 0x80U;

    /* 5. SYS_EXIT(%rbx) -> 66 */
    code[pos++] = 0xB8U; code[pos++] = 0x06U; code[pos++] = 0x00U; code[pos++] = 0x00U; code[pos++] = 0x00U;
    code[pos++] = 0x48U; code[pos++] = 0x89U; code[pos++] = 0xDFU;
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
    kmemcpy(out_buf + payload_off + sizeof(code), msg, sizeof(msg));
    return total;
}

/*
 * Builds a CPU-bound non-yielding Ring-3 ELF64 worker binary for multi-process preemption:
 *   1. Stores exit_code into its own private Page 1 (0x40001000)
 *   2. Spins 25,000,000 iterations in CPL=3 without yielding (preempted by PIT IRQ0!)
 *   3. Reads back 0x40001000 (verifying CR3 physical memory isolation) and calls SYS_EXIT(val)
 */
size_t elf64_build_ring3_spin(uint8_t *out_buf, size_t cap, uint32_t exit_code) {
    elf64_ehdr_t eh;
    elf64_phdr_t ph;
    uint64_t load_addr = VMM_USER_VADDR;
    uint64_t data_addr = VMM_USER_VADDR + 0x1000ULL;
    uint32_t spin_iters = 25000000U;
    uint8_t code[64];
    size_t pos = 0U;
    size_t payload_off = sizeof(elf64_ehdr_t) + sizeof(elf64_phdr_t);
    size_t total = payload_off + sizeof(code);

    if (!out_buf || cap < total) {
        return 0U;
    }

    kmemset(code, 0x90, sizeof(code));
    /* movabs $0x40001000, %rbx */
    code[pos++] = 0x48U; code[pos++] = 0xBBU;
    kmemcpy(&code[pos], &data_addr, 8U); pos += 8U;
    /* movl $exit_code, (%rbx) */
    code[pos++] = 0xC7U; code[pos++] = 0x03U;
    kmemcpy(&code[pos], &exit_code, 4U); pos += 4U;
    /* mov $spin_iters, %ecx; 1: dec %ecx; jnz 1b */
    code[pos++] = 0xB9U;
    kmemcpy(&code[pos], &spin_iters, 4U); pos += 4U;
    code[pos++] = 0xFFU; code[pos++] = 0xC9U;
    code[pos++] = 0x75U; code[pos++] = 0xFCU;
    /* mov (%rbx), %edi */
    code[pos++] = 0x8BU; code[pos++] = 0x3BU;
    /* SYS_EXIT(%edi) */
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
    ph.p_filesz = sizeof(code);
    ph.p_memsz  = sizeof(code);
    ph.p_align  = 4096U;

    kmemcpy(out_buf, &eh, sizeof(eh));
    kmemcpy(out_buf + sizeof(eh), &ph, sizeof(ph));
    kmemcpy(out_buf + payload_off, code, sizeof(code));
    return total;
}

/*
 * Builds a Ring-3 ELF64 POSIX Pipe IPC binary:
 *   1. SYS_PIPE(0x40001400) -> rfd, wfd
 *   2. SYS_WRITE(wfd, "[ring3-pipe] POSIX pipe IPC OK!\n", 32)
 *   3. SYS_CLOSE(wfd)
 *   4. SYS_READ(rfd, 0x40001800, 64) -> nread=32
 *   5. SYS_WRITE(1, 0x40001800, 32)
 *   6. SYS_CLOSE(rfd)
 *   7. SYS_EXIT(32)
 */
size_t elf64_build_ring3_pipe(uint8_t *out_buf, size_t cap) {
    elf64_ehdr_t eh;
    elf64_phdr_t ph;
    uint64_t load_addr = VMM_USER_VADDR;
    uint64_t msg_vaddr = load_addr + 192U;
    uint64_t fds_addr  = VMM_USER_VADDR + 0x1400ULL;
    uint64_t rw_buf    = VMM_USER_VADDR + 0x1800ULL;
    static const char msg[] = "[ring3-pipe] POSIX pipe IPC OK!\n";
    uint32_t msg_len = (uint32_t)(sizeof(msg) - 1U);
    uint8_t code[192];
    size_t pos = 0U;
    size_t code_and_data_sz = sizeof(code) + sizeof(msg);
    size_t payload_off = sizeof(elf64_ehdr_t) + sizeof(elf64_phdr_t);
    size_t total = payload_off + code_and_data_sz;

    if (!out_buf || cap < total) {
        return 0U;
    }

    kmemset(code, 0x90, sizeof(code));
    /* 1. SYS_PIPE(fds_addr) */
    code[pos++] = 0xB8U; code[pos++] = 0x0CU; code[pos++] = 0x00U; code[pos++] = 0x00U; code[pos++] = 0x00U;
    code[pos++] = 0x48U; code[pos++] = 0xBFU;
    kmemcpy(&code[pos], &fds_addr, 8U); pos += 8U;
    code[pos++] = 0xCDU; code[pos++] = 0x80U;

    /* 2. r12d = fds[0] (rfd), r13d = fds[1] (wfd) */
    code[pos++] = 0x48U; code[pos++] = 0xBBU;
    kmemcpy(&code[pos], &fds_addr, 8U); pos += 8U;
    code[pos++] = 0x44U; code[pos++] = 0x8BU; code[pos++] = 0x23U;
    code[pos++] = 0x44U; code[pos++] = 0x8BU; code[pos++] = 0x6BU; code[pos++] = 0x04U;

    /* 3. SYS_WRITE(wfd=%r13, msg_vaddr, msg_len) */
    code[pos++] = 0xB8U; code[pos++] = 0x09U; code[pos++] = 0x00U; code[pos++] = 0x00U; code[pos++] = 0x00U;
    code[pos++] = 0x4CU; code[pos++] = 0x89U; code[pos++] = 0xEFU;
    code[pos++] = 0x48U; code[pos++] = 0xBEU;
    kmemcpy(&code[pos], &msg_vaddr, 8U); pos += 8U;
    code[pos++] = 0xBAU;
    kmemcpy(&code[pos], &msg_len, 4U); pos += 4U;
    code[pos++] = 0xCDU; code[pos++] = 0x80U;

    /* 4. SYS_CLOSE(wfd=%r13) */
    code[pos++] = 0xB8U; code[pos++] = 0x0AU; code[pos++] = 0x00U; code[pos++] = 0x00U; code[pos++] = 0x00U;
    code[pos++] = 0x4CU; code[pos++] = 0x89U; code[pos++] = 0xEFU;
    code[pos++] = 0xCDU; code[pos++] = 0x80U;

    /* 5. SYS_READ(rfd=%r12, rw_buf, 64) -> %r14 */
    code[pos++] = 0xB8U; code[pos++] = 0x08U; code[pos++] = 0x00U; code[pos++] = 0x00U; code[pos++] = 0x00U;
    code[pos++] = 0x4CU; code[pos++] = 0x89U; code[pos++] = 0xE7U;
    code[pos++] = 0x48U; code[pos++] = 0xBEU;
    kmemcpy(&code[pos], &rw_buf, 8U); pos += 8U;
    code[pos++] = 0xBAU; code[pos++] = 0x40U; code[pos++] = 0x00U; code[pos++] = 0x00U; code[pos++] = 0x00U;
    code[pos++] = 0xCDU; code[pos++] = 0x80U;
    code[pos++] = 0x49U; code[pos++] = 0x89U; code[pos++] = 0xC6U; /* mov %rax, %r14 */

    /* 6. SYS_WRITE(1, rw_buf, %r14) */
    code[pos++] = 0xB8U; code[pos++] = 0x09U; code[pos++] = 0x00U; code[pos++] = 0x00U; code[pos++] = 0x00U;
    code[pos++] = 0xBFU; code[pos++] = 0x01U; code[pos++] = 0x00U; code[pos++] = 0x00U; code[pos++] = 0x00U;
    code[pos++] = 0x48U; code[pos++] = 0xBEU;
    kmemcpy(&code[pos], &rw_buf, 8U); pos += 8U;
    code[pos++] = 0x4CU; code[pos++] = 0x89U; code[pos++] = 0xF2U; /* mov %r14, %rdx */
    code[pos++] = 0xCDU; code[pos++] = 0x80U;

    /* 7. SYS_CLOSE(rfd=%r12) */
    code[pos++] = 0xB8U; code[pos++] = 0x0AU; code[pos++] = 0x00U; code[pos++] = 0x00U; code[pos++] = 0x00U;
    code[pos++] = 0x4CU; code[pos++] = 0x89U; code[pos++] = 0xE7U;
    code[pos++] = 0xCDU; code[pos++] = 0x80U;

    /* 8. SYS_EXIT(%r14) -> 32 */
    code[pos++] = 0xB8U; code[pos++] = 0x06U; code[pos++] = 0x00U; code[pos++] = 0x00U; code[pos++] = 0x00U;
    code[pos++] = 0x4CU; code[pos++] = 0x89U; code[pos++] = 0xF7U; /* mov %r14, %rdi */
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
    kmemcpy(out_buf + payload_off + sizeof(code), msg, sizeof(msg));
    return total;
}

bool elf64_setup_user_argv(uint8_t *stack_page_phys, uint64_t stack_page_vaddr,
                           int argc, const char *const *argv,
                           uint64_t *out_rsp, uint64_t *out_argv_vaddr) {
    size_t sp_off = PMM_PAGE_SIZE;
    uint64_t ptrs[9];
    int count;
    int i;

    if (!stack_page_phys || !out_rsp || !out_argv_vaddr || argc < 0) {
        return false;
    }
    count = (argc > 8) ? 8 : argc;
    for (i = count - 1; i >= 0; i--) {
        const char *str = (argv && argv[i]) ? argv[i] : "";
        size_t len = kstrlen(str);
        if (len > 95U) {
            len = 95U;
        }
        if (sp_off < len + 1U + 128U) {
            return false;
        }
        sp_off -= (len + 1U);
        kmemcpy(stack_page_phys + sp_off, str, len);
        stack_page_phys[sp_off + len] = '\0';
        ptrs[i] = stack_page_vaddr + (uint64_t)sp_off;
    }
    ptrs[count] = 0ULL;

    /* Align down to 8 bytes for argv pointer array */
    sp_off &= ~(size_t)7U;
    {
        size_t arr_bytes = (size_t)(count + 1) * sizeof(uint64_t);
        if (sp_off < arr_bytes + 64U) {
            return false;
        }
        sp_off -= arr_bytes;
        kmemcpy(stack_page_phys + sp_off, ptrs, arr_bytes);
        *out_argv_vaddr = stack_page_vaddr + (uint64_t)sp_off;
    }

    /* 16-byte align final RSP strictly below argv array */
    sp_off = (sp_off - 16U) & ~(size_t)15U;
    if (sp_off < 16U) {
        return false;
    }
    *out_rsp = stack_page_vaddr + (uint64_t)sp_off;
    return true;
}

/* Ring-3 ELF64 'args' binary:
 *   Reads argc (RDI) and argv (RSI) passed via x86_64 SysV ABI on user stack.
 *   If argc >= 2: prints argv[1] + "\n" via SYS_PRINT (5).
 *   Exits via SYS_EXIT (6) with code = argc.
 */
size_t elf64_build_ring3_args(uint8_t *out_buf, size_t cap) {
    elf64_ehdr_t eh;
    elf64_phdr_t ph;
    uint64_t load_addr = VMM_USER_VADDR;
    uint64_t nl_vaddr  = load_addr + 96U;
    uint8_t code[96];
    uint8_t rodata[16];
    size_t pos = 0U;
    size_t payload_off = sizeof(elf64_ehdr_t) + sizeof(elf64_phdr_t);
    size_t total = payload_off + sizeof(code) + sizeof(rodata);
    size_t jge_patch;

    if (!out_buf || cap < total) {
        return 0U;
    }
    kmemset(code, 0x90, sizeof(code));
    kmemset(rodata, 0, sizeof(rodata));
    rodata[0] = '\n';
    rodata[1] = '\0';

    /* mov %rdi, %r12  (save argc) */
    code[pos++] = 0x49U; code[pos++] = 0x89U; code[pos++] = 0xFCU;
    /* cmp $2, %r12 */
    code[pos++] = 0x49U; code[pos++] = 0x83U; code[pos++] = 0xFCU; code[pos++] = 0x02U;
    /* jl .exit */
    code[pos++] = 0x7CU;
    jge_patch = pos++;

    /* mov 8(%rsi), %rdi  (argv[1]) */
    code[pos++] = 0x48U; code[pos++] = 0x8BU; code[pos++] = 0x7EU; code[pos++] = 0x08U;
    /* mov $5, %eax ; int $0x80 (SYS_PRINT argv[1]) */
    code[pos++] = 0xB8U; code[pos++] = 0x05U; code[pos++] = 0x00U; code[pos++] = 0x00U; code[pos++] = 0x00U;
    code[pos++] = 0xCDU; code[pos++] = 0x80U;

    /* movabs $nl_vaddr, %rdi ; mov $5, %eax ; int $0x80 (SYS_PRINT "\n") */
    code[pos++] = 0x48U; code[pos++] = 0xBFU;
    kmemcpy(&code[pos], &nl_vaddr, 8U); pos += 8U;
    code[pos++] = 0xB8U; code[pos++] = 0x05U; code[pos++] = 0x00U; code[pos++] = 0x00U; code[pos++] = 0x00U;
    code[pos++] = 0xCDU; code[pos++] = 0x80U;

    /* .exit: patch jl offset */
    code[jge_patch] = (uint8_t)(pos - (jge_patch + 1U));
    /* mov %r12, %rdi ; mov $6, %eax ; int $0x80 (SYS_EXIT argc) */
    code[pos++] = 0x4CU; code[pos++] = 0x89U; code[pos++] = 0xE7U;
    code[pos++] = 0xB8U; code[pos++] = 0x06U; code[pos++] = 0x00U; code[pos++] = 0x00U; code[pos++] = 0x00U;
    code[pos++] = 0xCDU; code[pos++] = 0x80U;
    code[pos++] = 0xEBU; code[pos++] = 0xFEU;

    kmemset(&eh, 0, sizeof(eh));
    eh.e_ident[0] = 0x7FU; eh.e_ident[1] = 'E'; eh.e_ident[2] = 'L'; eh.e_ident[3] = 'F';
    eh.e_ident[4] = ELF_CLASS_64; eh.e_ident[5] = ELF_DATA_LE; eh.e_ident[6] = 1U;
    eh.e_type = ET_EXEC; eh.e_machine = EM_X86_64; eh.e_version = 1U;
    eh.e_entry = load_addr; eh.e_phoff = sizeof(elf64_ehdr_t);
    eh.e_ehsize = (uint16_t)sizeof(elf64_ehdr_t);
    eh.e_phentsize = (uint16_t)sizeof(elf64_phdr_t);
    eh.e_phnum = 1U;

    kmemset(&ph, 0, sizeof(ph));
    ph.p_type = PT_LOAD; ph.p_flags = 5U;
    ph.p_offset = payload_off; ph.p_vaddr = load_addr; ph.p_paddr = load_addr;
    ph.p_filesz = sizeof(code) + sizeof(rodata); ph.p_memsz = sizeof(code) + sizeof(rodata);
    ph.p_align = 0x1000U;

    kmemcpy(out_buf, &eh, sizeof(eh));
    kmemcpy(out_buf + sizeof(eh), &ph, sizeof(ph));
    kmemcpy(out_buf + payload_off, code, sizeof(code));
    kmemcpy(out_buf + payload_off + sizeof(code), rodata, sizeof(rodata));
    return total;
}

/* Ring-3 ELF64 'sleep' binary:
 *   Measures SYS_UPTIME before & after SYS_SLEEP(50ms), prints wake message,
 *   and exits with code=55 if elapsed >= 30ms (else 0).
 */
size_t elf64_build_ring3_sleep(uint8_t *out_buf, size_t cap) {
    elf64_ehdr_t eh;
    elf64_phdr_t ph;
    uint64_t load_addr = VMM_USER_VADDR;
    uint64_t msg_vaddr = load_addr + 112U;
    static const char msg[] = "[ring3-sleep] woke up after SYS_SLEEP!\n";
    uint8_t code[112];
    uint8_t rodata[48];
    size_t pos = 0U;
    size_t payload_off = sizeof(elf64_ehdr_t) + sizeof(elf64_phdr_t);
    size_t total = payload_off + sizeof(code) + sizeof(rodata);
    size_t jl_patch;
    size_t jmp_patch;

    if (!out_buf || cap < total) {
        return 0U;
    }
    kmemset(code, 0x90, sizeof(code));
    kmemset(rodata, 0, sizeof(rodata));
    kmemcpy(rodata, msg, sizeof(msg));

    /* 1. t0 = SYS_UPTIME (1) -> %r12 */
    code[pos++] = 0xB8U; code[pos++] = 0x01U; code[pos++] = 0x00U; code[pos++] = 0x00U; code[pos++] = 0x00U;
    code[pos++] = 0xCDU; code[pos++] = 0x80U;
    code[pos++] = 0x49U; code[pos++] = 0x89U; code[pos++] = 0xC4U; /* mov %rax, %r12 */

    /* 2. SYS_SLEEP (13, 50ms) */
    code[pos++] = 0xB8U; code[pos++] = 0x0DU; code[pos++] = 0x00U; code[pos++] = 0x00U; code[pos++] = 0x00U;
    code[pos++] = 0xBFU; code[pos++] = 0x32U; code[pos++] = 0x00U; code[pos++] = 0x00U; code[pos++] = 0x00U;
    code[pos++] = 0xCDU; code[pos++] = 0x80U;

    /* 3. t1 = SYS_UPTIME (1); %r13 = t1 - t0 */
    code[pos++] = 0xB8U; code[pos++] = 0x01U; code[pos++] = 0x00U; code[pos++] = 0x00U; code[pos++] = 0x00U;
    code[pos++] = 0xCDU; code[pos++] = 0x80U;
    code[pos++] = 0x4CU; code[pos++] = 0x29U; code[pos++] = 0xE0U; /* sub %r12, %rax */
    code[pos++] = 0x49U; code[pos++] = 0x89U; code[pos++] = 0xC5U; /* mov %rax, %r13 */

    /* 4. SYS_PRINT(msg) */
    code[pos++] = 0x48U; code[pos++] = 0xBFU;
    kmemcpy(&code[pos], &msg_vaddr, 8U); pos += 8U;
    code[pos++] = 0xB8U; code[pos++] = 0x05U; code[pos++] = 0x00U; code[pos++] = 0x00U; code[pos++] = 0x00U;
    code[pos++] = 0xCDU; code[pos++] = 0x80U;

    /* 5. cmp $30, %r13 ; jl .fail ; mov $55, %edi ; jmp .exit */
    code[pos++] = 0x49U; code[pos++] = 0x83U; code[pos++] = 0xFDU; code[pos++] = 0x1EU;
    code[pos++] = 0x7CU;
    jl_patch = pos++;
    code[pos++] = 0xBFU; code[pos++] = 0x37U; code[pos++] = 0x00U; code[pos++] = 0x00U; code[pos++] = 0x00U;
    code[pos++] = 0xEBU;
    jmp_patch = pos++;

    /* .fail: xor %edi, %edi */
    code[jl_patch] = (uint8_t)(pos - (jl_patch + 1U));
    code[pos++] = 0x31U; code[pos++] = 0xFFU;

    /* .exit: SYS_EXIT(%edi) */
    code[jmp_patch] = (uint8_t)(pos - (jmp_patch + 1U));
    code[pos++] = 0xB8U; code[pos++] = 0x06U; code[pos++] = 0x00U; code[pos++] = 0x00U; code[pos++] = 0x00U;
    code[pos++] = 0xCDU; code[pos++] = 0x80U;
    code[pos++] = 0xEBU; code[pos++] = 0xFEU;

    kmemset(&eh, 0, sizeof(eh));
    eh.e_ident[0] = 0x7FU; eh.e_ident[1] = 'E'; eh.e_ident[2] = 'L'; eh.e_ident[3] = 'F';
    eh.e_ident[4] = ELF_CLASS_64; eh.e_ident[5] = ELF_DATA_LE; eh.e_ident[6] = 1U;
    eh.e_type = ET_EXEC; eh.e_machine = EM_X86_64; eh.e_version = 1U;
    eh.e_entry = load_addr; eh.e_phoff = sizeof(elf64_ehdr_t);
    eh.e_ehsize = (uint16_t)sizeof(elf64_ehdr_t);
    eh.e_phentsize = (uint16_t)sizeof(elf64_phdr_t);
    eh.e_phnum = 1U;

    kmemset(&ph, 0, sizeof(ph));
    ph.p_type = PT_LOAD; ph.p_flags = 5U;
    ph.p_offset = payload_off; ph.p_vaddr = load_addr; ph.p_paddr = load_addr;
    ph.p_filesz = sizeof(code) + sizeof(rodata); ph.p_memsz = sizeof(code) + sizeof(rodata);
    ph.p_align = 0x1000U;

    kmemcpy(out_buf, &eh, sizeof(eh));
    kmemcpy(out_buf + sizeof(eh), &ph, sizeof(ph));
    kmemcpy(out_buf + payload_off, code, sizeof(code));
    kmemcpy(out_buf + payload_off + sizeof(code), rodata, sizeof(rodata));
    return total;
}
