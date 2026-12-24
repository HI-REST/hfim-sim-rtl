# SPDX-FileCopyrightText: 2026 HI-REST and the HFIM contributors
# SPDX-License-Identifier: MIT
"""The rocket4 testbench of a built prefix (HFIM_SIM_RTL=<prefix>), 0.9.0.

    HFIM_SIM_RTL=<prefix> python3 -m pytest tests/test_rocket4.py

`rocket4/map.elf`, `next_read.elf`, `long.elf` and `evict.elf` are bare-metal
programs (rocket4/build.sh): the map test (every core puts a value of its own
in each of x1..x31, waits, stores them), a flip that lasts one cycle, a run
long enough for checkpoints past 0 (early stop), and a dirty line evicted
while a run may end.
`rocket4/zephyr_pi.elf` is the PolarFire Zephyr template's zephyr_pi
(d97489a, source unchanged) built for rocket4 with rocket4/zephyr/ (its
devicetree overlay and conf); its golden takes about 2 minutes, and the
tests that run it are marked `zephyr`, and evict.elf's sweep of about 1800
runs is marked `slow` (`-m "not zephyr and not slow"` leaves them out).
"""
import json
import os
import subprocess
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

import pytest

HERE = Path(__file__).resolve().parent
PREFIX = os.environ.get("HFIM_SIM_RTL")
if not PREFIX:
    pytest.skip("set HFIM_SIM_RTL to a built prefix", allow_module_level=True)
TB = str(Path(PREFIX) / "bin" / "hfim-rtl-rocket4")
R4 = HERE / "rocket4"
CORES, REGS = 4, 31


def nm(elf, sym):
    out = subprocess.run(["riscv64-unknown-elf-nm", str(elf)], capture_output=True, text=True, check=True).stdout
    for line in out.splitlines():
        p = line.split()
        if len(p) == 3 and p[2] == sym:
            return int(p[0], 16)
    raise KeyError(sym)


def run(args, stdin=None):
    p = subprocess.run([TB] + [str(a) for a in args], input=stdin, capture_output=True, text=True)
    assert p.returncode == 0, p.stderr
    return json.loads(p.stdout.strip().splitlines()[-1])


def batch(args, lines):
    p = subprocess.run([TB, "--batch"] + [str(a) for a in args], input="\n".join(lines) + "\n",
                       capture_output=True, text=True, check=True)
    return [json.loads(l) for l in p.stdout.splitlines()]


def targets():
    return json.load(open(Path(PREFIX) / "share" / "rocket4" / "targets.json"))


def target(core, reg):
    (t,) = [t for t in targets() if t["core"] == core and t["arch_reg"] == f"x{reg}"]
    return t["name"]


def value(core, reg):
    return (0xa5 << 56) | (core << 16) | reg


def words(hexbytes):
    b = bytes.fromhex(hexbytes)
    return [int.from_bytes(b[i:i + 8], "little") for i in range(0, len(b), 8)]


# -- the target list ---------------------------------------------------------

def test_the_targets_are_the_4_x_31_integer_registers():
    t = targets()
    assert len(t) == CORES * REGS
    assert [(x["core"], x["arch_reg"]) for x in t] == [(k, f"x{n}") for k in range(CORES) for n in range(1, 32)]
    assert all(x["width"] == 64 and x["kind"] == "flop" for x in t)
    assert len({x["name"] for x in t}) == len(t)
    # xN is Memory[31 - N] of its core's register file.
    assert target(0, 1) == "ldut.tile_prci_domain.element_reset_domain_rockettile.core.rf_ext.Memory[30]"
    assert target(2, 10) == "ldut.tile_prci_domain_2.element_reset_domain_rockettile.core.rf_ext.Memory[21]"
    p = subprocess.run([TB, "--list-targets"], capture_output=True, text=True, check=True)
    assert json.loads(p.stdout) == t


# -- the map test --------------------------------------------------------------

MAP = R4 / "map.elf"
DUMP = nm(MAP, "dump_area")
MAP_ARGS = ["--program", MAP, "--max-cycles", 400000, "--observe", f"{hex(DUMP)}:1024"]


def dumped(r):
    """dump[core][reg] as the program stored it, read as `observed`."""
    w = words(r["observed"][hex(DUMP)])
    return [[w[32 * k + n] for n in range(32)] for k in range(CORES)]


def arrivals(sym):
    return run(MAP_ARGS + ["--arrival-addr", hex(nm(MAP, sym))])["arrivals"]


