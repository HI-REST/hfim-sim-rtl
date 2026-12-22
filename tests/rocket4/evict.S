# SPDX-FileCopyrightText: 2026 HI-REST and the HFIM contributors
# SPDX-License-Identifier: MIT
#
# A write-back in flight at the end (tests/test_rocket4.py): core 0 stores
# 0x1122334455667788 to `line` (the DRAM holds 0x5a.. there), then loads 64
# lines 4 KiB apart (the same set of the 64-set D-cache), which evicts the
# dirty line to the DRAM sooner or later, and spins. A run stopped at any
# cycle (--max-cycles) must observe the stored value, or flag the line as on
# its way (observed_pending.releases). The other cores park.
    .section .text.start, "ax"
    .globl _start
_start:
    csrr t0, mhartid
    bnez t0, park
    la a1, line
    li t1, 0x1122334455667788
    sd t1, 0(a1)
    li t2, 64
    li t3, 4096
    mv t4, a1
evicting:
1:  add t4, t4, t3
    ld t5, 0(t4)
    addi t2, t2, -1
    bnez t2, 1b
spin:
    j spin
park:
    wfi
    j park

    .section .data
    .balign 4096
    .globl line
line:
    .dword 0x5a5a5a5a5a5a5a5a
    .space 56
