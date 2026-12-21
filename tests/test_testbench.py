# SPDX-FileCopyrightText: 2026 HI-REST and the HFIM contributors
# SPDX-License-Identifier: MIT
"""The testbenches of a built prefix (HFIM_SIM_RTL=<prefix>, the native form's
root): the read trace, state_equal_at_end, fault.instret and the
propagation of a written flop (0.5.0). HFIM's own tests (tests/test_rtl_*.py
in hfim) cover the rest of the contract.

    HFIM_SIM_RTL=<prefix> python3 -m pytest tests

`sum.hex` is the PicoRV32 program of the README (741 cycles, a0 the
accumulator); `sum_riscv64.elf` is HFIM's `sum` built for the openC906
design (1702 cycles, a3 = x13 the accumulator, `result` at 0x80000250).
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
    return {k: v for k, v in r.items() if k not in ("fault", "max_cycles", "state_equal_at_end",
                                                    "checkpoint")} == \
        {k: v for k, v in g.items() if k != "max_cycles"}


# -- state_equal_at_end ------------------------------------------------------

@pytest.mark.parametrize("cmd", [PICO, C906], ids=["picorv32", "c906"])
def test_a_golden_has_no_state_equal_at_end(cmd):
    assert "state_equal_at_end" not in rec(cmd)


def test_state_equal_at_end_picorv32():
    # a0 flipped: an SDC; s11 (never read, never written): masked, its flop
    # differs to the end; a fault after the end: never applied, the golden.
    sdc = rec(PICO, "--fault", "cpuregs[10]:4:300:bitflip")
    assert (sdc["mmio_result"], sdc["state_equal_at_end"]) == ("0x8b", False)
    latent = rec(PICO, "--fault", "cpuregs[27]:4:300:bitflip")
    assert (latent["mmio_result"], latent["state_equal_at_end"]) == ("0x9b", False)
    late = rec(PICO, "--fault", "cpuregs[27]:4:5000:bitflip")
    assert (late["fault"]["applied"], late["state_equal_at_end"]) == (False, True)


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
    assert cut["checkpoint"]["cut"] is not None and cut["state_equal_at_end"] is True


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
    assert unread and {r["state_equal_at_end"] for r in unread} == {True, False}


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
    res = {c: (r["observed"]["0x80000250"], r["state_equal_at_end"]) for c, r in out.items()}
    assert res == {1173: ("9b000000", True), 1174: ("ab000000", False), 1187: ("ab000000", False),
                   1188: ("9b000000", True), 1190: ("9b000000", True)}
