/* SPDX-FileCopyrightText: 2026 HI-REST and the HFIM contributors */
/* SPDX-License-Identifier: MIT */

/* evict - the reviewer's evict8: eight 8-byte stores 4 KiB apart into a
   D-cache full of dirty lines (the startup zeroed .bss). The last one misses
   and needs a dirty victim written back before its fill: the strongly
   ordered exit store reaches the bus first, so at the end that store is
   still in the store buffer (the testbench drains it, PROTOCOL.md). */
#include "hfim.h"
static volatile unsigned long long buf[9 * 512] __attribute__((aligned(4096)));
volatile unsigned int result;
int main(void) {
    fim_init();
    for (int k = 0; k < 8; k++) buf[k * 512] = 0x1111111111111111ull * (k + 1);
    fim_exit(FIM_EXIT_SUCCESS);
}
