# SPDX-FileCopyrightText: 2026 HI-REST and the HFIM contributors
# SPDX-License-Identifier: MIT
"""The testbenches of a built prefix (HFIM_SIM_RTL=<prefix>, the native form's
root): the read trace, state_equal_at_end, fault.instret and the
propagation of a written flop (0.5.0); memory faults, sp_min, the RAM read
trace and the target list's kind and arch_reg (0.6.0); openC906's memories as
targets, a fault in a cache word and the golden's cache trace (0.7.0); the
D-cache on: the result read through it, its layout, dirty bits and check, a
fault in its data and early stop, and the MHCR trace (0.8.0). HFIM's own tests
(tests/test_rtl_*.py in hfim) cover the rest of the contract.

    HFIM_SIM_RTL=<prefix> python3 -m pytest tests

`sum.hex` is the PicoRV32 program of the README (741 cycles, a0 the
accumulator); `sum_riscv32.elf` is HFIM's `sum` for PicoRV32 (851 cycles,
`result` at 0x2e4); `sum_riscv64.elf` is HFIM's `sum` built for the openC906
design (1699 cycles from 0.8.0, 1702 before the sysmap patch; a3 = x13 the
accumulator, `result` at 0x80000250). `c906/` holds sum, uart, mmult and ways
built with MHCR 0x71 (D-cache off) and 0x7f (on), their sources and
build.sh.
"""
import json
import os
import re
import subprocess
from pathlib import Path

import pytest

HERE = Path(__file__).resolve().parent
PREFIX = os.environ.get("HFIM_SIM_RTL")
if not PREFIX:
    pytest.skip("set HFIM_SIM_RTL to a built prefix", allow_module_level=True)
PICO = [str(Path(PREFIX) / "bin" / "hfim-rtl-picorv32"), "--program", str(HERE / "sum.hex"),
        "--max-cycles", "7410"]
C906 = [str(Path(PREFIX) / "bin" / "hfim-rtl-c906"), "--program", str(HERE / "sum_riscv64.elf"),
        "--max-cycles", "17020", "--init-addr", "0x80000070", "--observe", "0x80000250:4"]
GPR = "x_cpu_top.x_aq_top_0.x_aq_core.x_aq_idu_top.x_aq_idu_id_gpr.x_aq_idu_id_gpr_gated_reg_{}.reg_dout"


def run(cmd, *args, stdin=None):
    p = subprocess.run(cmd + list(args), input=stdin, capture_output=True, text=True, check=True)
    return p.stdout.strip().splitlines()[-1], p.stderr


def rec(cmd, *args):
    return json.loads(run(cmd, *args)[0])


def golden_end(cmd):
    """What a fault run reports of its end, the golden's."""
    r = rec(cmd)
    return {k: v for k, v in r.items() if k != "fault"}


def same_end(r, g):
    return {k: v for k, v in r.items() if k not in ("fault", "max_cycles", "checkpoint")} == \
        {k: v for k, v in g.items() if k != "max_cycles"}


# -- state_equal_at_end ------------------------------------------------------

@pytest.mark.parametrize("cmd", [PICO, C906], ids=["picorv32", "c906"])
def test_a_golden_has_no_state_equal_at_end(cmd):
    assert rec(cmd)["fault"] is None


def test_state_equal_at_end_picorv32():
    # a0 flipped: an SDC; s11 (never read, never written): masked, its flop
    # differs to the end; a fault after the end: never applied, the golden.
    sdc = rec(PICO, "--fault", "cpuregs[10]:4:300:bitflip")
    assert (sdc["mmio_result"], sdc["fault"]["state_equal_at_end"]) == ("0x8b", False)
    latent = rec(PICO, "--fault", "cpuregs[27]:4:300:bitflip")
    assert (latent["mmio_result"], latent["fault"]["state_equal_at_end"]) == ("0x9b", False)
    late = rec(PICO, "--fault", "cpuregs[27]:4:5000:bitflip")
    assert (late["fault"]["applied"], late["fault"]["state_equal_at_end"]) == (False, True)


def test_state_equal_at_end_is_the_same_in_every_mode(tmp_path):
    """Batch and one-fault, from reset and from checkpoints, with and without
    early stop: the same record, the checkpoint field apart."""
    ck = tmp_path / "ck"
    run(PICO, "--checkpoints-out", str(ck))
    faults = ["cpuregs[10]:4:300:bitflip", "cpuregs[27]:4:300:bitflip", "decoded_imm:7:300:bitflip",
              "reg_next_pc:31:300:bitflip", "count_cycle:3:200:stuck1", "cpuregs[27]:4:5000:bitflip",
              "mem_wordsize:0:400:bitflip", "cpu_state:2:350:bitflip"]
    alone = [run(PICO, "--fault", f)[0] for f in faults]
    p = subprocess.run(PICO + ["--batch"], input="\n".join(faults) + "\n", capture_output=True,
                       text=True, check=True)
    assert p.stdout.splitlines() == alone
    for extra in ([], ["--early-stop", "16"]):
        p = subprocess.run(PICO + ["--batch", "--checkpoints", str(ck)] + extra,
                           input="\n".join(faults) + "\n", capture_output=True, text=True, check=True)
        got = [re.sub(r', "checkpoint": \{[^}]*\}', "", line) for line in p.stdout.splitlines()]
        assert got == alone
    # decoded_imm is cut at a checkpoint: true by construction.
    cut = rec(PICO, "--fault", "decoded_imm:7:300:bitflip", "--checkpoints", str(ck), "--early-stop", "16")
    assert cut["checkpoint"]["cut"] is not None and cut["fault"]["state_equal_at_end"] is True


