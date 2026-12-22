#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 HI-REST and the HFIM contributors
# SPDX-License-Identifier: MIT
#
# Build the rocket4 bare-metal test programs (map.S, next_read.S, long.S,
# evict.S) into
# <name>.elf here, with the host's riscv64-unknown-elf-gcc (hfim-sdk 1.6's).
#
#   tests/rocket4/build.sh
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
CC=${CC:-riscv64-unknown-elf-gcc}
for p in map next_read long evict; do
    "$CC" -march=rv64gc -mabi=lp64d -nostdlib -nostartfiles -static -T "$HERE/link.ld" \
        -o "$HERE/$p.elf" "$HERE/$p.S"
done
