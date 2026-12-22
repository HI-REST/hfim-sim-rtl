# SPDX-FileCopyrightText: 2026 HI-REST and the HFIM contributors
# SPDX-License-Identifier: MIT
#
# The map test (PROTOCOL.md, rocket4): every core puts a value of its own in
# each of x1..x31, 0xa5000000_00000000 | hart << 16 | N in xN, waits (nops,
# no register used: a fault written then reaches nothing but its register),
# stores x1..x31 to dump[hart][1..31] and meets the others; core 0 then
# writes the exit device. The testbench reads the registers at the end
# (--gprs) and the dump (--observe).
    .section .text.start, "ax"
    .globl _start
_start:
    csrr t0, mhartid
    beqz t0, h0
    li t1, 1
    beq t0, t1, h1
    li t1, 2
    beq t0, t1, h2
    j h3
.macro SETALL h
    .irp n, 1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31
    li x\n, (0xa5 << 56) | (\h << 16) | \n
    .endr
    j wait
.endm
h0: SETALL 0
h1: SETALL 1
h2: SETALL 2
h3: SETALL 3
wait:
    .rept 4000
    nop
    .endr
dump:
    csrw mscratch, x31
    csrw sscratch, x30
    la x30, dump_area
    csrr x31, mhartid
    slli x31, x31, 8
    add x31, x31, x30
stores:
    .irp n, 1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29
    sd x\n, (8 * \n)(x31)
    .endr
    csrr x30, sscratch
    sd x30, (8 * 30)(x31)
    csrr x30, mscratch
    sd x30, (8 * 31)(x31)
    fence
    la t0, arrived
    li t1, 1
    amoadd.w zero, t1, (t0)
    csrr t2, mhartid
    bnez t2, park
1:  lw t1, 0(t0)
    li t3, 4
    bne t1, t3, 1b
    fence
    li t0, 0x60000800
    li t1, 0x5555
    sw t1, 0(t0)
park:
    wfi
    j park

    .section .bss
    .balign 64
    .globl dump_area
dump_area:
    .space 4 * 256
    .globl arrived
arrived:
    .space 64