def test_an_unread_cut_reports_what_the_run_to_the_end_does(tmp_path):
    """openC906: a register the golden never reads again is set to the
    golden's value at the cut; the run to the end keeps the fault's value
    unless the golden writes it later. x1 is last read at cycle 1146 and
    written again at 1669 (true); x27 is never read nor written (false)."""
    ck = tmp_path / "ck"
    run(C906, "--checkpoints-out", str(ck))
    faults = [f"{GPR.format(r)}:{b}:{c}:bitflip" for r in (1, 8, 13, 14, 20, 27) for b in (0, 40)
              for c in (1150, 1300, 1500)]
    stdin = "\n".join(faults) + "\n"
    full = subprocess.run(C906 + ["--batch", "--checkpoints", str(ck)], input=stdin, capture_output=True,
                          text=True, check=True).stdout.splitlines()
    cut = subprocess.run(C906 + ["--batch", "--checkpoints", str(ck), "--early-stop", "16"], input=stdin,
                         capture_output=True, text=True, check=True).stdout.splitlines()
    strip = lambda s: re.sub(r', "checkpoint": \{[^}]*\}', "", s)  # noqa: E731
    assert [strip(s) for s in cut] == [strip(s) for s in full]
    unread = [json.loads(s) for s in cut if '"unread"' in s]
    assert unread and {r["fault"]["state_equal_at_end"] for r in unread} == {True, False}


# -- the openC906 read trace -------------------------------------------------

def test_c906_read_trace_names_the_register_files():
    trace = rec(C906, "--read-trace")["read_trace"]
    assert len(trace["elements"]) == 63 and set(trace["never_read"]) < set(trace["elements"])
    assert GPR.format(13) not in trace["never_read"] and GPR.format(27) in trace["never_read"]


def test_a_fault_on_a_register_the_golden_never_reads_changes_no_output():
    g = golden_end(C906)
    never = rec(C906, "--read-trace")["read_trace"]["never_read"]
    for i, name in enumerate(never):
        for model, cycle in (("bitflip", 1142 + 23 * i), ("stuck1", 1142), ("stuck0", 1300)):
            r = rec(C906, "--fault", f"{name}:{(7 * i) % 64}:{cycle}:{model}")
            assert r["fault"]["applied"] and same_end(r, g), (name, model)


# -- fault.instret -----------------------------------------------------------

def test_c906_fault_instret_counts_the_instruction_retired_on_its_edge():
    """The fault is written right after the rising edge of its cycle: the
    instructions retired at edges up to and including that one precede it
    (--trace-retire prints `retire <cycle> <instret> <pc>`)."""
    _, err = run(C906, "--trace-retire")
    retired = [int(l.split()[1]) for l in err.splitlines() if l.startswith("retire ")]
    on_edge = 0
    for cycle in range(1150, 1261):
        r = rec(C906, "--fault", f"{GPR.format(20)}:3:{cycle}:bitflip")
        assert r["fault"]["instret"] == sum(1 for c in retired if c <= cycle), cycle
        on_edge += cycle in retired
    assert on_edge  # some instruction retires on a fault's edge


# -- a written flop is what the next cycle reads -----------------------------

@pytest.mark.parametrize("bit", [0, 1, 2])
def test_picorv32_a_forced_counter_counts_from_the_forced_value(bit):
    """count_cycle <= count_cycle + 1 at every edge. Stuck at 1 from cycle
    300, bit `bit` falls again every 2**bit edges only if each edge's adder
    reads the value written after the edge before: 440 >> bit of the 441
    edges to the end (cycle 741) need it forced again. From the golden's
    value, bit 0 would need it every other edge."""
    r = rec(PICO, "--fault", f"count_cycle:{bit}:300:stuck1")
    assert (r["cycles"], r["fault"]["reapplied"]) == (741, 440 >> bit)


def test_c906_a_flipped_register_is_what_the_next_cycle_reads():
    """x13 (the accumulator) is written at the edges of cycles 1174 and 1191,
    and its index is on a read port from 1179 to 1188 (--trace-retire). A
    flip at 1187 reaches the result only through the read at 1188, the next
    cycle; a flip at 1188 is read by nothing and overwritten at 1191; one at
    1173 is overwritten at 1174."""
    out = {c: rec(C906, "--fault", f"{GPR.format(13)}:4:{c}:bitflip") for c in (1173, 1174, 1187, 1188, 1190)}
    res = {c: (r["observed"]["0x80000250"], r["fault"]["state_equal_at_end"]) for c, r in out.items()}
    assert res == {1173: ("9b000000", True), 1174: ("ab000000", False), 1187: ("ab000000", False),
                   1188: ("9b000000", True), 1190: ("9b000000", True)}


# -- memory faults (0.6.0) ---------------------------------------------------
# HFIM's sum, built for each design: PicoRV32 (sum_riscv32.elf: data[] at
# 0x264, `result` at 0x2e4, written once at the end; fim_init 0x30) and
# openC906 (sum_riscv64.elf: data[] at 0x800001d0, `result` at 0x80000250).

PICO_SUM = [str(Path(PREFIX) / "bin" / "hfim-rtl-picorv32"), "--program", str(HERE / "sum_riscv32.elf"),
            "--max-cycles", "8510", "--init-addr", "0x30", "--observe", "0x2e4:4"]
SUM = {"picorv32": (PICO_SUM, 0x264, 0x2e4, "0x2e4"), "c906": (C906, 0x800001d0, 0x80000250, "0x80000250")}


def batch(cmd, lines, *args):
    p = subprocess.run(cmd + ["--batch"] + list(args), input="\n".join(lines) + "\n", capture_output=True,
                       text=True, check=True)
    return p.stdout.splitlines()


@pytest.mark.parametrize("design", ["picorv32", "c906"])
def test_a_flip_in_a_data_word_before_its_load_is_an_sdc(design):
    """data[0] (3) with bit 4 flipped after fim_init and before the loop
    loads it: the sum is 0x9b + 0x10. The same flip after its last load is
    masked, but the RAM keeps it (state_equal_at_end false)."""
    cmd, data, result, key = SUM[design]
    g = rec(cmd, "--ram-trace")
    first, last = next((f, l) for a, f, l in g["ram_trace"]["reads"] if a <= data < a + g["ram_trace"]["word"])
    early = rec(cmd, "--fault", f"memory:{hex(data)}:4:4:{g['fim_init_cycle']}:bitflip")
    late = rec(cmd, "--fault", f"memory:{hex(data)}:4:4:{last}:bitflip")
    assert g["fim_init_cycle"] < first
    assert {k: early["fault"][k] for k in ("target", "address", "size", "bits", "width", "applied", "before",
                                           "after", "reapplied")} == \
        {"target": "memory", "address": hex(data), "size": 4, "bits": [4], "width": 32, "applied": True,
         "before": "0x3", "after": "0x13", "reapplied": 0}
    assert early["observed"][key] == "ab000000" and early["fault"]["state_equal_at_end"] is False
    assert late["observed"][key] == "9b000000" and late["fault"]["state_equal_at_end"] is False


