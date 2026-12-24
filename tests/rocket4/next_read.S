# SPDX-FileCopyrightText: 2026 HI-REST and the HFIM contributors
# SPDX-License-Identifier: MIT
#
# A flip seen by the next read (PROTOCOL.md, rocket4): core 0 adds x10 (1)
# into x12 and x13, one add a cycle, 32 x 64 times, reading x10 as rs2 and
# as rs1 in turn; then stores x12 + x13 (expected 2048) and exits. A bit
# flipped in x10 for one cycle (--unflip-after 1) changes the sum by 2^bit
# for every add that read x10 in that cycle. The other cores park.
    .section .text.start, "ax"
    .globl _start
_start:
    csrr t0, mhartid
    bnez t0, park
    li x10, 1
    li x12, 0
    li x13, 0
    li x14, 64
loop:
    .rept 16
    add x12, x12, x10
    add x13, x10, x13
    .endr
    addi x14, x14, -1
    bnez x14, loop
    add x12, x12, x13
    la t0, result
    sd x12, 0(t0)
    fence
    li t0, 0x60000800
    li t1, 0x5555
    sw t1, 0(t0)
park:
    wfi
    j park

    .section .bss
    .balign 64
    .globl result
result:
    .space 64
