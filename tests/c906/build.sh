#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 HI-REST and the HFIM contributors
# SPDX-License-Identifier: MIT
#
# Build the openC906 test programs: sum, uart, mmult, ways, alias, alias2, evict, postexit and hang, each with MHCR 0x71
# (D-cache off) and 0x7f (D-cache on), into <name>_mhcr<71|7f>.elf here.
# hfim-sdk 1.6.0 (its build.sh, riscv64-unknown-elf-gcc on the host), the C906
# template's link.ld and start.S with the MHCR value substituted, -O1.
#
#   tests/c906/build.sh <hfim-sdk 1.6.0 directory>
set -euo pipefail
SDK=${1:?usage: build.sh <hfim-sdk directory>}
HERE=$(cd "$(dirname "$0")" && pwd)
WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT
for m in 71 7f; do
    mkdir -p "$WORK/start_$m"
    sed "s/li t0, MHCR/li t0, 0x$m/" "$HERE/start.S" > "$WORK/start_$m/start.S"
    cp "$HERE/link.ld" "$WORK/start_$m/"
    for p in sum uart mmult ways alias alias2 evict postexit hang; do
        b="$WORK/${p}_$m"
        mkdir -p "$b"
        cp "$HERE/$p.c" "$b/main.c"
        "$SDK/build.sh" "$b" --arch riscv64 --target qemu-bare --startup "$WORK/start_$m" --optflag O1 \
            --runtime nostdlib > "$b.log"
        cp "$b"/build/*_riscv64.elf "$HERE/${p}_mhcr$m.elf"
    done
done
ls -l "$HERE"/*_mhcr*.elf
