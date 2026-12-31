/* Xtensa Linux 用户态启动与 syscall 包装（windowed ABI，entry/retw.n 配对）。 */
    .text

    .globl _start
    .p2align 2
_start:
    mov a7, a1
    movi a6, -16
    and a1, a1, a6
    addi a1, a1, -32
    /* windowed ABI 的 call8 旋转 8 个寄存器窗口：调用方须把参数放在 a10/a11，
     * 被调函数 entry 后才在自己的 a2/a3 看到 argc/argv（与 GCC 生成的 call8 一致）。 */
    l32i a10, a7, 0
    addi a11, a7, 4
    call8 harness_main
    /* call8 窗口旋转 8：被调方返回寄存器 a2 对应调用方 a10；syscall exit 参数在 a6。 */
    mov.n a6, a10
    movi.n a2, 118
    syscall
1:
    j 1b

    .globl act_sys_write
    .p2align 2
act_sys_write:
    entry a1, 32
    mov.n a6, a2
    movi.n a2, 13
    syscall
    retw.n

    .globl act_sys_brk
    .p2align 2
act_sys_brk:
    entry a1, 32
    mov.n a6, a2
    movi.n a2, 83
    syscall
    retw.n

    .globl act_sys_mprotect
    .p2align 2
act_sys_mprotect:
    entry a1, 32
    mov.n a6, a2
    movi.n a2, 82
    syscall
    retw.n

    .globl act_sys_exit
    .p2align 2
act_sys_exit:
    entry a1, 32
    mov.n a6, a2
    movi.n a2, 118
    syscall
2:
    j 2b