def window():
    """A cycle at which every core is in its wait (after its last register
    write, before its first store)."""
    last_set = max(min(c for c, k in arrivals("wait") if k == core) for core in range(CORES))
    first_dump = min(c for c, k in arrivals("dump"))
    assert last_set + 20 < first_dump
    return (last_set + first_dump) // 2


def test_every_core_holds_its_own_value_in_every_register():
    r = run(MAP_ARGS + ["--gprs"])
    assert r["status"] == "completed" and r["exit_code"] == 0 and r["exit_core"] == 0
    # What the program stored: hart k put value(k, N) in xN.
    d = dumped(r)
    for k in range(CORES):
        for n in range(1, 32):
            assert d[k][n] == value(k, n), (k, n)
    # What the testbench reads at Memory[31 - N] of tile k (--gprs) is
    # value(k, N) for every register the code after the dump leaves alone:
    # the index map and the tile-to-hart map hold.
    kept = [n for n in range(1, 32) if n not in (5, 6, 7, 28, 30, 31)]
    for k in range(CORES):
        for n in kept:
            assert int(r["gprs"][k][f"x{n}"], 16) == value(k, n), (k, n)


def test_a_flip_in_core_k_xn_changes_that_register_and_no_other():
    c = window()
    golden = dumped(run(MAP_ARGS))
    lines = [f"{target(k, n)}:{(7 * k + n) % 64}:{c}:bitflip" for k in range(CORES) for n in range(1, 32)]
    for line, r in zip(lines, batch(MAP_ARGS, lines)):
        f = r["fault"]
        k, n, bit = f["core"], int(f["arch_reg"][1:]), f["bit"]
        assert f["applied"] and int(f["after"], 16) == int(f["before"], 16) ^ (1 << bit) == value(k, n) ^ (1 << bit)
        d = dumped(r)
        for kk in range(CORES):
            for nn in range(1, 32):
                want = value(kk, nn) ^ ((1 << bit) if (kk, nn) == (k, n) else 0)
                assert d[kk][nn] == want, (line, kk, nn)


# -- a flip between edges is seen by the next read ------------------------------

NR = R4 / "next_read.elf"
RESULT = nm(NR, "result")
NR_ARGS = ["--program", NR, "--max-cycles", 200000, "--observe", f"{hex(RESULT)}:8"]


def test_a_flip_for_one_cycle_is_seen_by_the_one_read_in_it():
    g = run(NR_ARGS + ["--arrival-addr", hex(nm(NR, "loop"))])
    assert words(g["observed"][hex(RESULT)])[0] == 2048
    loops = [c for c, k in g["arrivals"]]
    assert len(loops) == 64
    # Every cycle of the 33rd iteration of the loop and a few more: x10 (1)
    # has bit 4 set from the edge of c to the edge of c + 1 only.
    lo, hi = loops[32], loops[33] + 4
    seen = {}
    for c in range(lo, hi):
        p = subprocess.run([TB] + [str(a) for a in NR_ARGS] + ["--fault", f"{target(0, 10)}:4:{c}:bitflip",
                                                                "--unflip-after", "1"],
                           capture_output=True, text=True, check=True)
        r = json.loads(p.stdout.strip().splitlines()[-1])
        seen[c] = (words(r["observed"][hex(RESULT)])[0] - 2048) // 16
    # One add a cycle reads x10 (rs1 and rs2 in turn): the flip changes the
    # sum by exactly one read in the cycles where an add is in decode, by
    # none in the loop's branch bubble, never by two.
    assert set(seen.values()) <= {0, 1}, seen
    assert sum(seen.values()) >= 30, seen
    # Held to the end it reaches every later read.
    r = run(NR_ARGS + ["--fault", f"{target(0, 10)}:4:{lo}:bitflip"])
    assert words(r["observed"][hex(RESULT)])[0] > 2048 + 16 * 900


# -- ends -----------------------------------------------------------------------

def test_the_exit_device_ends_the_run_and_names_the_core_that_wrote_it():
    r = run(MAP_ARGS)
    assert (r["status"], r["exit_code"], r["exit_core"]) == ("completed", 0, 0)
    assert len(r["cores"]) == 4 and all(c["instret"] > 4000 for c in r["cores"])


def test_the_exit_addr_ends_the_run_at_its_retirement():
    park = nm(MAP, "park")
    r = run(MAP_ARGS + ["--exit-addr", hex(park)])
    # The first core to reach park (a core other than 0 that has stored and
    # met) ends the run before core 0 writes the exit device.
    assert r["status"] == "completed" and r["exit_core"] in (1, 2, 3)
    assert r["cycles"] < run(MAP_ARGS)["cycles"]


