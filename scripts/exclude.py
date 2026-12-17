# SPDX-FileCopyrightText: 2026 HI-REST and the HFIM contributors
# SPDX-License-Identifier: MIT
"""Filter stdin names through an exclusion file (one regex per line)."""
import re
import sys

with open(sys.argv[1]) as fh:
    patterns = [re.compile(l.strip()) for l in fh if l.strip() and not l.startswith("#")]
for name in sys.stdin.read().split():
    if not any(p.fullmatch(name) for p in patterns):
        print(name)