@pytest.mark.parametrize("design", ["picorv32", "c906"])
def test_a_stuck_at_holds_over_the_programs_later_write(design):
    """`result` is written once, at the end. Stuck at 1 from just after
    fim_init (openC906's write buffer puts the startup's zeroing of .bss on
    the bus at fim_init's cycle: one write more), bit 2 (0 in 0x9b) is forced again after that write: 0x9f, one reapply. In
    an 8-byte access whose other half the store does not touch, a stuck bit
    there needs none, and the stored half still gets its bit forced. A bit
    flip there is overwritten: masked with the golden's state. (The other
    half: PicoRV32 data[31] = 5, bit 0 already 1; openC906 the zero padding
    after `result`, bit 1.)"""
    cmd, data, result, key = SUM[design]
    init = rec(cmd)["fim_init_cycle"] + 20
    one = rec(cmd, "--fault", f"memory:{hex(result)}:4:2:{init}:stuck1")
    assert (one["observed"][key], one["fault"]["reapplied"]) == ("9f000000", 1)
    zero = rec(cmd, "--fault", f"memory:{hex(result)}:4:0:{init}:stuck0")
    assert (zero["observed"][key], zero["fault"]["reapplied"]) == ("9a000000", 1)
    base = result & ~7
    off = 8 * (result - base)          # result's bit 0 in the 8-byte access
    other = 0 if off else 33           # a bit of the other, unstored half
    half = rec(cmd, "--fault", f"memory:{hex(base)}:8:{other}:{init}:stuck1")
    assert (half["observed"][key], half["fault"]["reapplied"]) == ("9b000000", 0)
    both = rec(cmd, "--fault", f"memory:{hex(base)}:8:{other},{off + 2}:{init}:stuck1")
    assert (both["observed"][key], both["fault"]["reapplied"]) == ("9f000000", 1)
    flip = rec(cmd, "--fault", f"memory:{hex(result)}:4:2:{init}:bitflip")
    assert (flip["observed"][key], flip["fault"]["state_equal_at_end"]) == ("9b000000", True)


@pytest.mark.parametrize("design", ["picorv32", "c906"])
def test_a_bad_memory_fault_is_an_error_line_and_the_batch_goes_on(design):
    cmd, data, result, key = SUM[design]
    top = 0x20000 if design == "picorv32" else 0x84000000
    bad = {f"memory:{hex(data + 2)}:4:1:10:bitflip": "not aligned",
           f"memory:{hex(top)}:4:1:10:bitflip": "outside the RAM",
           f"memory:{hex(top - 4)}:8:1:10:bitflip": "not aligned",
           f"memory:{hex(data)}:3:1:10:bitflip": "size must be",
           f"memory:{hex(data)}:4:32:10:bitflip": "outside the access",
           f"memory:{hex(data)}:4:3,3:10:bitflip": "named twice",
           f"memory:{hex(data)}:4::10:bitflip": "must be a list",
           f"memory:{hex(data)}:4:3": "memory:ADDR:SIZE:BITS:CYCLE:MODEL",
           "nope:1:2": "TARGET:BIT:CYCLE:MODEL or memory:"}
    good = f"memory:{hex(data)}:4:4:10:bitflip"
    out = [json.loads(l) for l in batch(cmd, list(bad) + [good])]
    for (line, why), r in zip(bad.items(), out):
        assert r["line"] == line and why in r["error"] and "status" not in r, r
    assert out[-1]["status"] == "completed" and out[-1]["fault"]["applied"]
    p = subprocess.run(cmd + ["--fault", f"memory:{hex(top)}:4:1:10:bitflip"], capture_output=True, text=True)
    assert p.returncode == 2 and "outside the RAM" in p.stderr


@pytest.mark.parametrize("design", ["picorv32", "c906"])
def test_memory_faults_are_the_same_in_every_mode(design, tmp_path):
    """Batch and one-fault, from reset and from checkpoints, with and without
    early stop. A flip the program overwrites (the word fim_init stores at
    12(sp)) is cut; one in a word nobody
    reads or writes (on openC906 a page the program never writes) never
    is, and its state at the end differs from the golden's."""
    cmd, data, result, key = SUM[design]
    ck = tmp_path / "ck"
    run(cmd, "--checkpoints-out", str(ck))
    g = rec(cmd, "--sp-min")
    init, sp = g["fim_init_cycle"], int(g["sp_min"], 16)
    unused = 0x10000 if design == "picorv32" else 0x80100000
    faults = [f"memory:{hex(data)}:4:4:{init}:bitflip", f"memory:{hex(result)}:4:2:{init + 5}:stuck1",
              f"memory:{hex(unused)}:8:5,60:{init}:bitflip", f"memory:{hex(sp + 12)}:4:3:{init - 5}:bitflip",
              f"memory:{hex(result)}:4:7:{g['cycles'] - 60}:bitflip", f"memory:{hex(data)}:1:0:5:stuck0"]
    alone = [run(cmd, "--fault", f)[0] for f in faults]
    assert batch(cmd, faults) == alone
    strip = lambda s: re.sub(r', "checkpoint": \{[^}]*\}', "", s)  # noqa: E731
    for extra in ([], ["--early-stop", "16"]):
        assert [strip(s) for s in batch(cmd, faults, "--checkpoints", str(ck), *extra)] == alone
    cut = [json.loads(s) for s in batch(cmd, faults, "--checkpoints", str(ck), "--early-stop", "64")]
    assert cut[3]["checkpoint"]["cut"] is not None and cut[3]["fault"]["state_equal_at_end"] is True
    assert cut[2]["checkpoint"]["cut"] is None and cut[2]["fault"]["state_equal_at_end"] is False


