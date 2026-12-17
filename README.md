# hfim-sim-rtl

HFIM's RTL simulator package: a CPU design verilated with Verilator and HFIM's
testbench, which injects one fault into a state element of the design (a
flip-flop or a register-file word) at a clock cycle. It is the package of
HFIM's [RTL backend](https://github.com/HI-REST/hfim/blob/main/docs/backends/rtl.md).

| | |
|---|---|
| Design | [PicoRV32](https://github.com/YosysHQ/picorv32) at `ef203c2b0a3fb793280f5114941416c425c5b461`, default parameters (RV32I), `designs/picorv32/picorv32.v` (ISC) |
| Verilator | 5.030, image `verilator/verilator@sha256:f95cdc070ef5de2f6b0feb913dc4b708a140baa8b582cbc2654f2251938d2a1f` |
| Form | docker only: image `hfim-sim-rtl:<version>` |
| Testbench contract | protocol 1, [PROTOCOL.md](PROTOCOL.md) |

## Install

From the directory that holds this checkout:

```sh
hfim sim install rtl --path hfim-sim-rtl
```

It runs `build.sh` (a `docker build`, about one minute) and registers the
manifest. To build the image alone, run `./build.sh` here.

## What the image holds

- `/opt/hfim-rtl/bin/hfim-rtl-picorv32`: the testbench (`tb/tb_picorv32.cpp`) linked with the verilated core.
- `/opt/hfim-rtl/share/picorv32/targets.json`: the fault targets, and `SHA256SUMS` with its hash and the design's.

The targets are the variables the design assigns with a non-blocking assignment, from
Verilator's own AST (`scripts/state_elements.py`), minus the simulation-only registers in
`designs/picorv32/exclude.txt`, with their widths read through VPI (`--list-targets`).

## Try the testbench

From the directory that holds this checkout (the image is built), the standalone program
of `tests/` sums 32 words and writes the result to the testbench's MMIO word:

```sh
docker run --rm --name rtl_hfim_try -v "$PWD/hfim-sim-rtl/tests:/p:ro" hfim-sim-rtl:0.1.0 \
    /opt/hfim-rtl/bin/hfim-rtl-picorv32 --program /p/sum.hex
docker run --rm --name rtl_hfim_try -v "$PWD/hfim-sim-rtl/tests:/p:ro" hfim-sim-rtl:0.1.0 \
    /opt/hfim-rtl/bin/hfim-rtl-picorv32 --program /p/sum.hex --max-cycles 7410 --fault 'cpuregs[10]:4:300:bitflip'
```

The first prints `"status": "completed"`, `"cycles": 741`, `"mmio_result": "0x9b"`; the
second, the same run with bit 4 of the accumulator flipped, `"mmio_result": "0x8b"` and the
register's value before and after the write.

## Layout

| Path | What |
|---|---|
| `manifest.yaml` | what HFIM reads: backends, boards, the image, the binary, the target list |
| `Dockerfile`, `build.sh` | the image |
| `designs/picorv32/` | the design, its licence and the target exclusions |
| `tb/tb_picorv32.cpp` | the testbench |
| `scripts/` | the target enumeration |
| `tests/` | a standalone program for a quick check |
