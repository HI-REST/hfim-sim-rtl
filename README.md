# hfim-sim-rtl

HFIM's RTL simulator package: a CPU design verilated with Verilator and HFIM's
testbench, which injects one fault into a state element of the design (a
flip-flop or a register-file word) at a clock cycle. It is the package of
HFIM's [RTL backend](https://github.com/HI-REST/hfim/blob/main/docs/backends/rtl.md).

| | |
|---|---|
| Design | [PicoRV32](https://github.com/YosysHQ/picorv32) at `ef203c2b0a3fb793280f5114941416c425c5b461`, default parameters (RV32I), `designs/picorv32/picorv32.v` (ISC) |
| Verilator | 5.030, image `verilator/verilator@sha256:f95cdc070ef5de2f6b0feb913dc4b708a140baa8b582cbc2654f2251938d2a1f` |
| Forms | docker: image `hfim-sim-rtl:<version>`; native: Verilator built from source and the testbench, under `$HFIM_SIM_RTL` |
| Testbench contract | protocol 1, [PROTOCOL.md](PROTOCOL.md); `--batch` runs many faults in one process; `--checkpoints` starts a fault from the golden's checkpoints (0.4.0) |

## Install

From the directory that holds this checkout:

```sh
hfim sim install rtl --path hfim-sim-rtl
```

It runs `build.sh` (a `docker build`, about one minute) and registers the
manifest. To build the image alone, run `./build.sh` here.

With `HFIM_RUNTIME=native` (a Server account sets it) the same command builds
the native form instead: `install.sh` clones Verilator 5.030 (the release in
the image), builds it into `<prefix>/verilator` and the testbench with it,
about one minute on many cores. It needs no root, only git, g++, make,
autoconf, flex, bison, perl and python3. `hfim` chooses the prefix
(`$HFIM_HOME/sim/hfim-sim-rtl/<version>`, or the server's simulator root) and
writes it into the registered manifest. By hand:

```sh
HFIM_SIM_RTL=$HOME/hfim-sim-rtl-native ./install.sh
```

Both forms build with `scripts/build_design.sh`, so the native install holds the
same files as the image under its prefix, and the same `targets.json`.

## What the image holds

The native form has the same files under its prefix instead of `/opt/hfim-rtl`.

- `/opt/hfim-rtl/bin/hfim-rtl-picorv32`: the testbench (`tb/tb_picorv32.cpp`) linked with the verilated core.
- `/opt/hfim-rtl/share/picorv32/targets.json`: the fault targets, and `SHA256SUMS` with its hash and the design's.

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
and instruction counters) depends on the program: the testbench reports them
on the golden run with `--read-trace` (PROTOCOL.md) and HFIM records them
with the campaign.

## Try the testbench

From the directory that holds this checkout (the image is built), the standalone program
of `tests/` sums 32 words and writes the result to the testbench's MMIO word:

```sh
docker run --rm --name rtl_hfim_try -v "$PWD/hfim-sim-rtl/tests:/p:ro" hfim-sim-rtl:0.4.0 \
    /opt/hfim-rtl/bin/hfim-rtl-picorv32 --program /p/sum.hex
docker run --rm --name rtl_hfim_try -v "$PWD/hfim-sim-rtl/tests:/p:ro" hfim-sim-rtl:0.4.0 \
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
    docker run -i --rm --name rtl_hfim_try -v "$PWD/hfim-sim-rtl/tests:/p:ro" hfim-sim-rtl:0.4.0 \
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
docker run --rm --name rtl_hfim_try -v "$PWD/hfim-sim-rtl/tests:/p:ro" hfim-sim-rtl:0.4.0 sh -c '
    b=/opt/hfim-rtl/bin/hfim-rtl-picorv32
    $b --program /p/sum.hex --checkpoints-out /tmp/ck > /dev/null
    $b --program /p/sum.hex --max-cycles 7410 --fault "decoded_imm:7:300:bitflip" \
       --checkpoints /tmp/ck --early-stop 16'
```

The container format and the memory serializers are in `tb/checkpoint.h`,
which knows nothing of PicoRV32.

## Layout

| Path | What |
|---|---|
| `manifest.yaml` | what HFIM reads: backends, boards, both forms, the binary, the target list |
| `Dockerfile`, `build.sh` | the image |
| `install.sh` | the native form |
| `designs/picorv32/` | the design, its licence, the target exclusions, the dead targets (`dead.txt`) and the testbench's view of the core for Yosys (`tb_env.v`) |
| `tb/tb_picorv32.cpp`, `tb/checkpoint.h` | the testbench, and its checkpoints |
| `scripts/` | the build both forms share, the target enumeration and the dead-target generation (`dead_elements.sh`) |
| `tests/` | a standalone program for a quick check |
