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
| Testbench contract | protocol 1, [PROTOCOL.md](PROTOCOL.md); `--batch` runs many faults in one process |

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

## Try the testbench

From the directory that holds this checkout (the image is built), the standalone program
of `tests/` sums 32 words and writes the result to the testbench's MMIO word:

```sh
docker run --rm --name rtl_hfim_try -v "$PWD/hfim-sim-rtl/tests:/p:ro" hfim-sim-rtl:0.3.0 \
    /opt/hfim-rtl/bin/hfim-rtl-picorv32 --program /p/sum.hex
docker run --rm --name rtl_hfim_try -v "$PWD/hfim-sim-rtl/tests:/p:ro" hfim-sim-rtl:0.3.0 \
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
    docker run -i --rm --name rtl_hfim_try -v "$PWD/hfim-sim-rtl/tests:/p:ro" hfim-sim-rtl:0.3.0 \
    /opt/hfim-rtl/bin/hfim-rtl-picorv32 --batch --program /p/sum.hex --max-cycles 7410
```

## Layout

| Path | What |
|---|---|
| `manifest.yaml` | what HFIM reads: backends, boards, both forms, the binary, the target list |
| `Dockerfile`, `build.sh` | the image |
| `install.sh` | the native form |
| `designs/picorv32/` | the design, its licence and the target exclusions |
| `tb/tb_picorv32.cpp` | the testbench |
| `scripts/` | the build both forms share, and the target enumeration |
| `tests/` | a standalone program for a quick check |