@pytest.mark.parametrize("design", ["picorv32", "c906"])
def test_sp_min_and_ram_trace(design):
    """sp_min is the lowest sp from fim_init on (fim_init's frame, 16 bytes
    below main's); the RAM trace lists the words read, the result word at
    the end (--observe), and a fault in any word at or after its last read,
    or in a word not listed, changes no output."""
    cmd, data, result, key = SUM[design]
    g = rec(cmd, "--sp-min", "--ram-trace")
    top = 0x20000 if design == "picorv32" else 0x80004260
    assert int(g["sp_min"], 16) == top - 32
    plain = rec(cmd)
    assert {k: v for k, v in g.items() if k not in ("sp_min", "ram_trace")} == plain
    tr = g["ram_trace"]
    reads = {a: (f, l) for a, f, l in tr["reads"]}
    assert reads[result & ~(tr["word"] - 1)] == (g["cycles"], g["cycles"])
    assert sorted(reads) == [a for a, f, l in tr["reads"]] and all(f <= l for f, l in reads.values())
    faults = [f"memory:{hex(a)}:1:{(a // 4) % 8}:{l}:bitflip" for a, (f, l) in reads.items() if l < g["cycles"]]
    faults += [f"memory:{hex(a + tr['word'])}:1:0:{g['fim_init_cycle']}:bitflip" for a in reads
               if a + tr["word"] not in reads][:20]
    end = {k: v for k, v in plain.items() if k != "fault"}
    for r in map(json.loads, batch(cmd, faults)):
        assert r["fault"]["applied"] and same_end(r, end), r["fault"]
    for opt in (["--sp-min"], ["--ram-trace"]):
        p = subprocess.run(cmd + opt + ["--fault", f"memory:{hex(data)}:4:4:10:bitflip"], capture_output=True)
        assert p.returncode == 2


def test_every_target_is_a_flop_or_a_memory_and_picorv32_names_its_registers():
    for design in ("picorv32", "c906"):
        targets = json.load(open(Path(PREFIX) / "share" / design / "targets.json"))
        # 0.7.0: openC906's memories, one target each; PicoRV32 has none.
        assert {t["kind"] for t in targets} == ({"flop", "memory"} if design == "c906" else {"flop"})
        assert {k for t in targets for k in t} <= {"name", "width", "kind", "arch_reg", "dead", "dead_bits",
                                                   "depth", "family"}
        assert all(("depth" in t and "family" in t) == (t["kind"] == "memory") for t in targets)
        regs = {t["arch_reg"]: t["name"] for t in targets if "arch_reg" in t}
        assert sorted(regs) == sorted(f"x{n}" for n in range(1, 32))
        if design == "picorv32":
            assert regs == {f"x{n}": f"cpuregs[{n}]" for n in range(1, 32)}


def test_c906_a_fault_in_code_the_icache_holds_does_not_act_a_data_fault_does():
    """The template's caches: I-cache on, D-cache off. The loop's line
    (0x80000050) is filled once, at cycle 1132: a flip of its c.addw
    (a3 -> a2) before the fill is an sdc, after it masked. data[22]'s line
    is read from the RAM at every load (1499 to 1541): a flip after the
    line's first read still reaches the sum."""
    g = rec(C906, "--ram-trace")
    reads = {a: (f, l) for a, f, l in g["ram_trace"]["reads"]}
    assert reads[0x80000050] == (1132, 1132) and reads[0x80000220] == (1499, 1541)
    obs = {c: rec(C906, "--fault", f"memory:0x80000058:2:2:{c}:bitflip")["observed"]["0x80000250"]
           for c in (1100, 1300, 1600)}
    assert obs == {1100: "55020080", 1300: "9b000000", 1600: "9b000000"}
    assert rec(C906, "--fault", "memory:0x80000228:4:4:1505:bitflip")["observed"]["0x80000250"] == "ab000000"


# -- 0.7.0: the memories and the caches ----------------------------------------

ICACHE = "x_cpu_top.x_aq_top_0.x_aq_core.x_aq_ifu_top.x_aq_ifu_icache."
IDATA = ICACHE + "x_aq_ifu_icache_data_array.x_aq_spsram_2048x32_{}.x_aq_f_spsram_2048x32.ram{}.mem"


def test_c906_memories_are_one_target_each_with_their_family():
    """Every memory of the design is one target with its width, depth and
    family (designs/c906/memories.txt); the flip-flops are those of 0.6.0."""
    targets = json.load(open(Path(PREFIX) / "share" / "c906" / "targets.json"))
    mems = [t for t in targets if t["kind"] == "memory"]
    fams = {}
    for t in mems:
        fams.setdefault(t["family"], []).append(t)
    assert {f: len(v) for f, v in fams.items()} == {"cache_l1i": 16, "cache_l1d": 256, "cache_tag": 243,
                                                    "branch_pred": 16, "tlb": 5, "array": 8}
    assert {(t["width"], t["depth"]) for t in fams["cache_l1i"]} == {(8, 2048)}
    assert {(t["width"], t["depth"]) for t in fams["cache_l1d"]} == {(1, 1024)}
    assert sum(t["width"] * t["depth"] for t in mems) == 585566
    flops = [t for t in targets if t["kind"] == "flop"]
    assert (len(flops), sum(t["width"] for t in flops)) == (4317, 30128)


def test_c906_a_word_of_a_memory_is_a_fault_target():
    """mem[INDEX]:BIT:CYCLE:MODEL writes one bit of a word: before and after,
    as a flip-flop's; an index past the memory is no target."""
    word = IDATA.format(1, 2) + "[2047]"
    r = rec(C906, "--fault", f"{word}:7:1300:bitflip")
    assert {k: r["fault"][k] for k in ("target", "bit", "width", "applied", "before", "after")} == \
        {"target": word, "bit": 7, "width": 8, "applied": True, "before": "0x0", "after": "0x80"}
    p = subprocess.run(C906 + ["--fault", IDATA.format(1, 2) + "[2048]:0:10:bitflip"], capture_output=True,
                       text=True)
    assert p.returncode == 2 and "no state element" in p.stderr
    p = subprocess.run(C906 + ["--fault", IDATA.format(1, 2) + ":0:10:bitflip"], capture_output=True, text=True)
    assert p.returncode == 2 and "no state element" in p.stderr


