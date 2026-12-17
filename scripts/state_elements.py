# SPDX-FileCopyrightText: 2026 HI-REST and the HFIM contributors
# SPDX-License-Identifier: MIT
"""The state elements of a module, from Verilator's JSON AST (--json-only).

A state element is a variable the module assigns with a non-blocking
assignment (`<=`, ASSIGNDLY in the AST): a flip-flop, or a word of a memory
written that way. A variable assigned only with blocking assignments is
combinational logic, recomputed on the next evaluation, and is no target.

    python3 state_elements.py <ast.json> <module>   -> one name per line, sorted
"""
import json
import sys


def lhs_vars(node, out):
    """The variable names an assignment's left-hand side writes."""
    if isinstance(node, list):
        for n in node:
            lhs_vars(n, out)
        return
    if not isinstance(node, dict):
        return
    if node.get("type") == "VARREF":
        out.add(node["name"])
        return
    # SEL / ARRAYSEL: the written variable is the one selected from.
    for key in ("fromp", "lhsp"):
        if key in node:
            lhs_vars(node[key], out)


def walk(node, module, inside, out):
    if isinstance(node, list):
        for n in node:
            walk(n, module, inside, out)
        return
    if not isinstance(node, dict):
        return
    if node.get("type") == "MODULE":
        inside = node.get("name") == module
    if inside and node.get("type") == "ASSIGNDLY":
        lhs_vars(node.get("lhsp"), out)
    for key, value in node.items():
        if isinstance(value, (list, dict)):
            walk(value, module, inside, out)


def main():
    ast, module = sys.argv[1], sys.argv[2]
    with open(ast) as fh:
        tree = json.load(fh)
    names = set()
    walk(tree, module, False, names)
    if not names:
        sys.exit(f"no non-blocking assignment found in module {module}")
    print("\n".join(sorted(names)))


if __name__ == "__main__":
    main()
