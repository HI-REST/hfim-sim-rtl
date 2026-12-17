#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 HI-REST and the HFIM contributors
# SPDX-License-Identifier: MIT
#
# Build the docker form: the image the manifest names (runtime.docker.image).
# `hfim sim install --path <this checkout>` runs it.
set -euo pipefail
cd "$(dirname "$0")"
version=$(sed -n 's/^version: *\([^ #]*\).*/\1/p' manifest.yaml)
docker build -t "hfim-sim-rtl:${version}" .
