# Testbench contract, protocol 1

`hfim-rtl-<design>` runs one program from reset with at most one fault and
prints one JSON object as the last line of its stdout. HFIM reads it with
`fim/core/rtl_protocol.py`. The manifest's `protocol: 1` names this contract.

## Command line

```text
hfim-rtl-picorv32 --program <elf|hex> [--max-cycles N] [--init-addr A]
                  [--observe ADDR:SIZE]... [--fault TARGET:BIT:CYCLE:MODEL]
hfim-rtl-picorv32 --list-targets <names file>
```

| Option | Meaning |
|---|---|
| `--program` | a 32-bit RISC-V ELF (every PT_LOAD segment in RAM, entry 0x0) or a hex file of 32-bit words |
| `--max-cycles` | the cycle at which the run stops as `timeout` (default 1000000) |
| `--init-addr` | the address whose first instruction fetch is reported as `fim_init_cycle` |
| `--observe` | bytes of RAM read at the end of the run, reported in `observed` |
| `--fault` | `TARGET`: a state element (`reg_pc`, `cpuregs[10]`); `BIT`: inside its width; `CYCLE`: from 0; `MODEL`: `bitflip`, `stuck0`, `stuck1` |

Cycle 0 is the first rising edge with `resetn` high (after 10 reset cycles).
`bitflip` XORs the bit once, right after the rising edge of `CYCLE`. `stuck0`
and `stuck1` force it after every rising edge from `CYCLE` to the end.

## The memory map (PicoRV32)

| Address | What |
|---|---|
| `0x0` to `0x1ffff` | RAM, one cycle of latency (as picorv32's `testbench_ez`) |
| `0x100000` | exit device (sifive_test, what hfim-sdk's `fim_exit()` writes): `0x5555` ends with exit code 0, `(code << 16) \| 0x3333` with `code` |
| `0x10000000`, `0x10000004` | the standalone check's MMIO: the result, then `0xC0FFEE` to end |

Any other access is a bus error: the run ends as `crash`.

## The result line

```json
{"protocol": 1, "status": "completed", "crash_reason": null, "exit_code": 0,
 "cycles": 851, "max_cycles": 8510, "fim_init_cycle": 63, "mmio_result": null,
 "observed": {"0x2e4": "9b000000"},
 "fault": {"target": "cpuregs[14]", "bit": 4, "cycle": 300, "model": "bitflip",
           "width": 32, "applied": true, "before": "0x24", "after": "0x34", "reapplied": 0}}
```

| Field | Meaning |
|---|---|
| `status` | `completed` (exit device or end marker), `timeout` (`max_cycles` reached), `crash` (core `trap`, or a bus error) |
| `crash_reason` | `trap`, `bus error fetch\|load\|store at 0x..`, or the exit device's unknown value |
| `exit_code` | the code written to the exit device |
| `cycles` | the cycle the run ended on |
| `fault.applied` | false when the run ended before `CYCLE` |
| `fault.before`, `fault.after` | the target read before the write and after it, at the first application |
| `fault.reapplied` | stuck-at: the later edges where the bit had to be forced again |

The testbench exits with 2, and prints no JSON, on a bad option, an unknown
target or a bit outside its width.
