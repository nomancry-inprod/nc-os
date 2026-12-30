/* NC-OS x86_64 Ring-3 User-Mode Entry & Clean Kernel Return
 * int64_t usermode_enter(uint64_t entry_rip, uint64_t user_rsp);
 * void    usermode_exit_to_kernel(int64_t exit_code);
 */
.code64
.section .bss
.align 8
.global g_umode_saved_rsp
g_umode_saved_rsp:
    .skip 8

.section .text
.global usermode_enter
.type usermode_enter, @function
usermode_enter:
    pushq %rbp
    pushq %rbx
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15

    movq %rsp, g_umode_saved_rsp(%rip)

    /* Load Ring-3 user data segments */
    movw $0x1B, %ax
    movw %ax, %ds
    movw %ax, %es
    movw %ax, %fs
    movw %ax, %gs

    /* Build iretq frame: SS, RSP, RFLAGS (IF=1), CS, RIP */
    pushq $0x1B          /* Ring-3 Data (0x18 | 3) */
    pushq %rsi           /* user_rsp */
    pushq $0x202         /* RFLAGS with interrupts enabled */
    pushq $0x23          /* Ring-3 Code (0x20 | 3) */
    pushq %rdi           /* entry_rip */
    iretq

.global usermode_exit_to_kernel
.type usermode_exit_to_kernel, @function
usermode_exit_to_kernel:
    movq %rdi, %rax      /* exit_code return value */

    /* Restore kernel data segments */
    movw $0x10, %cx
    movw %cx, %ds
    movw %cx, %es
    movw %cx, %fs
    movw %cx, %gs

    movq g_umode_saved_rsp(%rip), %rsp
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbx
    popq %rbp
    sti
    ret

.section .note.GNU-stack,"",@progbits
