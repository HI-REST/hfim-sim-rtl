#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 HI-REST and the HFIM contributors
# SPDX-License-Identifier: MIT
#
# Regenerate designs/rocket4/verilog from Rocket Chip. Nobody needs to run
# this to build or use the package: the generated Verilog is in the
# repository. It is here so that the Verilog can be checked against its
# sources: the same commits and tools give the same files (verilog.sha256).
#
#   designs/rocket4/generate.sh <workdir> [<outdir>] [<config>]
#
# <outdir> defaults to <workdir>/verilog, <config> to HfimRocket4Config
# (HfimConfigs.scala). Needs git, a JDK 17 (`java`), mill 0.11.1, firtool
# 1.62.1 (CIRCT) and dtc (the device-tree compiler: Rocket Chip compiles
# the boot ROM's device tree), on PATH or as JAVA, MILL, FIRTOOL and DTC.
# Measured with Temurin 17.0.21.1+2, mill 0.11.1 (sha256 a86f8376...),
# firtool 1.62.1 (firrtl-bin-linux-x64.tar.gz, sha256 c3881585...) and dtc
# 1.7.2; mill downloads Scala 2.13.12 and chisel 6.7.0 from Maven Central.
# A rocket-chip checkout of the commit below may be given as
# ROCKET_CHIP_SRC (cloned, not changed); otherwise it is cloned from GitHub.
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
WORK="${1:?usage: generate.sh <workdir> [<outdir>] [<config>]}"
OUT="${2:-$WORK/verilog}"
CONFIG="${3:-HfimRocket4Config}"
JAVA="${JAVA:-java}" MILL="${MILL:-mill}" FIRTOOL="${FIRTOOL:-firtool}" DTC="${DTC:-dtc}"
JOBS="${HFIM_RTL_JOBS:-6}"

# The sources, by commit (rocket-chip master of 2026-11-24 and its submodules).
ROCKET_CHIP=052ab7b5bfc43d21022399bdb3561874286a3eaa
declare -A SUB=(
    [dependencies/cde]=52768c97a27b254c0cc0ac9401feb55b29e18c28
    [dependencies/chisel]=e3bcc90db37f1aec9f8048813f4f0666098d9bee
    [dependencies/diplomacy]=fe5e131d4fc8adec14a3ce4a4935bb5c0a269871
    [dependencies/hardfloat]=d93aa570806013dea479a92ba9bb33d1f2d4f69f
)
FIRTOOL_VERSION=1.62.1

"$FIRTOOL" --version | grep -q "CIRCT firtool-$FIRTOOL_VERSION" \
    || { echo "firtool $FIRTOOL_VERSION needed (chisel 6.7.0's etc/circt.json)" >&2; exit 3; }
"$DTC" --version >/dev/null
"$JAVA" -version 2>&1 | grep -q 'version "17' || { echo "a JDK 17 is needed" >&2; exit 3; }
mkdir -p "$WORK"
WORK="$(cd "$WORK" && pwd)"
RC="$WORK/rocket-chip"
if [ ! -d "$RC/.git" ]; then
    git clone "${ROCKET_CHIP_SRC:-https://github.com/chipsalliance/rocket-chip}" "$RC"
fi
git -C "$RC" checkout -q "$ROCKET_CHIP"
if [ -n "${ROCKET_CHIP_SRC:-}" ]; then
    # Submodules from the given checkout's own clones (no network).
    for p in "${!SUB[@]}"; do
        git -C "$RC" config "submodule.$p.url" "$ROCKET_CHIP_SRC/.git/modules/$p"
    done
fi
git -C "$RC" -c protocol.file.allow=always submodule update --init "${!SUB[@]}"
for p in "${!SUB[@]}"; do
    got=$(git -C "$RC/$p" rev-parse HEAD)
    [ "$got" = "${SUB[$p]}" ] || { echo "$p is at $got, not ${SUB[$p]}" >&2; exit 1; }
done
cp "$HERE/HfimConfigs.scala" "$RC/src/main/scala/system/HfimConfigs.scala"

# Elaborate (Chisel -> FIRRTL), then lower (firtool -> SystemVerilog). The
# generator must run in the checkout: it reads ./bootrom/bootrom.img.
export PATH="$(dirname "$(command -v "$DTC")"):$PATH"
(cd "$RC" && "$MILL" -i -j "$JOBS" 'rocketchip[6.7.0].assembly')
CH="$WORK/chirrtl-$CONFIG"
rm -rf "${CH:?}"
mkdir -p "$CH"
(cd "$RC" && "$JAVA" -Xmx8g -jar out/rocketchip/6.7.0/assembly.dest/out.jar --dir "$CH" \
    --top freechips.rocketchip.system.TestHarness --config "freechips.rocketchip.system.$CONFIG")
rm -rf "${OUT:?}"
mkdir -p "$OUT"
# rocket-chip's build.sc also passes -dedup, which firtool 1.62.1 no longer
# has (deduplication is its default).
"$FIRTOOL" "$CH/TestHarness.fir" --annotation-file="$CH/TestHarness.anno.json" \
    --disable-annotation-unknown -O=release --split-verilog \
    --lowering-options=disallowLocalVariables -o="$OUT"
# The clock gate's blackbox, which firtool does not copy; SimDTM.cc (the
# debug transport's host side, fesvr) is not used: the testbench answers
# the DPI call itself.
cp "$RC/src/main/resources/vsrc/EICG_wrapper.v" "$OUT/"
rm -f "$OUT/SimDTM.cc"
sed -i '/SimDTM\.cc/d' "$OUT/filelist.f" "$OUT/firrtl_black_box_resource_files.f"
echo ./EICG_wrapper.v >> "$OUT/filelist.f"
cp "$CH/freechips.rocketchip.system.$CONFIG.dts" "$OUT/rocket4.dts"
echo "generated $CONFIG into $OUT"