def test_c906_cache_trace_follows_every_line_and_checks_the_layout():
    """--cache-trace: the three I-cache lines sum fills (the loop's line at
    0x80000040 valid from 1135, after its refill read at 1132), each equal
    to the bytes its fill read; the D-cache (off) fills none (0.8.0: its
    layout and dirty bits are given all the same). The rest of the record is
    the plain golden's."""
    g = rec(C906, "--cache-trace")
    ic, dc = g["cache_trace"]["l1i"], g["cache_trace"]["l1d"]
    assert (ic["sets"], ic["ways"], ic["line_bytes"], ic["tag_low_bit"]) == (256, 2, 64, 12)
    assert ic["initial"] == [] and ic["events"] == [[1097, 0, 1, "0x80000"], [1135, 2, 1, "0x80000"],
                                                    [1675, 4, 1, "0x80000"]]
    assert ic["check"] == {"valid": 3, "equal": 3}
    assert len(ic["layout"]["memories"]) == 16 and [len(w) for w in ic["layout"]["ways"]] == [64, 64]
    assert (ic["layout"]["word_bits"], ic["dirty"], ic["dirty_events"]) == (8, None, [])
    assert (dc["sets"], dc["ways"], dc["events"], dc["dirty_events"]) == (64, 8, [], [])
    assert dc["check"] == {"valid": 0, "clean": 0, "dirty": 0, "equal": 0, "stored": dc["check"]["stored"]}
    assert dc["check"]["stored"]["bytes"] == dc["check"]["stored"]["equal"] > 0
    assert {k: v for k, v in g.items() if k != "cache_trace"} == rec(C906)
    for opt in (["--fault", IDATA.format(0, 0) + "[11]:2:1300:bitflip"], ["--batch"]):
        p = subprocess.run(C906 + ["--cache-trace"] + opt, input="", capture_output=True, text=True)
        assert p.returncode == 2 and "--cache-trace" in p.stderr


def test_c906_a_flip_in_a_cached_instruction_acts_until_the_line_is_refilled():
    """Byte 24 of the loop's line (set 1, way 0) is data 0, ram0, word 11:
    the low byte of c.addw a5,a5,a3 (0xb5). Bit 2 flipped there at 1300
    (the line valid) is an sdc, where the same flip in the RAM is masked
    (test above); at 1100, before the fill, the refill overwrites it. The
    record names the line and its state."""
    word = IDATA.format(0, 0) + "[11]"
    hit = rec(C906, "--fault", f"{word}:2:1300:bitflip")
    assert hit["observed"]["0x80000250"] == "55020080"
    assert (hit["fault"]["before"], hit["fault"]["after"]) == ("0xb5", "0xb1")
    assert hit["fault"]["cache_line"] == {"cache": "l1i", "set": 1, "way": 0, "line": 2, "byte": 24,
                                          "valid": True, "tag": "0x80000"}
    early = rec(C906, "--fault", f"{word}:2:1100:bitflip")
    assert early["observed"]["0x80000250"] == "9b000000" and early["fault"]["state_equal_at_end"] is True
    assert early["fault"]["cache_line"]["valid"] is False


def test_c906_cache_faults_are_the_same_in_every_mode(tmp_path):
    """Batch and one-fault, from reset and from checkpoints, with and without
    early stop: the same record but the checkpoint field."""
    ck = tmp_path / "ck"
    run(C906, "--checkpoints-out", str(ck))
    faults = [IDATA.format(0, 0) + "[11]:2:1300:bitflip", IDATA.format(0, 0) + "[11]:2:1100:bitflip",
              IDATA.format(3, 1) + "[9]:5:1400:bitflip", IDATA.format(2, 0) + "[8]:0:1200:stuck1",
              ICACHE + "x_aq_ifu_icache_tag_array.x_aq_spsram_256x59.x_aq_f_spsram_256x59.ram2.mem[1]:28:1300:bitflip"]
    alone = [run(C906, "--fault", f)[0] for f in faults]
    assert batch(C906, faults) == alone
    strip = lambda s: re.sub(r', "checkpoint": \{[^}]*\}', "", s)  # noqa: E731
    for extra in ([], ["--early-stop", "16"]):
        assert [strip(s) for s in batch(C906, faults, "--checkpoints", str(ck), *extra)] == alone


# -- 0.8.0: the D-cache on, the MHCR trace -------------------------------------
# tests/c906: <program>_mhcr<71|7f>.elf (tests/c906/build.sh), fim_init at
# 0x8000003c in all of them.

PROGS = HERE / "c906"
N = 16
_A = [i + j + 1 for i in range(N) for j in range(N)]
_B = [2 if i == j else (i * 3 + j) % 7 for i in range(N) for j in range(N)]
MMULT = b"".join(sum(_A[i * N + k] * _B[k * N + j] for k in range(N)).to_bytes(4, "little")
                 for i in range(N) for j in range(N)).hex()


def ways_line(k):
    """Line k of ways.c's buf, as the program writes it."""
    b = bytearray(64)
    b[0:8] = ((0x0807060504030201 * (k + 1)) % 2 ** 64).to_bytes(8, "little")
    b[8:16] = (0x1110f0e0d0c0b0a0 + k).to_bytes(8, "little")
    for i in range(16, 32, 4):
        b[i:i + 4] = (0xa0b0c0d0 + 16 * k + i).to_bytes(4, "little")
    for i in range(32, 48, 2):
        b[i:i + 2] = ((0x5a00 + 8 * k + i) & 0xffff).to_bytes(2, "little")
    for i in range(48, 64):
        b[i] = (k * 64 + i) & 0xff
    return bytes(b)


WAYS_SUM = sum(sum(ways_line(k)) for k in range(10))
# program: (result address, bytes, expected, extra 64-byte --observe, UART)
EXPECT = {"sum": ("0x80000250", 4, (155).to_bytes(4, "little").hex(), {}, ""),
          "uart": ("0x80000218", 4, (55).to_bytes(4, "little").hex(), {},
                   "G0 uart line 0123456789 abcdefghijklmnopqrstuvwxyz END\n"),
          "mmult": ("0x80000a80", 1024, MMULT, {}, ""),
          "ways": ("0x8000b000", 4, WAYS_SUM.to_bytes(4, "little").hex(),
                   {hex(0x80001000 + 4096 * k): ways_line(k).hex() for k in range(10)}, "")}


