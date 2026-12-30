/* NC-OS x86_64 Context Switch (System V AMD64 ABI callee-saved regs)
 * void ctx_switch(uint64_t **old_rsp, uint64_t *new_rsp);
 *   rdi = &old_task->rsp
 *   rsi = new_task->rsp
 */
.code64
.section .text
.global ctx_switch
.type ctx_switch, @function
ctx_switch:
    pushq %rbp
    pushq %rbx
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15
    pushfq

    movq %rsp, (%rdi)
    movq %rsi, %rsp

    popfq
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbx
    popq %rbp
    ret

/* Trampoline for newly spawned kernel tasks:
 * r12 holds entry function pointer, r13 holds arg pointer.
 */
.extern sched_task_exit
.global task_trampoline
.type task_trampoline, @function
task_trampoline:
    sti
    movq %r13, %rdi
    call *%r12
    call sched_task_exit
.tramp_halt:
    cli
    hlt
    jmp .tramp_halt

.section .note.GNU-stack,"",@progbits
