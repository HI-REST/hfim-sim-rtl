# SPDX-FileCopyrightText: 2026 HI-REST and the HFIM contributors
# SPDX-License-Identifier: MIT
#
# Early stop past checkpoint 0 (tests/test_rocket4.py): core 0 counts down
# about 100k cycles, writes x11 (dead: rewritten a few instructions on) and
# x10, waits, stores x10 to `slot` (its line stays dirty in the D-cache, the
# DRAM is never written), clears x10 and x11, counts down about 200k cycles
# more and writes the exit device. A flip in x11 at `wrote` is overwritten:
# cut at the next checkpoint. A flip in x10 at `wrote` reaches the line and
# nothing else: the cheap state is the golden's, the whole state is not. The
# other cores park.
    .section .text.start, "ax"
    .globl _start
_start:
    csrr t0, mhartid
    bnez t0, park
    li t0, 40000
1:  addi t0, t0, -1
    bnez t0, 1b
    la a2, slot
    li x11, 0x1111
    li x10, 0x1234
wrote:
    .rept 8
    nop
    .endr
    sd x10, 0(a2)
    li x10, 0
    li x11, 7
    li t0, 80000
2:  addi t0, t0, -1
    bnez t0, 2b
    fence
    li t0, 0x60000800
    li t1, 0x5555
    sw t1, 0(t0)
park:
    wfi
    j park

    .section .data
    .balign 64
    .globl slot
slot:
    .dword 0x5a5a5a5a5a5a5a5a
    .space 56