def test_a_trap_is_a_crash_and_the_crash_addr_too():
    # A flip in core 2's dump base (x31) once it is computed sends its next
    # store outside the DRAM: an access fault, a crash (no handler here).
    (at,) = [c for c, k in arrivals("stores") if k == 2]
    lines = [f"{target(2, 31)}:40:{at}:bitflip"]
    (r,) = batch(MAP_ARGS, lines)
    assert r["status"] == "crash" and r["exit_core"] == 2 and "on core 2" in r["crash_reason"], r
    assert r["crash_reason"].startswith("trap: store access fault"), r
    # With --crash-addr a trap before the program has a handler (mtvec still
    # 0) is a crash too.
    (r,) = batch(MAP_ARGS + ["--crash-addr", hex(nm(MAP, "park"))], lines)
    assert r["status"] == "crash" and r["crash_reason"].startswith("trap before a handler: store access fault"), r
    r = run(MAP_ARGS + ["--crash-addr", hex(nm(MAP, "park"))])
    assert r["status"] == "crash" and r["crash_reason"].startswith("fatal handler"), r


def test_max_cycles_is_a_timeout():
    r = run(["--program", MAP, "--max-cycles", 3000])
    assert (r["status"], r["cycles"], r["exit_core"], r["exit_code"]) == ("timeout", 3000, None, None)


def test_rocket4_refuses_what_it_does_not_take():
    for args in (["--read-trace"], ["--sp-min"], ["--fault", f"{target(0, 1)}:1:5:stuck0"],
                 ["--fault", "memory:0x80000000:4:1:5:bitflip"], ["--fault", f"{target(0, 1)}:64:5:bitflip"]):
        p = subprocess.run([TB, "--program", MAP] + args, capture_output=True, text=True)
        assert p.returncode == 2, args
    (e,) = batch(MAP_ARGS, [f"{target(0, 1)}:1:5:stuck1"])
    assert e["error"] == "rocket4 takes bit flips only, got stuck1"


# -- checkpoints, early stop and batch on the map program -----------------------

def test_map_faults_are_the_same_from_reset_from_checkpoints_and_in_batch(tmp_path):
    ck = tmp_path / "ck.bin"
    g = run(MAP_ARGS + ["--checkpoints-out", ck, "--checkpoint-count", 16])
    assert g == run(MAP_ARGS)
    c = window()
    (at,) = [x for x, k in arrivals("stores") if k == 2]
    lines = [f"{target(1, 5)}:3:{c}:bitflip", f"{target(3, 20)}:63:{c + 100}:bitflip",
             f"{target(2, 31)}:40:{at}:bitflip", f"{target(2, 7)}:0:{c // 2}:bitflip"]
    one = [run(MAP_ARGS + ["--fault", l]) for l in lines]
    assert batch(MAP_ARGS, lines) == one
    cut = batch(MAP_ARGS + ["--checkpoints", ck, "--early-stop", 16], lines)
    for a, b in zip(one, cut):
        assert {k: v for k, v in b.items() if k != "checkpoint"} == a
        assert b["checkpoint"]["restored"] is not None


# -- early stop past checkpoint 0 (long.elf) --------------------------------------

LONG = R4 / "long.elf"
SLOT = nm(LONG, "slot")
LONG_ARGS = ["--program", LONG, "--max-cycles", 2000000, "--observe", f"{hex(SLOT)}:8"]


@pytest.fixture(scope="module")
def long_golden(tmp_path_factory):
    ck = tmp_path_factory.mktemp("long") / "ck.bin"
    g = run(LONG_ARGS + ["--checkpoints-out", ck])
    (wrote,) = [c for c, k in run(LONG_ARGS + ["--arrival-addr", hex(nm(LONG, "wrote"))])["arrivals"]]
    return g, wrote, ck


def test_early_stop_cuts_from_a_checkpoint_past_0_and_only_on_the_whole_state(long_golden):
    g, wrote, ck = long_golden
    assert g["status"] == "completed" and g["cycles"] > 3 * 65536 and wrote > 65536
    assert words(g["observed"][hex(SLOT)])[0] == 0x1234
    dead = f"{target(0, 11)}:9:{wrote}:bitflip"      # x11, rewritten a few instructions on
    line = f"{target(0, 10)}:9:{wrote}:bitflip"      # x10, stored into a line that stays dirty
    reset = [run(LONG_ARGS + ["--fault", l]) for l in (dead, line)]
    cut = batch(LONG_ARGS + ["--checkpoints", ck, "--early-stop", 16], [dead, line])
    for a, b in zip(reset, cut):
        assert {k: v for k, v in b.items() if k != "checkpoint"} == a
    # The dead register: restored from a checkpoint past 0, cut at the next one.
    c = cut[0]["checkpoint"]
    assert c["restored"] >= 65536 and c["restored"] <= wrote and c["cut"] is not None and c["cut"] > wrote, c
    assert c["full"] == 1 and cut[0]["fault"]["state_equal_at_end"] is True
    # The stored flip: the registers, PCs and DRAM (the cheap state) are the
    # golden's, the D-cache line is not: whole-state comparisons, no cut.
    c = cut[1]["checkpoint"]
    assert c["restored"] >= 65536 and c["full"] >= 1 and c["cut"] is None, c
    assert words(cut[1]["observed"][hex(SLOT)])[0] == 0x1234 ^ (1 << 9)
    assert cut[1]["fault"]["state_equal_at_end"] is False


