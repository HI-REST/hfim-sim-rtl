# SPDX-FileCopyrightText: 2026 HI-REST and the HFIM contributors
# SPDX-License-Identifier: MIT
"""Drop the names an exclusion file matches (one regex per line, matched
against the whole name).

    exclude.py <file> < names         one name per line in, the kept ones out
    exclude.py --json <file> < json   a target list (--list-targets) in, the kept targets out
"""
import json
import re
import sys

args = sys.argv[1:]
as_json = args[0] == "--json"
with open(args[-1]) as fh:
    patterns = [re.compile(l.strip()) for l in fh if l.strip() and not l.startswith("#")]


def kept(name):
    return not any(p.fullmatch(name) for p in patterns)


if as_json:
    targets = [t for t in json.load(sys.stdin) if kept(t["name"])]
    print("[" + ",".join("\n " + json.dumps(t) for t in targets) + "\n]")
else:
    for name in sys.stdin.read().split():
        if kept(name):
            print(name)
