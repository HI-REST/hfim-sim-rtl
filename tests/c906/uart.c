/* SPDX-FileCopyrightText: 2026 HI-REST and the HFIM contributors */
/* SPDX-License-Identifier: MIT */

/*
 * uart - a 16550 driver as a C906 board runs it (poll LSR.THRE, write THR):
 * every byte must reach the bus, with the D-cache on or off. `result`
 * holds the bytes written (55).
 */

#include "hfim.h"

#define UART_THR ((volatile unsigned char *)0x10000000)
#define UART_LSR ((volatile unsigned char *)0x10000005)

volatile int result;

static void putc_(char c) {
    while (!(*UART_LSR & 0x20))
        ;
    *UART_THR = (unsigned char)c;
}

int main(void) {
    static const char msg[] = "G0 uart line 0123456789 abcdefghijklmnopqrstuvwxyz END\n";
    fim_init();
    int n = 0;
    for (const char *p = msg; *p; p++, n++)
        putc_(*p);
    result = n;
    fim_exit(FIM_EXIT_SUCCESS);
}