def test_a_damaged_checkpoint_is_an_error_line_and_the_batch_goes_on(long_golden, tmp_path):
    g, wrote, ck = long_golden
    b = bytearray(ck.read_bytes())
    # File: magic, build, key, every, count; then per checkpoint cycle, hash,
    # model (u32 size, bytes: u64 length first), bench. Change checkpoint 1's
    # model length.
    pos = 8 + 8 + 8 + 8 + 4
    for i in range(2):
        pos += 16
        size = int.from_bytes(b[pos:pos + 4], "little")
        if i == 1:
            b[pos + 4:pos + 12] = (int.from_bytes(b[pos + 4:pos + 12], "little") + 8).to_bytes(8, "little")
        pos += 4 + size
        pos += 4 + int.from_bytes(b[pos:pos + 4], "little")
    bad = tmp_path / "bad.bin"
    bad.write_bytes(bytes(b))
    early = f"{target(0, 11)}:9:100:bitflip"
    lines = [f"{target(0, 11)}:9:{65536 + 10}:bitflip", early, f"{target(0, 10)}:1:{65536 + 20}:bitflip"]
    r = batch(LONG_ARGS + ["--checkpoints", bad, "--early-stop", 16], lines)
    assert len(r) == 3
    assert "damaged checkpoints" in r[0]["error"] and "damaged checkpoints" in r[2]["error"]
    assert r[1]["status"] == "completed" and r[1]["checkpoint"]["restored"] == 0


def test_a_golden_that_timed_out_is_no_golden_end(tmp_path):
    ck = tmp_path / "ck.bin"
    g = run(MAP_ARGS[:3] + [3000] + MAP_ARGS[4:] + ["--checkpoints-out", ck])
    assert g["status"] == "timeout"
    line = f"{target(1, 20)}:3:20:bitflip"      # x20 of core 1 at cycle 20: rewritten by its SETALL
    plain = run(MAP_ARGS + ["--fault", line])
    (r,) = batch(MAP_ARGS + ["--checkpoints", ck, "--early-stop", 16], [line])
    assert plain["fault"]["state_equal_at_end"] is True
    assert {k: v for k, v in r.items() if k != "checkpoint"} == plain
    assert r["checkpoint"]["cut"] is None and r["checkpoint"]["compared"] == 0


def test_observe_is_two_whole_numbers():
    for v in ("0x80003000:8x", "0x80003000x:8", "0x80003000:0xffffffffffffffff", "0x80003000:-1", ":8"):
        p = subprocess.run([TB, "--program", MAP, "--observe", v], capture_output=True, text=True)
        assert p.returncode == 2, v


# -- a write-back in flight at the end (evict.elf) ---------------------------------

EV = R4 / "evict.elf"
LINE_A = nm(EV, "line")


@pytest.mark.slow
def test_a_line_on_its_way_to_the_dram_is_read_right_or_flagged():
    args = ["--program", EV, "--observe", f"{hex(LINE_A)}:8"]
    start = run(args + ["--max-cycles", 300000, "--arrival-addr", hex(nm(EV, "evicting"))])["arrivals"][0][0]
    spin = run(args + ["--max-cycles", 300000, "--arrival-addr", hex(nm(EV, "spin"))])["arrivals"][0][0]
    seen = {}

    def at(c):
        r = run(args + ["--max-cycles", c])
        assert r["status"] == "timeout"
        return c, words(r["observed"][hex(LINE_A)])[0], r.get("observed_pending", {}).get("releases", 0)

    with ThreadPoolExecutor(8) as ex:
        for c, v, rel in ex.map(at, range(start, spin + 40)):
            seen[c] = (v, rel)
    # Every end reads the stored value, or flags the line as on its way.
    bad = {c: x for c, x in seen.items() if x[0] != 0x1122334455667788 and not x[1]}
    assert not bad, bad
    # The eviction happens in the window and its flight is seen.
    assert any(rel for v, rel in seen.values()), "the write-back never in flight at an end"
    assert seen[spin + 39] == (0x1122334455667788, 0)


