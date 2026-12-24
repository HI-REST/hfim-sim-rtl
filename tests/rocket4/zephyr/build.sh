#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 HI-REST and the HFIM contributors
# SPDX-License-Identifier: MIT
#
# Build tests/rocket4/zephyr_pi.elf: zephyr_pi of the PolarFire Zephyr
# template (hfim-template-polarfire-zephyr-hardware d97489a, source
# unchanged) with its board and SMP conf, plus this directory's devicetree
# overlay (Rocket's harts, the UART at 0x60000000, the RAM node ending at
# the DRAM's end) and conf (no GPIO, no I2C). The image is linked at
# 0x81200000; the testbench writes the jump to it at 0x80000000. Built with
# Zephyr 8469084 (the study's checkout) and SDK 0.16.8.
#
#   tests/rocket4/zephyr/build.sh <template checkout> <zephyr checkout> <out dir>
# Needs the Zephyr SDK 0.16.8 (ZEPHYR_SDK_INSTALL_DIR), cmake, ninja, dtc and
# Zephyr's Python requirements.
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
T=${1:?template} Z=${2:?zephyr} B=${3:?out}
export ZEPHYR_BASE=$Z ZEPHYR_TOOLCHAIN_VARIANT=zephyr
cmake -B "$B" -S "$T/benchmarks/zephyr_pi" -GNinja -DBOARD=mpfs_discovery/polarfire/u54 -DBOARD_ROOT="$T/zephyr" \
    "-DEXTRA_CONF_FILE=$T/zephyr/smp_4cpu.conf;$T/zephyr/discovery_u54.conf;$HERE/rocket4.conf" \
    -DEXTRA_DTC_OVERLAY_FILE="$HERE/rocket4.overlay" -DZEPHYR_MODULES=
ninja -j"${HFIM_RTL_JOBS:-6}" -C "$B"
cp "$B/zephyr/zephyr.elf" "$HERE/../zephyr_pi.elf"
