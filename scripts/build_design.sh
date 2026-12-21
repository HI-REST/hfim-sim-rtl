#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 HI-REST and the HFIM contributors
# SPDX-License-Identifier: MIT
#
# Verilate PicoRV32 with HFIM's testbench into a prefix. The Dockerfile and
# install.sh both run it, so the two forms build the same way:
#
#   <prefix>/bin/hfim-rtl-picorv32           the testbench
#   <prefix>/share/picorv32/targets.json     the fault targets
#   <prefix>/share/picorv32/SHA256SUMS       their hash and the design's
#
# Usage: scripts/build_design.sh <verilator> <prefix> <scratch dir>
set -euo pipefail
VERILATOR=$1 PREFIX=$2 WORK=$3
cd "$(dirname "$0")/.."
mkdir -p "$WORK" "$PREFIX/bin" "$PREFIX/share/picorv32"
# The state elements: variables assigned with a non-blocking assignment,
# from Verilator's own AST, minus the design's exclusions.
"$VERILATOR" --json-only --json-only-output "$WORK/ast.json" -Wno-fatal -Wno-lint -Wno-style \
    --top-module picorv32 designs/picorv32/picorv32.v
python3 scripts/state_elements.py "$WORK/ast.json" picorv32 \
    | python3 scripts/exclude.py designs/picorv32/exclude.txt > "$WORK/state_elements.txt"
# --savable: the testbench saves and restores the model (checkpoints, PROTOCOL.md).
"$VERILATOR" --cc --exe --build -j "${HFIM_RTL_JOBS:-4}" -O2 --vpi --public-flat-rw --savable \
    -Wno-fatal -Wno-lint -Wno-style --top-module picorv32 -Mdir "$WORK/obj" \
    designs/picorv32/picorv32.v "$PWD/tb/tb_picorv32.cpp" -o hfim-rtl-picorv32
cp "$WORK/obj/hfim-rtl-picorv32" "$PREFIX/bin/"
# The targets Yosys finds dead with these parameters (no -G above: the
# defaults, as designs/picorv32/tb_env.v) are tagged "dead": "param" from the
# committed designs/picorv32/dead.txt (scripts/dead_elements.sh).
"$PREFIX/bin/hfim-rtl-picorv32" --list-targets "$WORK/state_elements.txt" \
    | python3 scripts/exclude.py --json designs/picorv32/exclude.txt \
    | python3 scripts/dead.py tag designs/picorv32/dead.txt \
    > "$PREFIX/share/picorv32/targets.json"
cp designs/picorv32/picorv32.v designs/picorv32/COPYING "$PREFIX/share/picorv32/"
(cd "$PREFIX/share/picorv32" && sha256sum targets.json picorv32.v > SHA256SUMS)
rm -rf "$WORK/obj" "$WORK/ast.json" "$WORK/state_elements.txt"
