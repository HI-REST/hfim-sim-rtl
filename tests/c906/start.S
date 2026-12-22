/* SPDX-FileCopyrightText: 2026 HI-REST and the HFIM contributors */
/* SPDX-License-Identifier: MIT */

/* The C906 template's startup (hfim-template-c906-baremetal-rtl 0.4.0) with
   the MHCR value build.sh writes: 0x71 (I-cache, return stack, branch
   predictor and BTB; D-cache off) or 0x7f (also the D-cache, write-back and
   write-allocate, as real C906 boot firmware writes it). */
.section .text.start
.global _start
_start:
    /* Enable FPU: set mstatus.FS = 11 (Dirty) */
    li t0, (3 << 13)
    csrs mstatus, t0

    li t0, MHCR
    csrs 0x7c1, t0

    /* Zero BSS */
    la t0, __bss_start
    la t1, __bss_end
1:  bgeu t0, t1, 2f
    sd zero, 0(t0)
    addi t0, t0, 8
    j 1b
2:

    la sp, __stack_top
    call main
3:  wfi
    j 3b
