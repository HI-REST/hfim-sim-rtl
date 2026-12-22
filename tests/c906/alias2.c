/* SPDX-FileCopyrightText: 2026 HI-REST and the HFIM contributors */
/* SPDX-License-Identifier: MIT */

/*
 * alias2 (alias.c with X loaded first) - a store to A = 0x80100010 (a line of the 4-way group address bit
 * 12 = 0 picks), a pause, then loads of X = A + 0x1000 (the same set, the
 * other group, never cached) and of A, written to the UART (strong order,
 * not cacheable: what the loads returned, whatever the D-cache holds). With
 * a fault that flips bit 0 of A's line's tag (address bit 12) in the pause,
 * the load of X is an alias hit: the tests compare what the loads return
 * with what the testbench's read through the cache predicts. alias2.c loads
 * X before the pause too: X's own line is then valid in its group, and
 * after the fault both groups hit X (the load takes its own group's).
 */

#include "hfim.h"

#define A ((volatile unsigned char *)0x80100010)
#define X ((volatile unsigned char *)0x80101010)
#define UART_THR ((volatile unsigned char *)0x10000000)

volatile int result;

int main(void) {
    fim_init();
    *A = 0x5a;
    (void)*X;
    for (volatile int i = 0; i < 100; i++)
        ;
    unsigned char x = *X, a = *A;
    *UART_THR = x;
    *UART_THR = a;
    result = x | a << 8;
    fim_exit(FIM_EXIT_SUCCESS);
}
