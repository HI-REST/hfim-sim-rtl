# SPDX-FileCopyrightText: 2026 HI-REST and the HFIM contributors
# SPDX-License-Identifier: MIT
"""Tag the memories of a target list with their family.

    memories.py <memories.txt> < targets.json   -> targets.json, tagged

memories.txt holds one `<family> <regex>` per line (# comments); every
target of "kind": "memory" gets "family": the family of the first regular
expression that matches its whole name. A memory no line matches, or a
line that matches no memory, is an error: the list and the design
disagree. Flip-flops are left as they are.
"""
import json
import re
import sys

rules = []
with open(sys.argv[1]) as fh:
    for line in fh:
        line = line.split("#", 1)[0].split()
        if not line:
            continue
        family, rx = line
        rules.append((family, re.compile(rx), rx))
targets = json.load(sys.stdin)
used = set()
for t in targets:
    if t.get("kind") != "memory":
        continue
    for family, rx, src in rules:
        if rx.fullmatch(t["name"]):
            t["family"] = family
            used.add(src)
            break
    else:
        sys.exit(f"memory {t['name']} matches no line of {sys.argv[1]}")
unused = [src for _, _, src in rules if src not in used]
if unused:
    sys.exit(f"{sys.argv[1]}: {unused[0]} matches no memory")
print("[" + ",".join("\n " + json.dumps(t) for t in targets) + "\n]")
