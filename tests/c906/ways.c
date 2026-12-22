/* SPDX-FileCopyrightText: 2026 HI-REST and the HFIM contributors */
/* SPDX-License-Identifier: MIT */

/*
 * ways - ten 64-byte lines 4 KiB apart, so all in one D-cache set (address
 * bits 11:6). Address bit 12 picks the set's 4-way group (ways 0-3 or 4-7,
 * aq_lsu_dc.v:1213), and 4 KiB apart it alternates: five lines a group,
 * which fill its four ways and evict one (a write-back), so all 8 ways
 * fill and two lines are evicted. Each line is written with 8-, 4-, 2- and
 * 1-byte stores, then read back; `result` is the sum of every byte (with
 * MHCR 0x7f the lines' layout in all 8 ways and the dirty bits are what the
 * testbench reads).
 */

#include "hfim.h"

#define LINES 10
#define STRIDE 4096

static volatile unsigned char buf[LINES * STRIDE] __attribute__((aligned(4096)));

volatile unsigned int result;

int main(void) {
    fim_init();
    for (int k = 0; k < LINES; k++) {
        volatile unsigned char *l = buf + k * STRIDE;
        *(volatile unsigned long long *)(l + 0) = 0x0807060504030201ull * (k + 1);
        *(volatile unsigned long long *)(l + 8) = 0x1110f0e0d0c0b0a0ull + k;
        for (int i = 16; i < 32; i += 4) *(volatile unsigned int *)(l + i) = 0xa0b0c0d0u + 16 * k + i;
        for (int i = 32; i < 48; i += 2) *(volatile unsigned short *)(l + i) = (unsigned short)(0x5a00 + 8 * k + i);
        for (int i = 48; i < 64; i++) l[i] = (unsigned char)(k * 64 + i);
    }
    unsigned int s = 0;
    for (int k = 0; k < LINES; k++)
        for (int i = 0; i < 64; i++) s += buf[k * STRIDE + i];
    result = s;
    fim_exit(FIM_EXIT_SUCCESS);
}
