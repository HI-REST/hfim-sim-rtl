# SPDX-FileCopyrightText: 2026 HI-REST and the HFIM contributors
# SPDX-License-Identifier: MIT
"""The state elements dead by parameter (designs/picorv32/dead.txt).

    dead.py find [--top M --prefix P] <base.json> <final.json> <exclusion file>
                                                             -> the body of dead.txt
    dead.py tag <dead.txt> < targets.json                    -> targets.json, tagged

--top names the netlists' top module and --prefix the core's instance path
in it, with its dot (default: hfim_tb_env and "cpu.", PicoRV32's tb_env.v;
openC906: c906_top and "", the names below the wrapper as the testbench
names them).

find: from the two netlists scripts/dead_elements.ys writes, every bit of a
core variable that is a flip-flop in base.json and is no flip-flop in
final.json (Yosys removed it: nothing the testbench observes depends on it),
minus the exclusion file's names. A register file counts as a whole: it is
dead only when its memory cell is gone. One line per element:
`<name> <width> <bits>`, bits as ranges (0-31).

tag: the target list with every dead element tagged `"dead": "param"`, and
`"dead_bits": [..]` when only some of its bits are. The dead.txt header
names the sha256 of each file it was generated from; a file that changed
since is refused (regenerate with scripts/dead_elements.sh), as is a dead
element that is a target of another width. Dead elements that are no
target (Yosys infers a flip-flop for some variables the testbench does not
list, such as blocking temporaries of a clocked block) are skipped.
"""
import hashlib
import json
import re
import sys

PREFIX = "cpu."   # the core's instance in tb_env.v
TOP = "hfim_tb_env"


def flop_bits(path):
    module = json.load(open(path))["modules"][TOP]
    q, mems = set(), set()
    for cell in module["cells"].values():
        kind = cell["type"].upper()
        if "DFF" in kind or "DLATCH" in kind:
            q.update(b for b in cell["connections"]["Q"] if isinstance(b, int))
        elif kind.startswith("$MEM"):
            mems.add(cell["parameters"]["MEMID"].lstrip("\\"))
    return module["netnames"], q, mems


def ranges(bits):
    out, start = [], None
    for i, b in enumerate(bits):
        if start is None:
            start = b
        if i + 1 == len(bits) or bits[i + 1] != b + 1:
            out.append(str(start) if start == b else f"{start}-{b}")
            start = None
    return ",".join(out)


def parse_ranges(text):
    bits = []
    for part in text.split(","):
        lo, _, hi = part.partition("-")
        bits += range(int(lo), int(hi or lo) + 1)
    return bits


def find(base, final, exclusions):
    with open(exclusions) as fh:
        patterns = [re.compile(l.strip()) for l in fh if l.strip() and not l.startswith("#")]
    b_nets, b_q, b_mems = flop_bits(base)
    f_nets, f_q, f_mems = flop_bits(final)
    lines = []
    for net in sorted(b_nets):
        # A name Yosys made ($flatten..., $procmux...) is no variable.
        if not net.startswith(PREFIX) or net.startswith("$"):
            continue
        name = net[len(PREFIX):]
        if any(p.fullmatch(name) for p in patterns):
            continue
        bits = b_nets[net]["bits"]
        after = f_nets.get(net, {}).get("bits", [])
        dead = [i for i, b in enumerate(bits) if b in b_q
                and not (i < len(after) and after[i] in f_q)]
        if dead:
            lines.append(f"{name} {len(bits)} {ranges(dead)}")
    for mem in sorted(b_mems - f_mems):
        if mem.startswith(PREFIX) and not any(p.fullmatch(mem[len(PREFIX):]) for p in patterns):
            lines.append(f"{mem[len(PREFIX):]} memory all")
    print("\n".join(lines))


def tag(dead_txt):
    dead, problems, skipped = {}, [], []
    for line in open(dead_txt):
        if line.startswith("# sha256 "):
            digest, path = line.split()[2:4]
            with open(path, "rb") as fh:
                if hashlib.sha256(fh.read()).hexdigest() != digest:
                    problems.append(f"{path} changed since {dead_txt} was generated")
        elif line.strip() and not line.startswith("#"):
            name, width, bits = line.split()
            dead[name] = (width, bits)
    targets = json.load(sys.stdin)
    names = {t["name"] for t in targets}
    for name, (width, bits) in dead.items():
        if width == "memory":
            # Its words (PicoRV32's cpuregs[N]), or the memory as one
            # target ("kind": "memory", openC906's arrays from 0.7.0).
            words = [t for t in targets if t["name"].startswith(name + "[")
                     or (t["name"] == name and t.get("kind") == "memory")]
            if not words:
                skipped.append(name)
            for t in words:
                t["dead"] = "param"
            continue
        if name not in names:
            skipped.append(name)
    for t in targets:
        if t["name"] not in dead or dead[t["name"]][0] == "memory":
            continue
        width, bits = dead[t["name"]]
        if int(width) != t["width"]:
            problems.append(f"{t['name']}: width {t['width']}, {dead_txt} says {width}")
            continue
        t["dead"] = "param"
        bits = parse_ranges(bits)
        if len(bits) < t["width"]:
            t["dead_bits"] = bits
    if problems:
        sys.exit("dead.py: " + "; ".join(problems) + " (regenerate it: scripts/dead_elements.sh)")
    if skipped:
        print(f"dead.py: dead but no target: {' '.join(skipped)}", file=sys.stderr)
    print("[" + ",".join("\n " + json.dumps(t) for t in targets) + "\n]")


if __name__ == "__main__":
    if sys.argv[1] == "find":
        args = sys.argv[2:]
        while args and args[0] in ("--top", "--prefix"):
            if args[0] == "--top":
                TOP = args[1]
            else:
                PREFIX = args[1]
            args = args[2:]
        find(*args[:3])
    elif sys.argv[1] == "tag":
        tag(sys.argv[2])
    else:
        sys.exit(__doc__)
