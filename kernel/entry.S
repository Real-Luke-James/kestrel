/* Kernel entry. The loader jumps here with RDI = BootInfo*, interrupts off. */
    .text
    .globl _start
    .type _start, @function
_start:
    cli
    cld
    leaq    boot_stack_top(%rip), %rsp
    xorl    %ebp, %ebp
    call    kmain               /* RDI still holds the BootInfo pointer */
1:  cli
    hlt
    jmp     1b
    .size _start, . - _start

    .bss
    .align  16
    .globl  boot_stack_bottom
boot_stack_bottom:
    .skip   65536
    .globl  boot_stack_top
boot_stack_top:

    .section .note.GNU-stack,"",@progbits
