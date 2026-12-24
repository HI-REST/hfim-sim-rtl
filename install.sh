#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 HI-REST and the HFIM contributors
# SPDX-License-Identifier: MIT
#
# Build the native form into $HFIM_SIM_RTL, without root: Verilator 5.030
# (the release the image's base carries) from source into
# $HFIM_SIM_RTL/verilator, then the testbenches with it (PicoRV32, openC906
# and rocket4, scripts/build_design.sh, as the image). `hfim sim install --path <this
# checkout>` runs it with HFIM_RUNTIME=native and sets HFIM_SIM_RTL.
#
# Needs git, g++, make, autoconf, flex, bison, perl, patch and python3.
# Usage: HFIM_SIM_RTL=<prefix> ./install.sh
set -euo pipefail
ROOT="$(cd "$(dirname "$0")" && pwd)"
PREFIX="${HFIM_SIM_RTL:?set HFIM_SIM_RTL to the install prefix}"
VERILATOR_TAG=v5.030
VERILATOR_COMMIT=d6ba65ba75de7d854d6cf1ffcd43af82a1b4e9e3
JOBS="${HFIM_RTL_JOBS:-$(nproc)}"

missing=()
for tool in git g++ make autoconf flex bison perl patch python3; do
    command -v "$tool" >/dev/null || missing+=("$tool")
done
if [ ${#missing[@]} -gt 0 ]; then
    echo "hfim-sim-rtl native install needs: ${missing[*]}" >&2
    echo "on Debian or Ubuntu: sudo apt install git g++ make autoconf flex bison perl patch python3" >&2
    exit 3
fi
SRC="${VERILATOR_SRC:-$ROOT/build/verilator}"
mkdir -p "$PREFIX"
PREFIX="$(cd "$PREFIX" && pwd)"

if [ ! -x "$PREFIX/verilator/bin/verilator" ]; then
    if [ ! -d "$SRC/.git" ]; then
        git clone --depth 1 --branch "$VERILATOR_TAG" https://github.com/verilator/verilator "$SRC"
    fi
    got=$(git -C "$SRC" rev-parse HEAD)
    if [ "$got" != "$VERILATOR_COMMIT" ]; then
        echo "$SRC is at $got, not Verilator $VERILATOR_TAG ($VERILATOR_COMMIT)" >&2
        exit 1
    fi
    # The programs and their runtime only: the man pages need help2man.
    (cd "$SRC" && autoconf && ./configure --prefix="$PREFIX/verilator" \
        && make -j"$JOBS" verilator_exe \
        && make installbin installredirect installdata)
fi
"$PREFIX/verilator/bin/verilator" --version

# The verilated model is compiled with the host's g++ against this
# Verilator's runtime; the testbench needs neither once it is built.
HFIM_RTL_JOBS="$JOBS" "$ROOT/scripts/build_design.sh" "$PREFIX/verilator/bin/verilator" \
    "$PREFIX" "$ROOT/build/design"
cp "$ROOT/manifest.yaml" "$PREFIX/manifest.yaml"
echo "hfim-sim-rtl installed under $PREFIX"
