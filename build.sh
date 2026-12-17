#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 HI-REST and the HFIM contributors
# SPDX-License-Identifier: MIT
#
# Build the docker form: the image the manifest names (runtime.docker.image).
# `hfim sim install --path <this checkout>` runs it.
set -euo pipefail
cd "$(dirname "$0")"
version=$(sed -n 's/^version: *\([^ #]*\).*/\1/p' manifest.yaml)
revision=$(git rev-parse HEAD 2>/dev/null || echo unknown)
# linux/amd64 on every host, as the other packages' images: an arm64 host
# runs it emulated.
docker build ${DOCKER_BUILD_ARGS:-} --platform linux/amd64 \
    --build-arg VERSION="$version" --build-arg REVISION="$revision" \
    -t "hfim-sim-rtl:${version}" -t hfim-sim-rtl:latest .
echo "built hfim-sim-rtl:${version}"
