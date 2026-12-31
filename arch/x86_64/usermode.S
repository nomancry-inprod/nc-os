/* NC-OS x86_64 Re-entrant Ring-3 User-Mode Entry & Clean Kernel Return
 * int64_t usermode_enter(uint64_t entry_rip, uint64_t user_rsp, uint64_t *saved_rsp_slot);
 * int64_t usermode_enter_args(uint64_t entry_rip, uint64_t user_rsp, uint64_t *saved_rsp_slot,
 *                             uint64_t user_rdi, uint64_t user_rsi);
 * void    usermode_exit_to_kernel(int64_t exit_code, uint64_t saved_rsp);
 */
.code64
.section .text
.global usermode_enter
.type usermode_enter, @function
usermode_enter:
    xorq %rcx, %rcx
    xorq %r8, %r8
    /* fall through into usermode_enter_args */

.global usermode_enter_args
.type usermode_enter_args, @function
usermode_enter_args:
    pushq %rbp
    pushq %rbx
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15

    movq %rsp, (%rdx)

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

    /* Pass argc (RDI) and argv (RSI) into Ring-3 entry */
    movq %rcx, %rdi
    movq %r8, %rsi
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

    movq %rsi, %rsp
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbx
    popq %rbp
    sti
    ret

.section .note.GNU-stack,"",@progbits
