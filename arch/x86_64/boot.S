/* NC-OS x86_64 Multiboot1 -> 64-bit Long Mode Bootstrap */

.set MB_MAGIC,    0x1BADB002
.set MB_FLAGS,    0x00000003          /* Page align + memory map */
.set MB_CHECKSUM, -(MB_MAGIC + MB_FLAGS)

.section .multiboot, "a"
.align 4
    .long MB_MAGIC
    .long MB_FLAGS
    .long MB_CHECKSUM

/* Multiboot2 header requesting 1024x768x32 linear framebuffer (optional) */
.set MB2_MAGIC,  0xE85250D6
.set MB2_ARCH,   0
.set MB2_LEN,    (mb2_header_end - mb2_header_start)
.set MB2_CSUM,   -(MB2_MAGIC + MB2_ARCH + MB2_LEN)

.section .multiboot2, "a"
.align 8
mb2_header_start:
    .long MB2_MAGIC
    .long MB2_ARCH
    .long MB2_LEN
    .long MB2_CSUM
    /* Framebuffer tag (type=5, flags=1 optional, size=20) */
    .align 8
    .short 5
    .short 1
    .long 20
    .long 1024
    .long 768
    .long 32
    /* Request the firmware ACPI RSDP and framebuffer when available. */
    .align 8
    .short 1
    .short 1
    .long 20
    .long 8
    .long 14
    .long 15
    /* End tag (type=0, flags=0, size=8) */
    .align 8
    .short 0
    .short 0
    .long 8
mb2_header_end:

.section .bss
.align 4096
.global pml4_table
pml4_table:
    .skip 4096
.global pdpt_table
pdpt_table:
    .skip 4096
pd_table:
    .skip 4096

.align 16
stack_bottom:
    .skip 65536                       /* 64 KiB bootstrap kernel stack */
stack_top:

mb_magic_saved:
    .skip 4
mb_info_saved:
    .skip 4

.section .rodata
.align 8
gdt64:
    .quad 0x0000000000000000          /* 0x00: Null */
    .quad 0x00AF9A000000FFFF          /* 0x08: 64-bit Code (DPL=0, L=1) */
    .quad 0x00AF92000000FFFF          /* 0x10: 64-bit Data (DPL=0) */
gdt64_end:

gdt64_ptr:
    .word gdt64_end - gdt64 - 1
    .quad gdt64

.section .text.boot
.code32
.global _start
.type _start, @function
_start:
    cli
    movl $stack_top, %esp

    /* Save Multiboot magic and info pointer */
    movl %eax, mb_magic_saved
    movl %ebx, mb_info_saved

    /* Zero page tables (pml4, pdpt, pd = 12 KiB) */
    movl $pml4_table, %edi
    xorl %eax, %eax
    movl $(4096 * 3 / 4), %ecx
    rep stosl

    /* pml4[0] = pdpt_table | Present | Writable | User (PDPT[1] is user-space) */
    movl $pdpt_table, %eax
    orl  $0x07, %eax
    movl %eax, pml4_table

    /* pdpt[0] = pd_table | Present | Writable (Supervisor-only: Ring-3 isolated!) */
    movl $pd_table, %eax
    orl  $0x03, %eax
    movl %eax, pdpt_table

    /* Identity-map first 1 GiB using 512 x 2 MiB supervisor-only huge pages */
    xorl %ecx, %ecx
.map_pd_loop:
    movl %ecx, %eax
    shll $21, %eax                    /* ecx * 2 MiB */
    orl  $0x83, %eax                  /* Present | Writable | Huge (2 MiB, Supervisor-only) */
    movl %eax, pd_table(,%ecx,8)
    movl $0, pd_table+4(,%ecx,8)
    incl %ecx
    cmpl $512, %ecx
    jne  .map_pd_loop

    /* Load PML4 into CR3 */
    movl $pml4_table, %eax
    movl %eax, %cr3

    /* Enable PAE (CR4.PAE = bit 5) */
    movl %cr4, %eax
    orl  $(1 << 5), %eax
    movl %eax, %cr4

    /* Enable Long Mode (bit 8 = LME) and No-Execute (bit 11 = NXE) in IA32_EFER MSR */
    movl $0xC0000080, %ecx
    rdmsr
    orl  $((1 << 8) | (1 << 11)), %eax
    wrmsr

    /* Enable Paging (CR0.PG = bit 31) and Write Protect (CR0.WP = bit 16) */
    movl %cr0, %eax
    orl  $((1 << 31) | (1 << 16)), %eax
    movl %eax, %cr0

    /* Load 64-bit GDT and far jump into 64-bit Long Mode */
    lgdt gdt64_ptr
    ljmp $0x08, $long_mode_start

.code64
.extern kernel_main
long_mode_start:
    movw $0x10, %ax
    movw %ax, %ds
    movw %ax, %es
    movw %ax, %fs
    movw %ax, %gs
    movw %ax, %ss

    /* 16-byte aligned 64-bit kernel stack */
    movq $stack_top, %rsp
    andq $-16, %rsp

    /* Call kernel_main(uint32_t mb_magic, uint64_t mb_info) */
    movl mb_magic_saved(%rip), %edi
    movl mb_info_saved(%rip), %esi
    call kernel_main

.halt_loop:
    cli
    hlt
    jmp .halt_loop

.section .note.GNU-stack,"",@progbits
