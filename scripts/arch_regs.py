# SPDX-FileCopyrightText: 2026 HI-REST and the HFIM contributors
# SPDX-License-Identifier: MIT
"""Tag the architectural registers of a target list.

    arch_regs.py <arch_regs.txt> < targets.json   -> targets.json, tagged

arch_regs.txt holds one `<ISA name> <target name>` per line (# comments).
Each named target gets "arch_reg": "<ISA name>" (a core that does not know
the key reads the list as before). A name that is no target, or a target
named twice, is an error: the list and the design disagree.
"""
import json
import sys

names = {}
with open(sys.argv[1]) as fh:
    for line in fh:
        line = line.split("#", 1)[0].split()
        if not line:
            continue
        reg, target = line
        if target in names:
            sys.exit(f"{target} is named twice in {sys.argv[1]}")
        names[target] = reg
targets = json.load(sys.stdin)
seen = set()
for t in targets:
    if t["name"] in names:
        t["arch_reg"] = names[t["name"]]
        seen.add(t["name"])
missing = sorted(set(names) - seen)
if missing:
    sys.exit(f"{len(missing)} architectural registers are no target, e.g. {missing[0]}")
print("[" + ",".join("\n " + json.dumps(t) for t in targets) + "\n]")
