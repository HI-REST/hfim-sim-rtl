#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 HI-REST and the HFIM contributors
# SPDX-License-Identifier: MIT
#
# Check the vendored openC906 (designs/c906/openc906) against upstream: clone
# https://github.com/T-Head-Semi/openc906 at the pinned commit into a scratch
# dir and compare every vendored file, byte for byte, with the file there;
# then check designs/c906/openc906.sha256 (which build_design.sh checks before
# every build) lists exactly those files with those hashes.
#
# Usage: scripts/openc906_check.sh        needs git and network
set -euo pipefail
COMMIT=b0c06eb1f8b3bae663bd8b87eac89ff48e68a57f
cd "$(dirname "$0")/.."
V=designs/c906/openc906
WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT
git clone -q https://github.com/T-Head-Semi/openc906 "$WORK/up"
git -C "$WORK/up" checkout -q "$COMMIT"
bad=0
while IFS= read -r f; do
    cmp -s "$V/$f" "$WORK/up/$f" || { echo "differs from upstream: $f" >&2; bad=1; }
done < <(cd "$V" && find . -type f | sed 's#^\./##' | sort)
(cd "$V" && find . -type f | sort | sed 's#^\./##' | xargs sha256sum) | diff -u designs/c906/openc906.sha256 - \
    || { echo "designs/c906/openc906.sha256 is not the vendored tree" >&2; bad=1; }
[ $bad = 0 ] && echo "$V: $(wc -l < designs/c906/openc906.sha256) files equal to openc906 $COMMIT"
exit $bad
