# hfim-sim-rtl

HFIM's RTL simulator package: three CPU designs, PicoRV32, openC906 and
rocket4 (four Rocket cores, 0.9.0), verilated with Verilator, and HFIM's testbench for each, which injects one
fault at a clock cycle into a state element of the design (a flip-flop or a
register-file word), a word of one of openC906's memories (its L1 caches
among them, 0.7.0) or the testbench's RAM. It is the package of
HFIM's [RTL backend](https://github.com/HI-REST/hfim/blob/main/docs/backends/rtl.md).

| | |
|---|---|
| Designs | [PicoRV32](https://github.com/YosysHQ/picorv32) at `ef203c2b0a3fb793280f5114941416c425c5b461`, default parameters (RV32I), `designs/picorv32/picorv32.v` (ISC): `archs.riscv32`, board `hfim-rtl-picorv32` |
| | [openC906](https://github.com/T-Head-Semi/openc906) at `b0c06eb1f8b3bae663bd8b87eac89ff48e68a57f`, default configuration (RV64GC, FPU, 32 KiB I$ and D$, Sv39), `designs/c906/openc906/` (Apache-2.0): `archs.riscv64`, board `hfim-rtl-c906` (0.4.0) |
| | rocket4: [Rocket Chip](https://github.com/chipsalliance/rocket-chip) at `052ab7b5bfc43d21022399bdb3561874286a3eaa`, its `TestHarness` of four RV64GC Rocket cores (32 KiB 8-way I$ and D$ each, coherent through a broadcast hub, no L2, 256 MiB DRAM), generated SystemVerilog in `designs/rocket4/verilog/` (Apache-2.0 and BSD-3-Clause): `machines.hfim-rtl-rocket4`, board `hfim-rtl-rocket4` (0.9.0) |
| Verilator | 5.030, image `verilator/verilator@sha256:f95cdc070ef5de2f6b0feb913dc4b708a140baa8b582cbc2654f2251938d2a1f` |
| Forms | docker: image `hfim-sim-rtl:<version>`; native: Verilator built from source and the testbench, under `$HFIM_SIM_RTL` |
| Testbench contract | protocol 1, [PROTOCOL.md](PROTOCOL.md); `--batch` runs many faults in one process; `--checkpoints` starts a fault from the golden's checkpoints (0.4.0); every fault record says whether the run's state at its end is the golden's, `fault.state_equal_at_end` (0.5.0); memory faults, `memory:ADDR:SIZE:BITS:CYCLE:MODEL`, and the golden's `sp_min` and RAM read trace (0.6.0); openC906's memories as targets, one per memory with its family, and the golden's line trace of the L1 caches, `--cache-trace` (0.7.0); openC906's D-cache on: devices strong order and not cacheable, the result read through the D-cache, its line layout, dirty bits and check, and the golden's MHCR, `--mhcr-trace` (0.8.0) |

## Install

```sh
hfim sim install rtl            # the newest release
hfim sim install rtl@0.9.0      # one version
```

In a campaign repository `hfim setup` installs the version its template
pins. The install clones the release's tag and registers its manifest. In
the docker form it downloads the image the manifest names
(`runtime.docker.prebuilt`, pinned by digest) as `hfim-sim-rtl:<version>`;
`--from-source` builds it instead.

With `HFIM_RUNTIME=native` (a Server account sets it) the install builds the
native form: `install.sh` clones Verilator 5.030 (the release in the image),
builds it into `<prefix>/verilator` and the testbenches with it. With 8 jobs
once Verilator is built: both designs 87 s (0.8.0, one build, load 1 to 3),
PicoRV32 16 s alone (0.4.0), openC906 105 s alone (0.6.0 and 0.7.0);
Verilator itself about 70 s; all local. It needs no root, only git,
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
- `/opt/hfim-rtl/bin/hfim-rtl-rocket4`: the rocket4 testbench (`tb/tb_rocket4.cpp`, 0.9.0).
- `/opt/hfim-rtl/share/rocket4/targets.json`: its 124 targets (x1 to x31 of each core), `SHA256SUMS`, the generated Verilog's `verilog.sha256` and the three licences.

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
clone (`hfim sim install`, a tag clone without submodules) has them. Two
patches (`designs/c906/patches/`) are applied to a scratch copy: the one
Verilator needs, and (0.8.0) the system map's device region (below);
`NOTICE.md` says what each changes.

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

## rocket4

`designs/rocket4/verilog/` is Rocket Chip's own output for
`designs/rocket4/HfimConfigs.scala` (`HfimRocket4Config`: the study's
4-core U54-like system without the TileLink monitors, 256 MiB DRAM),
committed so that building needs only Verilator and a C++ compiler: no JVM,
mill or firtool. `designs/rocket4/generate.sh <workdir>` regenerates it from
the pinned commits (it needs a JDK 17, mill 0.11.1, firtool 1.62.1 and dtc)
and gives the same files, `designs/rocket4/verilog.sha256`, which the build
checks. `designs/rocket4/rocket4.vlt` makes public only what the testbench
touches: the four integer register files (the targets) and, read only, the
write-back stages, the D-cache arrays and pending stores, the hub's trackers,
the DRAM and the MMIO memory.

The design is chosen by the board, not the arch (two designs are riscv64):
`machines.hfim-rtl-rocket4` in the manifest, read by hfim 1.26.0 and newer;
the package needs that core (PROTOCOL.md, Design selection by machine). The
targets are x1 to x31 of each core (`"core"`, `"arch_reg"`); a run ends at
the retirement of `--exit-addr` (Zephyr's `fim_exit`, a `wfi` loop) or the
exit device, a crash is the retirement of `--crash-addr` (`z_fatal_error`)
or a trap before the core has a handler, and `observed` is read coherently
(the D-cache that holds the line Dirty, else the DRAM). `tests/rocket4/`
holds the map test, a one-cycle flip, and zephyr_pi built for rocket4 with
its overlay (`tests/rocket4/zephyr/`).

Measured (0.9.0, native, Xeon Gold 5416S, load 58-65 from other users'
jobs): the rocket4 build 57-63 s of Verilator walltime at 6 jobs, a
4,585,304-byte testbench; the zephyr_pi golden 6,107,119 cycles in 309 s
(19.8k cycles/s; 48.7k at load 2 in the study), 531 MB resident (the DRAM
array and the program's image); with `--checkpoints-out`, 437 s and a
15.3 MB file of 47 checkpoints. Native and docker print the same record.

## Try the testbench

From the directory that holds this checkout (the image is built), the standalone program
of `tests/` sums 32 words and writes the result to the testbench's MMIO word:

```sh
docker run --rm --name rtl_hfim_try -v "$PWD/hfim-sim-rtl/tests:/p:ro" hfim-sim-rtl:0.9.0 \
    /opt/hfim-rtl/bin/hfim-rtl-picorv32 --program /p/sum.hex
docker run --rm --name rtl_hfim_try -v "$PWD/hfim-sim-rtl/tests:/p:ro" hfim-sim-rtl:0.9.0 \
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
    docker run -i --rm --name rtl_hfim_try -v "$PWD/hfim-sim-rtl/tests:/p:ro" hfim-sim-rtl:0.9.0 \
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
docker run --rm --name rtl_hfim_try -v "$PWD/hfim-sim-rtl/tests:/p:ro" hfim-sim-rtl:0.9.0 sh -c '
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
docker run --rm --name rtl_hfim_try -v "$PWD/hfim-sim-rtl/tests:/p:ro" hfim-sim-rtl:0.9.0 \
    /opt/hfim-rtl/bin/hfim-rtl-picorv32 --program /p/sum_riscv32.elf --max-cycles 8510 \
    --init-addr 0x30 --observe 0x2e4:4 --fault memory:0x264:4:4:63:bitflip
```

prints `"observed": {"0x2e4": "ab000000"}` (data[0], 3, became 0x13 before the
loop read it: 155 + 16) and `"before": "0x3", "after": "0x13"`.
`--sp-min` and `--ram-trace` on the golden give the lowest sp from fim_init
on (`section: .stack-live`) and the first and last read of every RAM word.

The caches of openC906, with the D-cache off (MHCR `0x71`, as
`tests/sum_riscv64.elf` and the C906 template before 0.5.0): a data word is
read from the RAM at every load, so a fault in it acts as on QEMU (with the
D-cache on, below, only at its line's next fill). Code is fetched through the I-cache, so a fault in an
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
docker run --rm --name rtl_hfim_try -v "$PWD/hfim-sim-rtl/tests:/p:ro" hfim-sim-rtl:0.9.0 \
    /opt/hfim-rtl/bin/hfim-rtl-c906 --program /p/sum_riscv64.elf --max-cycles 17020 \
    --init-addr 0x80000070 --observe 0x80000250:4 \
    --fault x_cpu_top.x_aq_top_0.x_aq_core.x_aq_ifu_top.x_aq_ifu_icache.x_aq_ifu_icache_data_array.x_aq_spsram_2048x32_0.x_aq_f_spsram_2048x32.ram0.mem[11]:2:1300:bitflip
```

gives `"observed": {"0x80000250": "55020080"}` (sdc) with `"before": "0xb5",
"after": "0xb1"` and the line valid (`cache_line`), where the RAM flip at
1300 is masked; at cycle 1100, before the line is filled, the refill
overwrites it (masked, the golden's state). HFIM draws these faults with
`fault: cache_l1i` and `cache_l1d`, over every line or over the lines the
golden's trace says are valid (`cache_lines`).

## The D-cache on (openC906)

0.8.0 (the manifest's `archs.riscv64.dcache` and `mhcr_trace`; PROTOCOL.md,
D-cache and MHCR). A real C906 boots with MHCR `0x7f` (I-cache, D-cache,
write-allocate, write-back, return stack, branch predictor, BTB: the Sophgo
CV180x FSBL, Bouffalo's BL808 startup and T-Head's own `smart_run` all write
it); the program's start.S decides, the testbench follows. In this RTL the
D-cache is always write-back (MHCR.WB is the constant 1): a store stays in
its line until the line is evicted, so at the end the RAM does not hold the
result. Three things make that run measurable as it is, with no cache clean
in the program:

- the system map: upstream's makes the devices (exit `0x100000`, UART
  `0x10000000`) cacheable; `designs/c906/patches/0002` makes everything
  below `0x80000000` strong order and not cacheable, as an SoC does
  (NOTICE.md). With the D-cache off it changes only the timing of device
  accesses (`tests/sum_riscv64.elf` 1702 to 1699 cycles, the same result);
- `observed` is what a load would read at the end, looked up as the RTL
  does (the 4-way group address bit 12 picks, the hits ORed, an alias
  moved): a byte whose line is valid in the D-cache comes from the line
  (dirty or clean), else from the RAM, also for a run early stop cuts (the
  golden's model at its end). A store still in the store buffer when the
  exit store ends the run (a miss waiting for a fill behind a victim's
  write-back: `tests/c906/evict.c`) is laid on top, with a victim line
  not yet written back, and nothing younger than the exit store
  (`tests/c906/postexit.c`); the record says so in `observed_pending`;
- the golden's `--cache-trace` gives the D-cache's layout (each bit of a line
  in its 256 one-bit RAMs, the dirty bits) and checks it: a clean line
  against the RAM, a dirty one against the core's stores (the store
  buffer's entries as they leave it), every stored byte read back as
  `observed` reads it; and `--mhcr-trace` gives MHCR at fim_init, at the
  end and at each change, and whether DE was on over the window, so HFIM
  says whether a campaign's D-cache is on from the run, not from the
  template.

`tests/c906/` has `sum`, `uart`, `mmult`, `ways` (ten lines of one set, five
in each 4-way group: all 8 ways and two evictions), `evict`, `alias`,
`alias2`, `postexit` and `hang` built with MHCR `0x71` and `0x7f`
(`tests/c906/build.sh <hfim-sdk>`): with both, the result is the expected
one, the UART whole and every check all equal (`ways` with `0x7f`: 512
lines, 505 dirty, 41,004 stored bytes). A flip in the dirty line that holds
`sum`'s `result`, after the store, is an sdc that the RAM never held:

```sh
docker run --rm --name rtl_hfim_try -v "$PWD/hfim-sim-rtl/tests:/p:ro" hfim-sim-rtl:0.9.0 \
    /opt/hfim-rtl/bin/hfim-rtl-c906 --program /p/c906/sum_mhcr7f.elf --max-cycles 20000 \
    --init-addr 0x8000003c --observe 0x80000250:4 \
    --fault 'x_cpu_top.x_aq_top_0.x_aq_core.x_aq_lsu_top.x_aq_dcache_top.x_aq_dcache_data_array_bank0.x_aq_spsram_1024x64.x_aq_f_spsram_1024x64.RAM_DIN_VEC[4].ram_instance.mem[74]:0:1485:bitflip'
```

gives `"observed": {"0x80000250": "8b000000"}` and `"cache_line": {"cache":
"l1d", "set": 9, "way": 0, "line": 72, "byte": 16, "bit": 4, "valid": true,
"tag": "0x80000", "dirty": true}`.

Measured with 0.8.0 (benchmark `tests/c906/mmult`, one testbench run,
`--observe` of `result`, the host at load 7 to 9 of 64 cores): the D-cache
on takes 79,987 cycles against 108,322 off (26% fewer, 98% fewer AXI read
beats), native mean 4.80 s median 4.80 s (5 runs) against mean 6.05 s
median 6.02 s; docker mean 5.61 s median 5.71 s (3 runs) against mean
7.36 s median 7.27 s (alternated runs). Reading `observed` through the cache
costs nothing measurable; `--cache-trace` and `--mhcr-trace` added 0.3 s (one run).

## Layout

| Path | What |
|---|---|
| `manifest.yaml` | what HFIM reads: backends, boards, both forms, the binary, the target list |
| `Dockerfile`, `build.sh` | the image |
| `install.sh` | the native form |
| `designs/picorv32/` | the design, its licence, the target exclusions, the dead targets (`dead.txt`), the GPR names (`arch_regs.txt`) and the testbench's view of the core for Yosys (`tb_env.v`) |
| `designs/c906/` | openC906 (vendored), its file list, the wrapper `c906_top.sv`, the patches, the exclusions, the dead targets, the GPR names (`arch_regs.txt`) and the family of each memory (`memories.txt`) |
| `designs/rocket4/` | rocket4: the generated Verilog (`verilog/`, `verilog.sha256`), its configuration and `generate.sh`, the `.vlt` and the licences (`LICENSE.SiFive`, `LICENSE.Berkeley`, `LICENSE.hardfloat`) |
| `tb/tb_picorv32.cpp`, `tb/tb_c906.cpp`, `tb/tb_rocket4.cpp`, `tb/checkpoint.h` | the testbenches, and their checkpoints |
| `scripts/` | the build both forms share, the target enumeration and the dead-target generation (`dead_elements.sh`) |
| `tests/` | a standalone program for a quick check, `sum_riscv32.elf` and `sum_riscv64.elf` (HFIM's `sum` for PicoRV32 and openC906), `c906/` (sum, uart, mmult and ways with the D-cache off and on, their sources and `build.sh`) and `test_testbench.py`, the testbenches' own checks (`HFIM_SIM_RTL=<prefix> python3 -m pytest tests`) |
