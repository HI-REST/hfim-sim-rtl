/* SPDX-FileCopyrightText: 2026 HI-REST and the HFIM contributors */
/* SPDX-License-Identifier: MIT */

/* postexit - the review's: stores after the exit store, as a fault that
   skips fim_exit's loop would run. `result` is 0x600d before the exit and
   0xbad after it; `other` is written only after it. `observed` must be the
   state at the exit, nothing stored afterwards. */
#include "hfim.h"
volatile unsigned int result;
volatile unsigned int other[16];
int main(void) {
    fim_init();
    result = 0x600d;
    *(volatile unsigned int *)0x100000 = 0x5555;
    result = 0xbad;
    for (int i = 0; i < 16; i++) other[i] = 0xee;
    for (;;) ;
}