def prog(name, mhcr):
    addr, size, _, extra, _ = EXPECT[name]
    cmd = [str(Path(PREFIX) / "bin" / "hfim-rtl-c906"), "--program", str(PROGS / f"{name}_mhcr{mhcr}.elf"),
           "--max-cycles", "3000000", "--init-addr", "0x8000003c", "--observe", f"{addr}:{size}"]
    for a in extra:
        cmd += ["--observe", f"{a}:64"]
    return cmd


@pytest.mark.parametrize("mhcr", ["71", "7f"])
@pytest.mark.parametrize("name", ["sum", "uart", "mmult", "ways"])
def test_c906_the_result_is_read_through_the_dcache_and_every_line_checks(name, mhcr):
    """With the D-cache off or on (write-back, write-allocate) the program's
    result is the one it computed, read as a load reads it (the dirty lines
    never reach the RAM before the exit); the UART gets every byte (the
    devices are strong order, not cacheable); every valid line of both
    caches holds what it should (l1i: its fill; l1d: clean the RAM, dirty
    the core's stores), and every stored byte reads back as stored. MHCR is
    0x179 or 0x17f (WB and WBR the constant 1) from the startup's write on,
    over the whole window."""
    addr, size, want, extra, uart = EXPECT[name]
    g = rec(prog(name, mhcr), "--cache-trace", "--mhcr-trace")
    assert (g["status"], g["exit_code"], g["uart"], g["bus_errors"]) == ("completed", 0, uart, 0)
    assert g["observed"] == {addr: want, **extra}
    ic, dc = g["cache_trace"]["l1i"], g["cache_trace"]["l1d"]
    assert ic["check"]["valid"] == ic["check"]["equal"] > 0
    chk = dc["check"]
    assert chk["valid"] == chk["equal"] == chk["clean"] + chk["dirty"]
    assert chk["stored"]["bytes"] == chk["stored"]["equal"] > 0
    m = g["mhcr"]
    value = "0x17f" if mhcr == "7f" else "0x179"
    assert (m["reset"], [v for c, v in m["changes"]], m["fim_init"], m["end"]) == ("0x108", [value], value, value)
    assert m["changes"][0][0] < g["fim_init_cycle"]
    assert m["de_window"] == ("on" if mhcr == "7f" else "off")
    if mhcr == "71":
        assert chk["valid"] == 0 and dc["events"] == []
    else:
        assert chk["valid"] > 0 and chk["dirty"] > 0
    # The traces add fields only.
    plain = rec(prog(name, mhcr))
    assert {k: v for k, v in g.items() if k not in ("cache_trace", "mhcr")} == plain


