#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 HI-REST and the HFIM contributors
# SPDX-License-Identifier: MIT
#
# Verilate the package's designs with HFIM's testbenches into a prefix. The
# Dockerfile and install.sh both run it, so the two forms build the same way:
#
#   <prefix>/bin/hfim-rtl-picorv32           the PicoRV32 testbench
#   <prefix>/share/picorv32/targets.json     its fault targets
#   <prefix>/share/picorv32/SHA256SUMS       their hash and the design's
#   <prefix>/bin/hfim-rtl-c906               the openC906 testbench
#   <prefix>/share/c906/targets.json         its fault targets
#   <prefix>/share/c906/SHA256SUMS           their hash, the file list's and the patches'
#   <prefix>/bin/hfim-rtl-rocket4            the rocket4 testbench (0.9.0)
#   <prefix>/share/rocket4/targets.json      its fault targets (4 x 31 integer registers)
#   <prefix>/share/rocket4/SHA256SUMS        their hash and the generated Verilog's
#
# Usage: scripts/build_design.sh <verilator> <prefix> <scratch dir> [design...]
#        (designs: picorv32 c906 rocket4; default all three)
#
# The C906's memories (the cache data and tag arrays, the branch history
# table, the JTLB, a few register arrays) are targets from 0.7.0, one entry
# per memory ("kind": "memory", its width and depth) with its family from
# designs/c906/memories.txt.
set -euo pipefail
VERILATOR=$1 PREFIX=$2 WORK=$3
shift 3
DESIGNS=("$@")
[ ${#DESIGNS[@]} -gt 0 ] || DESIGNS=(picorv32 c906 rocket4)
cd "$(dirname "$0")/.."
ROOT=$PWD
JOBS="${HFIM_RTL_JOBS:-4}"

picorv32() {
mkdir -p "$WORK" "$PREFIX/bin" "$PREFIX/share/picorv32"
# The state elements: variables assigned with a non-blocking assignment,
# from Verilator's own AST, minus the design's exclusions.
"$VERILATOR" --json-only --json-only-output "$WORK/ast.json" -Wno-fatal -Wno-lint -Wno-style \
    --top-module picorv32 designs/picorv32/picorv32.v
python3 scripts/state_elements.py "$WORK/ast.json" picorv32 \
    | python3 scripts/exclude.py designs/picorv32/exclude.txt > "$WORK/state_elements.txt"
# --savable: the testbench saves and restores the model (checkpoints, PROTOCOL.md).
"$VERILATOR" --cc --exe --build -j "$JOBS" -O2 --vpi --public-flat-rw --savable \
    -Wno-fatal -Wno-lint -Wno-style --top-module picorv32 -Mdir "$WORK/obj" \
    designs/picorv32/picorv32.v "$PWD/tb/tb_picorv32.cpp" -o hfim-rtl-picorv32
cp "$WORK/obj/hfim-rtl-picorv32" "$PREFIX/bin/"
# The targets Yosys finds dead with these parameters (no -G above: the
# defaults, as designs/picorv32/tb_env.v) are tagged "dead": "param" from the
# committed designs/picorv32/dead.txt (scripts/dead_elements.sh).
# x1..x31 are tagged with their name ("arch_reg": "x10", arch_regs.txt), as
# the C906's.
"$PREFIX/bin/hfim-rtl-picorv32" --list-targets "$WORK/state_elements.txt" \
    | python3 scripts/exclude.py --json designs/picorv32/exclude.txt \
    | python3 scripts/arch_regs.py designs/picorv32/arch_regs.txt \
    | python3 scripts/dead.py tag designs/picorv32/dead.txt \
    > "$PREFIX/share/picorv32/targets.json"
cp designs/picorv32/picorv32.v designs/picorv32/COPYING "$PREFIX/share/picorv32/"
(cd "$PREFIX/share/picorv32" && sha256sum targets.json picorv32.v > SHA256SUMS)
rm -rf "$WORK/obj" "$WORK/ast.json" "$WORK/state_elements.txt"
}

c906() {
local W="$WORK/c906" S="$WORK/c906/src" share="$PREFIX/share/c906"
local warn="-Wno-fatal -Wno-lint -Wno-style -Wno-UNOPTFLAT -Wno-MULTIDRIVEN"
rm -rf "$W" && mkdir -p "$W" "$PREFIX/bin" "$share"
# The vendored sources are upstream's, file for file (scripts/openc906_check.sh
# compares them with the pinned commit and this list).
(cd designs/c906/openc906 && sha256sum --quiet -c ../openc906.sha256) || {
    echo "designs/c906/openc906 differs from designs/c906/openc906.sha256" >&2; exit 1; }
# The vendored openC906 subset (designs/c906/openc906, as upstream has it)
# with the patches Verilator needs, in the scratch dir: the checkout is
# never modified.
cp -a designs/c906 "$S"
for p in "$S"/patches/*.patch; do
    patch -s -p1 -d "$S/openc906" < "$p"
done
cd "$S"
local srcs
srcs=$(grep -v '^//' c906.f)
# The state elements: as PicoRV32's, over the instance tree (one name per
# instance), the flip-flops and the memories; the generated .vlt makes
# exactly those variables public, so the rest of the design is optimised as
# if it had no VPI (G0: --public-flat-rw costs 4x).
# shellcheck disable=SC2086
"$VERILATOR" --json-only --json-only-output "$W/ast.json" $warn --top-module c906_top $srcs
python3 "$ROOT/scripts/state_elements_hier.py" --memories --exclude exclude.txt "$W/ast.json" c906_top \
    > "$W/state_elements.txt"
python3 "$ROOT/scripts/state_elements_hier.py" --vlt --memories --exclude exclude.txt "$W/ast.json" c906_top \
    > "$W/targets.vlt"
rm -f "$W/ast.json"
# The register files' read indices and write strobes, read (not written) by
# the testbench: the golden's last read and write of each register
# (checkpoints, state_equal_at_end), --read-trace and
# --trace-retire.
for v in dp_gpr_src0_reg dp_gpr_src1_reg dp_gpr_src2_reg dp_gpr_wb0_vld dp_gpr_wb1_vld; do
    echo "public_flat_rd -module \"aq_idu_id_gpr\" -var \"$v\""
done >> "$W/targets.vlt"
for v in dp_gpr_fp_src0_reg dp_gpr_fp_src1_reg dp_gpr_fp_src2_reg vpu_vidu_fp_wb_vld vpu_vidu_fp_wb_reg; do
    echo "public_flat_rd -module \"aq_vidu_vid_gpr_fp\" -var \"$v\""
done >> "$W/targets.vlt"
# The store buffer entries' pop strobe (0.8.0): the core's stores, as
# --cache-trace checks the D-cache's dirty lines against them.
echo 'public_flat_rd -module "aq_lsu_stb_entry" -var "stb_entry_pop_vld_x"' >> "$W/targets.vlt"
# shellcheck disable=SC2086
"$VERILATOR" --cc --exe --build -j "$JOBS" -O3 --vpi --savable --x-assign fast --x-initial fast \
    -MAKEFLAGS OPT_FAST=-O2 $warn --top-module c906_top -Mdir "$W/obj" \
    "$W/targets.vlt" $srcs "$ROOT/tb/tb_c906.cpp" -o hfim-rtl-c906
cp "$W/obj/hfim-rtl-c906" "$PREFIX/bin/"
cd "$ROOT"
# The general-purpose registers x1..x31 are tagged with their name
# ("arch_reg": "x10"), so a campaign can name them as the ISA does; the
# targets Yosys finds dead with this wrapper's ties (designs/c906/dead.txt,
# scripts/dead_elements.sh c906) are tagged "dead": "param". The dead
# flip-flops that are no target (port aliases, Yosys's own) are skipped.
# Each memory gets its family (designs/c906/memories.txt).
"$PREFIX/bin/hfim-rtl-c906" --list-targets "$W/state_elements.txt" \
    | python3 scripts/exclude.py --json designs/c906/exclude.txt \
    | python3 scripts/arch_regs.py designs/c906/arch_regs.txt \
    | python3 scripts/dead.py tag designs/c906/dead.txt 2> "$W/dead.err" \
    | python3 scripts/memories.py designs/c906/memories.txt \
    > "$share/targets.json"
cp designs/c906/openc906/LICENSE "$share/LICENSE.openc906"
cp designs/c906/c906.f designs/c906/memories.txt "$share/"
cp designs/c906/patches/*.patch "$share/"
(cd "$share" && sha256sum targets.json c906.f memories.txt ./*.patch > SHA256SUMS)
rm -rf "$W"
}

rocket4() {
local W="$WORK/rocket4" V="$ROOT/designs/rocket4/verilog" share="$PREFIX/share/rocket4"
rm -rf "$W" && mkdir -p "$W" "$PREFIX/bin" "$share"
# The generated Verilog is Rocket Chip's, file for file (designs/rocket4/generate.sh).
(cd "$V" && sha256sum --quiet -c ../verilog.sha256) || {
    echo "designs/rocket4/verilog differs from designs/rocket4/verilog.sha256" >&2; exit 1; }
sed 's|^\./||; s|^|'"$V"'/|' "$V/filelist.f" > "$W/files.f"
# As the study's build: SYNTHESIS (no simulation-only prints and asserts),
# PRINTF_COND=0, the same -O3 / x-assign / x-initial / OPT_FAST as openC906's;
# rocket4.vlt makes public only what the testbench reads and writes.
"$VERILATOR" --cc --exe --build -j "$JOBS" -O3 --savable --x-assign fast --x-initial fast --no-timing \
    -Wno-fatal -Wno-WIDTH -Wno-UNOPTTHREADS -Wno-STMTDLY -Wno-LATCH \
    --top-module TestHarness -Mdir "$W/obj" +define+SYNTHESIS '+define+PRINTF_COND=0' \
    --output-split 20000 --output-split-cfuncs 20000 -MAKEFLAGS OPT_FAST=-O2 \
    "$ROOT/designs/rocket4/rocket4.vlt" -f "$W/files.f" \
    "$ROOT/tb/tb_rocket4.cpp" -o hfim-rtl-rocket4
cp "$W/obj/hfim-rtl-rocket4" "$PREFIX/bin/"
"$PREFIX/bin/hfim-rtl-rocket4" --list-targets > "$share/targets.json"
cp designs/rocket4/LICENSE.SiFive designs/rocket4/LICENSE.Berkeley designs/rocket4/LICENSE.hardfloat \
    designs/rocket4/verilog.sha256 "$share/"
(cd "$share" && sha256sum targets.json verilog.sha256 > SHA256SUMS)
rm -rf "$W"
}

for d in "${DESIGNS[@]}"; do
    case $d in
        picorv32) picorv32 ;;
        c906) c906 ;;
        rocket4) rocket4 ;;
        *) echo "unknown design $d (picorv32, c906, rocket4)" >&2; exit 2 ;;
    esac
done
