/* Entry code for the bare-metal riscv32 test run: set up gp and sp, clear .bss, run the
 * static constructors, call main, leave through the board's exit. */
    .section .text.start
    .globl _start
_start:
    .option push
    .option norelax
    la gp, __global_pointer$
    .option pop
    la sp, __stack_top
    la a0, __bss_start
    la a1, __bss_end
1:  bgeu a0, a1, 2f
    sw zero, 0(a0)
    addi a0, a0, 4
    j 1b
2:  call __libc_init_array
    call main
    call board_exit
3:  j 3b