# -- zephyr_pi ------------------------------------------------------------------

ZP = R4 / "zephyr_pi.elf"
PI240 = ("3141592653589793238462643383279502884197169399375105820974944592307816406286208998628034825342117067982148"
         "0865132823066470938446095505822317253594081284811174502841027019385211055596446229489549303819644288109756"
         "659334461284756482337867831652712019091456485669234603486104543266482133936072602491412737245870066063155881"
         "74881520920962829254091715364367892590360011330530548820466521384146951941511609433057270365759591953092186"
         "117381932611793105118548074462379962749567351885752724891227938183011949129833673362440656643086021394946395"
         "224737190702179860943702770539217176293176752384674818467669405132000568127145263560827785771342757789609173"
         "637178721468440901224953430146549585371050792279689258923542019956112129021960864034418159813629774771309960"
         "518707211349999998372978049951059731732816096318595024459455346908302642522308253344685035261931188171010003"
         "137838752886587533208381420617177669147303598253490428755468731159562863882353787593751957781857780532171226"
         "806613001927876611195909216420198")[:240]


def zephyr_args():
    return ["--program", ZP, "--max-cycles", 13000000, "--init-addr", hex(nm(ZP, "fim_init")),
            "--exit-addr", hex(nm(ZP, "fim_exit")), "--crash-addr", hex(nm(ZP, "z_fatal_error")),
            "--observe", f"{hex(nm(ZP, 'th_buffer'))}:{16 * 241}"]


@pytest.fixture(scope="module")
def zephyr_golden(tmp_path_factory):
    ck = tmp_path_factory.mktemp("zp") / "ck.bin"
    args = zephyr_args()
    with ThreadPoolExecutor(3) as ex:
        a = ex.submit(run, args + ["--checkpoints-out", ck])
        b = ex.submit(run, args + ["--dcache-check", "--arrival-addr", hex(nm(ZP, "test_thread"))])
        c = ex.submit(run, args)
        return a.result(), b.result(), c.result(), ck


@pytest.mark.zephyr
def test_zephyr_pi_golden_has_16_of_16_buffers_and_is_deterministic(zephyr_golden):
    g, traced, again, _ = zephyr_golden
    assert g["status"] == "completed" and g["exit_code"] == 0 and g["crash_reason"] is None
    buf = bytes.fromhex(g["observed"][hex(nm(ZP, "th_buffer"))])
    rows = [buf[241 * i:241 * (i + 1)] for i in range(16)]
    assert rows == [PI240.encode() + b"\0"] * 16
    # Two runs from reset, and a run that records checkpoints, print the same
    # record; the traced one adds its fields and nothing else.
    assert again == g
    assert {k: v for k, v in traced.items() if k not in ("arrivals", "dcache_check")} == g
    dc = traced["dcache_check"]
    assert dc["equal"] == dc["valid"] > 0 and dc["stored"]["equal"] == dc["stored"]["bytes"] > 0
    assert "observed_pending" not in g
    # Each of the 16 threads arrives at test_thread once, on the four cores.
    assert len(traced["arrivals"]) == 16 and {k for c, k in traced["arrivals"]} == {0, 1, 2, 3}
    assert all(g["fim_init_cycle"] < c < g["cycles"] for c, k in traced["arrivals"])
    assert g["exit_core"] == g["fim_init_core"]


@pytest.mark.zephyr
def test_zephyr_pi_faults_are_the_same_with_checkpoints_on_and_off(zephyr_golden):
    g, traced, _, ck = zephyr_golden
    arr = traced["arrivals"]
    lines = [f"{target(k % 4, n)}:{b}:{c}:bitflip" for (c, k), n, b in zip(arr[:4], (1, 2, 10, 8), (3, 17, 0, 62))]
    args = zephyr_args()
    with ThreadPoolExecutor(4) as ex:
        off = list(ex.map(lambda l: run(args + ["--fault", l]), lines))
    on = batch(args + ["--checkpoints", ck, "--early-stop", 16], lines)
    for a, b in zip(off, on):
        assert {k: v for k, v in b.items() if k != "checkpoint"} == a, (a, b)
    # Restored past checkpoint 0, and early stop fires.
    assert all(b["checkpoint"]["restored"] > 0 for b in on)
    assert any(b["checkpoint"]["cut"] is not None for b in on), [b["checkpoint"] for b in on]
