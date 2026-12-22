# hfim-sim-rtl

HFIM's RTL simulator package: two CPU designs, PicoRV32 and openC906,
verilated with Verilator, and HFIM's testbench for each, which injects one
fault at a clock cycle into a state element of the design (a flip-flop or a
register-file word), a word of one of openC906's memories (its L1 caches
among them, 0.7.0) or the testbench's RAM. It is the package of
HFIM's [RTL backend](https://github.com/HI-REST/hfim/blob/main/docs/backends/rtl.md).

| | |
|---|---|
| Designs | [PicoRV32](https://github.com/YosysHQ/picorv32) at `ef203c2b0a3fb793280f5114941416c425c5b461`, default parameters (RV32I), `designs/picorv32/picorv32.v` (ISC): `archs.riscv32`, board `hfim-rtl-picorv32` |
| | [openC906](https://github.com/T-Head-Semi/openc906) at `b0c06eb1f8b3bae663bd8b87eac89ff48e68a57f`, default configuration (RV64GC, FPU, 32 KiB I$ and D$, Sv39), `designs/c906/openc906/` (Apache-2.0): `archs.riscv64`, board `hfim-rtl-c906` (0.4.0) |
| Verilator | 5.030, image `verilator/verilator@sha256:f95cdc070ef5de2f6b0feb913dc4b708a140baa8b582cbc2654f2251938d2a1f` |
| Forms | docker: image `hfim-sim-rtl:<version>`; native: Verilator built from source and the testbench, under `$HFIM_SIM_RTL` |
| Testbench contract | protocol 1, [PROTOCOL.md](PROTOCOL.md); `--batch` runs many faults in one process; `--checkpoints` starts a fault from the golden's checkpoints (0.4.0); every fault record says whether the run's state at its end is the golden's, `fault.state_equal_at_end` (0.5.0); memory faults, `memory:ADDR:SIZE:BITS:CYCLE:MODEL`, and the golden's `sp_min` and RAM read trace (0.6.0); openC906's memories as targets, one per memory with its family, and the golden's line trace of the L1 caches, `--cache-trace` (0.7.0) |

## Install

```sh
hfim sim install rtl            # the newest release
hfim sim install rtl@0.7.0      # one version
```

In a campaign repository `hfim setup` installs the version its template
pins. The install clones the release's tag and registers its manifest. In
the docker form it downloads the image the manifest names
(`runtime.docker.prebuilt`, pinned by digest) as `hfim-sim-rtl:<version>`;
`--from-source` builds it instead.

With `HFIM_RUNTIME=native` (a Server account sets it) the install builds the
native form: `install.sh` clones Verilator 5.030 (the release in the image),
builds it into `<prefix>/verilator` and the testbenches with it. With 8 jobs
once Verilator is built: PicoRV32 16 s (0.4.0), openC906 105 s (0.6.0 and
0.7.0); Verilator itself about 70 s; all local. It needs no root, only git,
g++, make, autoconf, flex, bison, perl, patch and python3. `hfim` chooses
the prefix (`$HFIM_HOME/sim/hfim-sim-rtl/<version>`, or the server's
simulator root) and writes it into the registered manifest.

Both forms build with `scripts/build_design.sh`, so the native install holds the
same files as the image under its prefix, and the same `targets.json`.

## Working on the testbench

To change the testbench, add a design, or install on a machine without
access to GitHub, build a checkout. From the directory that holds it:

```sh
hfim sim install --path hfim-sim-rtl
```

A checkout is always built, never downloaded: in the docker form `build.sh`
(a `docker build`, about three minutes with 8 jobs and no Docker cache, 0.4.1,
local: most of it is openC906), which also tags the image
`hfim-sim-rtl:latest`; with `HFIM_RUNTIME=native`, `install.sh`. To build the
image or the native form alone:

```sh
./build.sh
HFIM_SIM_RTL=$HOME/hfim-sim-rtl-native ./install.sh
```

## What the image holds

The native form has the same files under its prefix instead of `/opt/hfim-rtl`.

- `/opt/hfim-rtl/bin/hfim-rtl-picorv32`: the testbench (`tb/tb_picorv32.cpp`) linked with the verilated core.
- `/opt/hfim-rtl/share/picorv32/targets.json`: the fault targets, and `SHA256SUMS` with its hash and the design's.
- `/opt/hfim-rtl/bin/hfim-rtl-c906`: the openC906 testbench (`tb/tb_c906.cpp`).
- `/opt/hfim-rtl/share/c906/targets.json`: its targets, and `SHA256SUMS`, the file list, the patch and openC906's licence.

The targets are the variables the design assigns with a non-blocking assignment, from
Verilator's own AST (`scripts/state_elements.py`), minus the simulation-only registers in
`designs/picorv32/exclude.txt`, with their widths read through VPI (`--list-targets`).

## Dead targets

Some targets cannot change anything the testbench observes with this build's
parameters (the defaults: `ENABLE_IRQ=0`, no PCPI) and its port ties (`irq`
and the PCPI inputs at 0; only the memory interface and `trap` read): the IRQ
state and timer, the PCPI handshake and `instr_ecall_ebreak` (an `ebreak`
traps as an unknown instruction without PCPI), the compressed-ISA prefetch
flags, the two-cycle ALU and compare flags, and flip-flops only debug code
reads (`next_insn_opcode`, the decoder trigger copies). `targets.json` keeps them and
tags them `"dead": "param"`; HFIM leaves them out of its draw unless the
campaign asks for them.

They come from Yosys: `designs/picorv32/tb_env.v` instantiates the core as the
testbench drives it, `scripts/dead_elements.ys` drops the logic that reaches
no port (constant folding and the removal of unused cells only, bit by bit
after `techmap`; nothing that removes a flip-flop for its value, which a
fault changes), and every core flip-flop bit that does not survive is dead.
The result is committed as `designs/picorv32/dead.txt`, whose header names the
Yosys release, the image it ran in (pinned by digest), the command and the
sha256 of each input; `build_design.sh` tags the targets from it and refuses
to build when an input changed since. To regenerate it, or check it (docker
and python3):

```sh
scripts/dead_elements.sh            # writes designs/picorv32/dead.txt
scripts/dead_elements.sh --check    # regenerates into a scratch dir and diffs
```

Why a committed file and not Yosys in the build: the native form builds on a
host without root from git, g++ and a few other tools, and Yosys from source
would add a long build and its dependencies (Tcl, readline, libffi) for a
list that changes only with the design, its parameters or the testbench's
ties; the image would need a second toolchain in its base. The file is
reviewed like code and the check reproduces it.

The list is per bit (Yosys keeps a flip-flop bit by bit), and `targets.json`
tags whole targets with `"dead": "param"`, adding `"dead_bits"` for a target
only partly dead; in this build every dead target is dead in all its bits. A
register file is dead only as a whole (its memory cell gone); `cpuregs[0]` is
excluded in `exclude.txt`.

Which targets a given program never reads (register-file words, the cycle
and instruction counters; on openC906 the registers x1 to x31 and f0 to f31,
0.5.0) depends on the program: the testbench reports them on the golden run
with `--read-trace` (PROTOCOL.md) and HFIM records them with the campaign.

## openC906

`designs/c906/openc906/` holds the 247 RTL files of openC906 that upstream's
`C906_asic_rtl.fl` lists, unmodified (`designs/c906/openc906.sha256`, checked
before every build; `scripts/openc906_check.sh` compares them with a clone of
the pinned commit). They are vendored, not fetched, for both forms: 6.3 MB
against the 68 MB upstream repository, the image builds with no network
(like PicoRV32), the native form needs no extra download, and a release
clone (`hfim sim install`, a tag clone without submodules) has them. The
one patch Verilator needs (`designs/c906/patches/`) is applied to a scratch
copy; `NOTICE.md` says what it changes.

`designs/c906/c906_top.sv` ties the core as openC906's own `smart_run` does
(debug ports idle, no interrupt source) and brings out the AXI port, the
retire port and the exception strobe; the testbench is the AXI slave, with
the QEMU virt map (PROTOCOL.md, openC906). Only the state elements are
public (a generated `.vlt`, not `--public-flat-rw`), which is 4x faster
(G0: 8 s instead of 34 s for the `mmult` golden, one run each, local). The targets are the
flip-flops and, from 0.7.0, the memories: the cache, BHT and JTLB arrays
and a few register arrays (585,566 of the core's 615,694 state bits), one
target per memory (`"kind": "memory"`, its width, depth and family from
`designs/c906/memories.txt`), so the list is 0.75 MB where one target per
word was 71 MB. Making them public costs neither build time nor speed
(measured against 0.6.0 below). A flop campaign's `all` stays the
flip-flops; the caches are drawn by HFIM's `fault: cache_l1i` and
`cache_l1d` (PROTOCOL.md, Caches). `scripts/dead_elements.sh c906`
finds the dead targets with Yosys, as for PicoRV32.

## Try the testbench

From the directory that holds this checkout (the image is built), the standalone program
of `tests/` sums 32 words and writes the result to the testbench's MMIO word:

```sh
docker run --rm --name rtl_hfim_try -v "$PWD/hfim-sim-rtl/tests:/p:ro" hfim-sim-rtl:0.7.0 \
    /opt/hfim-rtl/bin/hfim-rtl-picorv32 --program /p/sum.hex
docker run --rm --name rtl_hfim_try -v "$PWD/hfim-sim-rtl/tests:/p:ro" hfim-sim-rtl:0.7.0 \
    /opt/hfim-rtl/bin/hfim-rtl-picorv32 --program /p/sum.hex --max-cycles 7410 --fault 'cpuregs[10]:4:300:bitflip'
```

The first prints `"status": "completed"`, `"cycles": 741`, `"mmio_result": "0x9b"`; the
second, the same run with bit 4 of the accumulator flipped, `"mmio_result": "0x8b"` and the
register's value before and after the write.

With `--batch` one process runs a fault per line of its stdin and prints a result line for
each, the one `--fault` prints (the program comes on stdin too with `--program -`,
PROTOCOL.md). HFIM runs one such process per worker:

```sh
printf 'cpuregs[10]:4:300:bitflip\nreg_next_pc:31:300:bitflip\n' | \
    docker run -i --rm --name rtl_hfim_try -v "$PWD/hfim-sim-rtl/tests:/p:ro" hfim-sim-rtl:0.7.0 \
    /opt/hfim-rtl/bin/hfim-rtl-picorv32 --batch --program /p/sum.hex --max-cycles 7410
```

## Checkpoints

The core is verilated with `--savable`, so the testbench can save and
restore the model's whole state. A golden run with `--checkpoints-out`
keeps up to 64 checkpoints (the model's state, the RAM and the testbench's
own fields, and their hash); a fault run with `--checkpoints` starts from
the last one before its cycle, and with `--early-stop M` a bit flip whose
state is the golden's again at one of the next `M` checkpoints stops there
with the golden's end, the record the run to the end prints (PROTOCOL.md):

```sh
docker run --rm --name rtl_hfim_try -v "$PWD/hfim-sim-rtl/tests:/p:ro" hfim-sim-rtl:0.7.0 sh -c '
    b=/opt/hfim-rtl/bin/hfim-rtl-picorv32
    $b --program /p/sum.hex --checkpoints-out /tmp/ck > /dev/null
    $b --program /p/sum.hex --max-cycles 7410 --fault "decoded_imm:7:300:bitflip" \
       --checkpoints /tmp/ck --early-stop 16'
```

The container format and the memory serializers are in `tb/checkpoint.h`,
which knows nothing of PicoRV32.

## State at the end

0.5.0: in the record of every run with a fault, the `fault` object ends
with `"state_equal_at_end": true|false`, whether the run ended as the golden did
in the golden's whole state (the model's, as `--savable` serializes it, and
the testbench's: RAM, devices, counters). A masked fault with `false` left
something behind (a latent fault); every other field is the one 0.4.1
prints. Without `--checkpoints` the testbench runs the fault-free program
once per process to have the golden's end (once per `--fault` run, once per
batch); with them it reads it from the checkpoint file. PROTOCOL.md, State
at the end, has the definition and the early-stop cases.

## Memory faults

0.6.0 (the manifest's `memory_faults: true`): a fault in the testbench's RAM,
the memory chip outside the core (PicoRV32: 128 KiB at `0x0`; openC906:
64 MiB at `0x80000000`), with the address, access size and bits of HFIM's
`fault: memory` on QEMU and gem5. At the cycle the testbench reads the
access, applies the model to the named bits and writes it back; a stuck-at
is forced again after every later store into the access, so it holds to the
end. The record reports the address and the access before and after
(PROTOCOL.md, Memory faults):

```sh
docker run --rm --name rtl_hfim_try -v "$PWD/hfim-sim-rtl/tests:/p:ro" hfim-sim-rtl:0.7.0 \
    /opt/hfim-rtl/bin/hfim-rtl-picorv32 --program /p/sum_riscv32.elf --max-cycles 8510 \
    --init-addr 0x30 --observe 0x2e4:4 --fault memory:0x264:4:4:63:bitflip
```

prints `"observed": {"0x2e4": "ab000000"}` (data[0], 3, became 0x13 before the
loop read it: 155 + 16) and `"before": "0x3", "after": "0x13"`.
`--sp-min` and `--ram-trace` on the golden give the lowest sp from fim_init
on (`section: .stack-live`) and the first and last read of every RAM word.

The caches of openC906 (the template turns the I-cache on, the D-cache
off): a data word is read from the RAM at every load, so a fault in it acts
as on QEMU. Code is fetched through the I-cache, so a fault in an
instruction whose line the I-cache already holds acts only if the line is
filled again; QEMU, with no cache model, executes the faulty instruction.
Measured on `tests/sum_riscv64.elf` (`--ram-trace` shows the line
`0x80000050` of the loop filled once, at cycle 1132): bit 2 of `c.addw
a5,a5,a3` at `0x80000058` (a3 becomes a2) flipped at cycle 1100, before the
fill, gives `result` `0x80000255` (sdc); flipped at 1300 or 1600, with the
loop in the I-cache, the run is masked although the RAM holds the faulty
instruction (`state_equal_at_end` false). `data[22]` at `0x80000228` lies in
a line the loop reads from the RAM four times, at cycles 1499 to 1541 (one
read per load): bit 4 flipped at 1505, after the line's first read, gives
`0xab` (sdc), which a D-cache holding the line would have masked. On
PicoRV32 the same kind of flip in the loop (`add a4,a4,a3` at `0x24c`, bit
20) gives an sdc at cycles 100, 300 and 600.

## Cache faults (openC906)

0.7.0: a fault in a word of a memory of the design, such as the I-cache's
data array, names the word, `<memory>[INDEX]:BIT:CYCLE:MODEL`, and the
golden's `--cache-trace` records every fill and invalidation of each L1
line (the valid bits and tags of the tag arrays), with the layout of a
line's bytes in the data array, checked at the end against the RAM
(PROTOCOL.md, Caches). The same flip as above, now in the I-cache's copy of
`c.addw` (byte 24 of the loop's line, set 1 way 0, the word 11 of
`x_aq_spsram_2048x32_0.x_aq_f_spsram_2048x32.ram0.mem`):

```sh
docker run --rm --name rtl_hfim_try -v "$PWD/hfim-sim-rtl/tests:/p:ro" hfim-sim-rtl:0.7.0 \
    /opt/hfim-rtl/bin/hfim-rtl-c906 --program /p/sum_riscv64.elf --max-cycles 17020 \
    --init-addr 0x80000070 --observe 0x80000250:4 \
    --fault x_cpu_top.x_aq_top_0.x_aq_core.x_aq_ifu_top.x_aq_ifu_icache.x_aq_ifu_icache_data_array.x_aq_spsram_2048x32_0.x_aq_f_spsram_2048x32.ram0.mem[11]:2:1300:bitflip
```

gives `"observed": {"0x80000250": "55020080"}` (sdc) with `"before": "0xb5",
"after": "0xb1"` and the line valid (`cache_line`), where the RAM flip at
1300 is masked; at cycle 1100, before the line is filled, the refill
overwrites it (masked, the golden's state). HFIM draws these faults with
`fault: cache_l1i` and `cache_l1d`, over every line or over the lines the
golden's trace says are valid (`cache_lines`). The template keeps the
D-cache off: no D-cache line is ever valid, and its trace has no line
layout.

## Layout

| Path | What |
|---|---|
| `manifest.yaml` | what HFIM reads: backends, boards, both forms, the binary, the target list |
| `Dockerfile`, `build.sh` | the image |
| `install.sh` | the native form |
| `designs/picorv32/` | the design, its licence, the target exclusions, the dead targets (`dead.txt`), the GPR names (`arch_regs.txt`) and the testbench's view of the core for Yosys (`tb_env.v`) |
| `designs/c906/` | openC906 (vendored), its file list, the wrapper `c906_top.sv`, the patch, the exclusions, the dead targets, the GPR names (`arch_regs.txt`) and the family of each memory (`memories.txt`) |
| `tb/tb_picorv32.cpp`, `tb/tb_c906.cpp`, `tb/checkpoint.h` | the testbenches, and their checkpoints |
| `scripts/` | the build both forms share, the target enumeration and the dead-target generation (`dead_elements.sh`) |
| `tests/` | a standalone program for a quick check, `sum_riscv32.elf` and `sum_riscv64.elf` (HFIM's `sum` for PicoRV32 and openC906) and `test_testbench.py`, the testbenches' own checks (`HFIM_SIM_RTL=<prefix> python3 -m pytest tests`) |
