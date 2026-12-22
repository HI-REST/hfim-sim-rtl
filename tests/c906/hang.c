/* SPDX-FileCopyrightText: 2026 HI-REST and the HFIM contributors */
/* SPDX-License-Identifier: MIT */

/* hang - the review's: counts forever, so a run ends as a timeout; `observed`
   is `result` at the timeout's cycle. */
#include "hfim.h"
volatile unsigned long long result;
int main(void) {
    fim_init();
    for (;;) result++;
}