def test_c906_the_dcache_layout_holds_in_all_eight_ways():
    """ways.c: ten lines of one set 4 KiB apart, written with 8-, 4-, 2- and
    1-byte stores. Address bit 12 picks the 4-way group, so five lines go to
    each group: every way fills, one line a group is evicted (written back),
    and each line reads back as written (test above). The layout: 512
    one-bit words a line, each word of the 256 RAMs in exactly one (line,
    bit); the dirty bit of way w is bit w % 4 of word (w / 4) << 6 | set."""
    g = rec(prog("ways", "7f"), "--cache-trace")
    dc = g["cache_trace"]["l1d"]
    lay = dc["layout"]
    assert (lay["set_shift"], lay["word_bits"], len(lay["memories"])) == (3, 1, 256)
    assert [len(w) for w in lay["ways"]] == [512] * 8
    words = {(m, (s << lay["set_shift"]) | low) for s in range(64) for w in lay["ways"] for m, low in w}
    assert len(words) == 256 * 1024
    assert dc["dirty"]["ways"] == [[w % 4, (w // 4) << 6] for w in range(8)]
    assert len(dc["dirty"]["memories"]) == 4
    assert {line % 8 for c, line, v, t in dc["events"] if v} == set(range(8))
    # Each way's lines have address bit 12 = way / 4 (the group).
    assert all((int(t, 16) & 1) == (line % 8) // 4 for c, line, v, t in dc["events"] if v)
    assert g["axi_beats"]["w"] > 0  # the write-backs of the evicted lines
    chk = dc["check"]
    assert chk["valid"] == chk["equal"] and chk["dirty"] > 0 and chk["clean"] > 0


DCACHE = "x_cpu_top.x_aq_top_0.x_aq_core.x_aq_lsu_top.x_aq_dcache_top."
DWORD = DCACHE + "x_aq_dcache_data_array_bank{}.x_aq_spsram_1024x64.x_aq_f_spsram_1024x64.RAM_DIN_VEC[{}]" \
    ".ram_instance.mem[{}]"


def test_c906_a_flip_in_a_dirty_dcache_line_reaches_the_result():
    """sum with the D-cache on: `result` (0x80000250) is byte 16 of line 72
    (set 9, way 0, tag 0x80000), so bit 4 of its low byte is bank 0, bit 4,
    word 9 << 3 | 1 << 1 = 74. The line is filled and dirtied by the
    startup's zeroing of .bss (cycle 1129); `result` is stored near the end.
    Flipped after the store the result is 0x8b (sdc) although the RAM never
    held it; flipped before, the store overwrites it; before the fill, the
    fill does. The record names the line, the bit and the dirty bit."""
    word = DWORD.format(0, 4, 74)
    out = {c: rec(prog("sum", "7f"), "--fault", f"{word}:0:{c}:bitflip") for c in (1100, 1300, 1485)}
    assert {c: (r["observed"]["0x80000250"], r["fault"]["state_equal_at_end"]) for c, r in out.items()} == \
        {1100: ("9b000000", True), 1300: ("9b000000", True), 1485: ("8b000000", False)}
    line = {"cache": "l1d", "set": 9, "way": 0, "line": 72, "byte": 16, "bit": 4, "valid": True,
            "tag": "0x80000", "dirty": True}
    assert out[1485]["fault"]["cache_line"] == line == out[1300]["fault"]["cache_line"]
    assert out[1100]["fault"]["cache_line"]["valid"] is False
    # The same flip in the RAM word under the dirty line is never read.
    ram = rec(prog("sum", "7f"), "--fault", "memory:0x80000250:4:4:1485:bitflip")
    assert ram["observed"]["0x80000250"] == "9b000000"


@pytest.mark.parametrize("name", ["sum", "ways"])
def test_c906_early_stop_is_the_run_to_the_end_with_the_dcache_on(name, tmp_path):
    """Batch and one-fault, from reset and from checkpoints, with and without
    early stop: the same record but the checkpoint field, with the D-cache
    on (registers, D-cache data words, a dirty bit, RAM words); some are cut
    and report the golden's result, read through the golden's cache."""
    cmd = prog(name, "7f")
    ck = tmp_path / "ck"
    run(cmd, "--checkpoints-out", str(ck))
    g = rec(cmd)
    end = g["cycles"]
    dirty = DCACHE + "x_aq_dcache_dirty_array.x_aq_spsram_128x8.x_aq_f_spsram_128x8.RAM_DIN_VEC[0]" \
        ".ram_instance.mem[9]"
    faults = [f"{GPR.format(r)}:{b}:{c}:bitflip" for r in (8, 13, 15) for b in (0, 3)
              for c in (end // 2, end - 200)]
    faults += [DWORD.format(0, 4, 74) + f":0:{c}:bitflip" for c in (end // 2, end - 5)]
    faults += [DWORD.format(k, n, w) + f":0:{end - 100}:bitflip" for k, n, w in ((1, 9, 75), (2, 0, 74), (3, 63, 600))]
    faults += [f"{dirty}:0:{end - 50}:bitflip", f"memory:0x80000250:4:4:{end // 2}:bitflip",
               f"{DWORD.format(0, 4, 74)}:0:{end - 300}:stuck1"]
    alone = [run(cmd, "--fault", f)[0] for f in faults]
    assert batch(cmd, faults) == alone
    strip = lambda s: re.sub(r', "checkpoint": \{[^}]*\}', "", s)  # noqa: E731
    for extra in ([], ["--early-stop", "16"]):
        assert [strip(s) for s in batch(cmd, faults, "--checkpoints", str(ck), *extra)] == alone
    cut = [json.loads(s) for s in batch(cmd, faults, "--checkpoints", str(ck), "--early-stop", "16")]
    cuts = [r for r in cut if r["checkpoint"]["cut"] is not None]
    assert cuts and all(r["observed"] == g["observed"] for r in cuts)


def test_c906_mhcr_trace_is_for_the_golden():
    for opt in (["--fault", f"{GPR.format(13)}:4:1300:bitflip"], ["--batch"]):
        p = subprocess.run(prog("sum", "7f") + ["--mhcr-trace"] + opt, input="", capture_output=True, text=True)
        assert p.returncode == 2 and "--mhcr-trace" in p.stderr


def test_c906_the_sysmap_patch_moves_only_the_device_access():
    """The devices are strong order and not cacheable (designs/c906/patches/0002):
    sum_riscv64.elf, D-cache off, ends at 1699 (1702 with upstream's map),
    with the same result."""
    g = rec(C906)
    assert (g["cycles"], g["observed"]) == (1699, {"0x80000250": "9b000000"})



def test_c906_a_store_still_in_the_store_buffer_at_the_end_is_observed(tmp_path):
    """evict.c: the last of eight stores misses in a D-cache full of dirty
    lines and waits for a victim's write-back and its fill; the strongly
    ordered exit store reaches the bus first and ends the run. `observed`
    lays the writes pending at the end (that store, older than the exit
    store) over the end's caches and RAM: every store is there, the record
    says so (`observed_pending`) and the stored check counts it. With the
    D-cache off nothing is applied. A fault run is judged the same way, and
    a cut one reports the golden's."""
    obs = [(0x80001000 + 4096 * k, 8) for k in range(8)]
    want = {hex(a): (0x1111111111111111 * (k + 1)).to_bytes(8, "little").hex() for k, (a, n) in enumerate(obs)}
    for mhcr in ("7f", "71"):
        cmd = [str(Path(PREFIX) / "bin" / "hfim-rtl-c906"), "--program", str(PROGS / f"evict_mhcr{mhcr}.elf"),
               "--max-cycles", "300000", "--init-addr", "0x8000003c"]
        for a, n in obs:
            cmd += ["--observe", f"{hex(a)}:{n}"]
        g = rec(cmd, "--cache-trace")
        assert (g["status"], g["exit_code"], g["observed"]) == ("completed", 0, want)
        chk = g["cache_trace"]["l1d"]["check"]
        assert chk["stored"]["bytes"] == chk["stored"]["equal"] and chk["valid"] == chk["equal"]
        pend = g.get("observed_pending")
        assert pend == ({"stores": 1, "victim": False, "unready": 0, "unordered": 0} if mhcr == "7f" else None)
        assert {k: v for k, v in g.items() if k != "cache_trace"} == rec(cmd)
    cmd7 = cmd[:2] + [str(PROGS / "evict_mhcr7f.elf")] + cmd[3:]
    g = rec(cmd7)
    end = g["cycles"]
    ck = tmp_path / "ck"
    run(cmd7, "--checkpoints-out", str(ck))
    faults = [f"{GPR.format(r)}:{b}:{c}:bitflip" for r in (8, 14, 15) for b in (0, 60) for c in (end - 400, end - 30)]
    faults += [f"{GPR.format(r)}:3:{end - 2000}:bitflip" for r in (20, 27)]  # cut (x20, x27 unread)
    faults += [f"memory:0x80008000:8:3:{end - 10}:bitflip", f"memory:0x80001000:8:1:{end - 200}:bitflip",
               DWORD.format(0, 0, 512) + f":0:{end - 50}:bitflip", f"{GPR.format(15)}:2:{end - 300}:stuck1"]
    alone = [run(cmd7, "--fault", f)[0] for f in faults]
    assert batch(cmd7, faults) == alone
    strip = lambda s: re.sub(r', "checkpoint": \{[^}]*\}', "", s)  # noqa: E731
    for extra in ([], ["--early-stop", "16"]):
        assert [strip(s) for s in batch(cmd7, faults, "--checkpoints", str(ck), *extra)] == alone
    cut = [json.loads(s) for s in batch(cmd7, faults, "--checkpoints", str(ck), "--early-stop", "16")]
    assert any(r["checkpoint"]["cut"] is not None and r["observed"] == want for r in cut)


TAG0 = DCACHE + "x_aq_dcache_tag_array_bank0.x_aq_spsram_64x58_bank0.x_aq_f_spsram_64x58.RAM_DIN_VEC[0]" \
    ".ram_instance.mem[0]"


@pytest.mark.parametrize("name, loads", [("alias", "Z\x00"), ("alias2", "\x00\x00")])
def test_c906_observed_reads_as_the_rtl_loads_after_a_tag_fault(name, loads):
    """alias.c and alias2.c: A = 0x80100010 is line 0 (set 0, way 0, group 0).
    Bit 0 of its tag flipped at 2000 makes the line answer X = A + 0x1000,
    whose group (address bit 12) is the other one. The program then loads X
    and A and writes both to the UART: what the RTL's loads return. alias:
    X has no line of its own, an alias hit, the line moves (X = 0x5a, A =
    0). alias2: X's own line is valid in group 1 (it was loaded), so the
    load takes it (X = 0, not the alias's 0x5a). `observed` at a timeout
    just before the loads predicts both."""
    cmd = [str(Path(PREFIX) / "bin" / "hfim-rtl-c906"), "--program", str(PROGS / f"{name}_mhcr7f.elf"),
           "--init-addr", "0x8000003c", "--observe", "0x80100010:1", "--observe", "0x80101010:1",
           "--fault", f"{TAG0}:0:2000:bitflip"]
    full = rec(cmd, "--max-cycles", "100000")
    before = rec(cmd, "--max-cycles", "2240")
    assert (full["status"], full["uart"], before["status"]) == ("completed", loads, "timeout")
    x, a = (format(ord(c), "02x") for c in loads)
    assert before["observed"] == {"0x80100010": a, "0x80101010": x}



def c906_cmd(name, *observe, cycles=300000):
    cmd = [str(Path(PREFIX) / "bin" / "hfim-rtl-c906"), "--program", str(PROGS / name), "--max-cycles", str(cycles),
           "--init-addr", "0x8000003c"]
    for a, n in observe:
        cmd += ["--observe", f"{hex(a)}:{n}"]
    return cmd


@pytest.mark.parametrize("mhcr", ["71", "7f"])
def test_c906_observed_holds_nothing_stored_after_the_exit(mhcr):
    """postexit.c: result = 0x600d, the exit store, then result = 0xbad and
    16 words of `other`, as a fault that skips fim_exit's loop would run.
    The run ends at the exit store's write beat; the younger stores (0xbad
    is still in the store buffer then) are not applied: `observed` is
    0x600d and `other` untouched, with the D-cache on or off. With it off
    `observed` is the RAM at the end (no pending write is ever applied)."""
    g = rec(c906_cmd(f"postexit_mhcr{mhcr}.elf", (0x80000220, 4), (0x800001e0, 64)), "--cache-trace")
    assert g["status"] == "completed"
    assert g["observed"] == {"0x80000220": (0x600d).to_bytes(4, "little").hex(), "0x800001e0": "00" * 64}
    assert "observed_pending" not in g


def test_c906_a_timeout_reads_observed_at_its_cycle():
    """hang.c counts `result` forever: a run cut by --max-cycles reads it at
    that cycle (nothing clocked past it), and its stored check (the stores
    the core completed, and those pending then) is all equal."""
    for mhcr in ("71", "7f"):
        for n in (3000, 3001, 3002):
            g = rec(c906_cmd(f"hang_mhcr{mhcr}.elf", (0x800001b0, 8), cycles=n), "--cache-trace")
            chk = g["cache_trace"]["l1d"]["check"]
            assert (g["status"], g["cycles"]) == ("timeout", n)
            assert chk["stored"]["bytes"] == chk["stored"]["equal"]


def test_c906_a_pending_victim_is_observed():
    """evict.c stopped by a timeout while a dirty victim waits in the victim
    buffer to be written back (its line already out of the cache): its 64
    bytes are what a load reads; every stored byte reads back as stored."""
    seen = 0
    for n in (24320, 24344, 24380, 24428, 24452):
        g = rec(c906_cmd("evict_mhcr7f.elf", cycles=n), "--cache-trace")
        chk = g["cache_trace"]["l1d"]["check"]
        assert chk["stored"]["bytes"] == chk["stored"]["equal"] and chk["valid"] == chk["equal"]
        seen += g["observed_pending"]["victim"]
    assert seen >= 4


@pytest.mark.parametrize("name, result", [("mmult", 0x80000a88), ("ways", 0x8000b000)])
def test_c906_the_checks_hold_with_the_boot_firmwares_mhint(name, result):
    """MHCR 0x7f with MHINT 0x610c, as Sophgo's FSBL and T-Head's smart_run
    write it: I-cache prefetch (IPLD) on, so the I-cache also fills lines
    with AXI ID 1 (aq_ifu_icache.v:1362); D-cache prefetch (DPLD) and AMR,
    whose fills go through the line fill buffer as any refill. Every I-cache
    line equals its last fill (refill or prefetch), every D-cache line and
    stored byte checks, and the result is the expected one."""
    _, size, want, extra, _ = EXPECT[name]
    cmd = [str(Path(PREFIX) / "bin" / "hfim-rtl-c906"), "--program", str(PROGS / f"{name}_mhcr7f_mhint610c.elf"),
           "--max-cycles", "3000000", "--init-addr", "0x80000046", "--observe", f"{hex(result)}:{size}"]
    for a in extra:
        cmd += ["--observe", f"{a}:64"]
    g = rec(cmd, "--cache-trace", "--mhcr-trace")
    assert (g["status"], g["exit_code"], g["mhcr"]["de_window"]) == ("completed", 0, "on")
    assert g["observed"] == {hex(result): want, **extra}
    ic, dc = g["cache_trace"]["l1i"]["check"], g["cache_trace"]["l1d"]["check"]
    assert ic["valid"] == ic["equal"] > 6  # more lines than without prefetch (6 on mmult)
    assert dc["valid"] == dc["equal"] and dc["stored"]["bytes"] == dc["stored"]["equal"]
