# SPDX-FileCopyrightText: 2026 HI-REST and the HFIM contributors
# SPDX-License-Identifier: MIT
"""The state elements of a hierarchical design, from Verilator's JSON AST
(--json-only), named by their instance path below the top module.

The same rule as state_elements.py (a variable some always block assigns
with a non-blocking assignment, ASSIGNDLY), applied to every module and
expanded over the instance tree: one name per instance, e.g.
x_cpu_top.x_aq_top_0.x_aq_core.x_aq_idu_top.x_aq_idu_id_gpr.x_aq_idu_id_gpr_gated_reg_1.reg_dout

Generate blocks are part of the path the way Verilator's VPI names them
(HART_ARB[0]); a for-generate's outer block is not.

A variable whose type is an unpacked array (a memory: a cache's data or
tag array, a branch history table) is a state element only with
--memories; without it the flip-flops alone are listed.

    state_elements_hier.py [--memories] [--exclude FILE] <ast.json> <top>
        one name per line, sorted, minus the names FILE matches (one regular
        expression per line, matched against the whole name)
    state_elements_hier.py --vlt [--memories] [--exclude FILE] <ast.json> <top>
        a Verilator configuration that makes exactly those variables public
        (public_flat_rw), instead of --public-flat-rw on every signal. A rule
        names a module's variable, so it makes the variable public in every
        instance of the module; only the listed names become fault targets.
"""
import json
import re
import sys

sys.setrecursionlimit(100000)


def lhs_varps(node, out):
    """The VAR addresses an assignment's left-hand side writes."""
    if isinstance(node, list):
        for n in node:
            lhs_varps(n, out)
        return
    if not isinstance(node, dict):
        return
    if node.get("type") == "VARREF":
        out.add(node["varp"])
        return
    for key in ("fromp", "lhsp"):
        if key in node:
            lhs_varps(node[key], out)


def scope_name(begin):
    """The VPI scope a generate block adds, or None for a for-generate's wrapper."""
    if not begin.get("generate"):
        return None
    name = begin.get("name") or ""
    kids = begin.get("stmtsp") or []
    if kids and all(k.get("type") == "BEGIN" and (k.get("name") or "").startswith(name + "[") for k in kids):
        return None
    return name or None


def dtypes(node, out):
    """Every dtype node of the tree, by address."""
    if isinstance(node, list):
        for n in node:
            dtypes(n, out)
        return
    if not isinstance(node, dict):
        return
    if str(node.get("type", "")).endswith("DTYPE") and "addr" in node:
        out[node["addr"]] = node
    for value in node.values():
        if isinstance(value, (list, dict)):
            dtypes(value, out)


class Module:
    def __init__(self, mod):
        self.vars = {}    # VAR addr -> scoped name inside the module
        self.dtype = {}   # VAR addr -> its dtype address
        self.nba = set()  # VAR addrs assigned with <=
        self.cells = []   # (scoped instance name, module addr)
        self._walk(mod.get("stmtsp") or [], "")

    def _walk(self, node, prefix):
        if isinstance(node, list):
            for n in node:
                self._walk(n, prefix)
            return
        if not isinstance(node, dict):
            return
        t = node.get("type")
        if t == "VAR":
            self.vars[node["addr"]] = prefix + node["name"]
            self.dtype[node["addr"]] = node.get("dtypep")
        elif t == "CELL":
            self.cells.append((prefix + node["name"], node["modp"]))
            return
        elif t == "ASSIGNDLY":
            lhs_varps(node.get("lhsp"), self.nba)
        elif t == "BEGIN":
            s = scope_name(node)
            inner = prefix + s + "." if s else prefix
            self._walk(node.get("stmtsp") or [], inner)
            return
        for key, value in node.items():
            if isinstance(value, (list, dict)):
                self._walk(value, prefix)


def main():
    args = sys.argv[1:]
    vlt = memories = False
    exclude = []
    while args and args[0].startswith("--"):
        flag = args.pop(0)
        if flag == "--vlt":
            vlt = True
        elif flag == "--memories":
            memories = True
        elif flag == "--exclude":
            with open(args.pop(0)) as fh:
                exclude = [re.compile(l.strip()) for l in fh if l.strip() and not l.startswith("#")]
        else:
            sys.exit(f"unknown option {flag}")
    ast, top = args[0], args[1]
    with open(ast) as fh:
        tree = json.load(fh)
    types = {}
    dtypes(tree, types)
    mods = {m["addr"]: m for m in tree["modulesp"]}
    by_name = {m["name"]: m["addr"] for m in tree["modulesp"]}
    if top not in by_name:
        sys.exit(f"no module {top}")
    cache = {}

    def info(addr):
        if addr not in cache:
            cache[addr] = Module(mods[addr])
        return cache[addr]

    def is_memory(dtype):
        return (types.get(dtype) or {}).get("type") == "UNPACKARRAYDTYPE"

    names = []
    rules = set()

    def expand(addr, path):
        m = info(addr)
        src = mods[addr].get("origName") or mods[addr]["name"]
        for v in m.nba:
            if v not in m.vars or (is_memory(m.dtype.get(v)) and not memories):
                continue
            name = path + m.vars[v]
            if any(p.fullmatch(name) for p in exclude):
                continue
            names.append(name)
            rules.add((src, m.vars[v].rsplit(".", 1)[-1]))
        for inst, sub in m.cells:
            if sub in mods:
                expand(sub, path + inst + ".")

    expand(by_name[top], "")
    if not names:
        sys.exit(f"no non-blocking assignment found below {top}")
    if vlt:
        print("`verilator_config")
        for mod, var in sorted(rules):
            print(f'public_flat_rw -module "{mod}" -var "{var}"')
    else:
        print("\n".join(sorted(set(names))))


if __name__ == "__main__":
    main()
