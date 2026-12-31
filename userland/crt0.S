/* NC-OS Ring-3 Userland C Runtime Entry (_start)
 * Receives argc in %rdi and argv in %rsi from usermode_enter_args().
 */
.code64
.section .text._start, "ax"
.global _start
.type _start, @function
_start:
    call main
    movslq %eax, %rdi
    movl $6, %eax        /* SYS_EXIT */
    int $0x80
1:
    jmp 1b

.section .note.GNU-stack,"",@progbits
