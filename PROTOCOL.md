# Testbench contract, protocol 1

`hfim-rtl-<design>` runs one program from reset with at most one fault and
prints one JSON object as the last line of its stdout. HFIM reads it with
`fim/core/rtl_protocol.py`. The manifest's `protocol: 1` names this contract.
With `--batch` (0.3.0, the manifest's `batch: true`) one process runs fault
after fault and prints one such object per fault (see [Batch mode](#batch-mode)).

## Command line

```text
hfim-rtl-picorv32 --program <elf|hex|-> [--max-cycles N] [--init-addr A]
                  [--observe ADDR:SIZE]... [--fault TARGET:BIT:CYCLE:MODEL]
                  [--read-trace]
hfim-rtl-picorv32 --batch --program <elf|hex|-> [--max-cycles N] [--init-addr A]
                  [--observe ADDR:SIZE]... [--read-trace]
hfim-rtl-picorv32 --list-targets <names file>
```

| Option | Meaning |
|---|---|
| `--program` | a 32-bit RISC-V ELF (every PT_LOAD segment in RAM, entry 0x0) or a hex file of 32-bit words; `-` reads it from stdin: a line with its size in bytes (decimal), then the bytes |
| `--max-cycles` | the cycle at which the run stops as `timeout` (default 1000000) |
| `--init-addr` | the address whose first instruction fetch is reported as `fim_init_cycle` |
| `--observe` | bytes of RAM read at the end of the run, reported in `observed` |
| `--fault` | `TARGET`: a state element (`reg_pc`, `cpuregs[10]`); `BIT`: inside its width; `CYCLE`: from 0; `MODEL`: `bitflip`, `stuck0`, `stuck1` |
| `--batch` | the faults come on stdin, one per line (no `--fault`) |
| `--read-trace` | add `read_trace` to the result: the targets the run never reads (0.3.0, the manifest's `read_trace: true`) |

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

`read_trace` (only with `--read-trace`; a core that does not ask never sees
it, and one that reads protocol 1 ignores a field it does not know):

```json
"read_trace": {"elements": ["cpuregs", "count_cycle", "count_instr"],
               "never_read": ["cpuregs[1]", "cpuregs[3]", "count_cycle", "count_instr"]}
```

`elements` are the state elements whose every read the testbench sees, and
`never_read` the targets among them this run never read; a target outside
`elements` is not judged. Until a fault's element is read (its value reaches
another element: a counter's own increment does not), a faulty run is the
fault-free one, so on the golden run every fault on a `never_read` target
is masked, at any cycle, for every fault model. A register-file word counts
as read when its index is ever in `decoded_rs1` or `decoded_rs2` (the read
ports, read combinationally whatever the instruction); `count_cycle` and
`count_instr` when `cpu_state` is `cpu_state_ld_rs1` with `instr_rdcycle[h]`
(`instr_rdinstr[h]`) set, the only place picorv32 reads them. Both are
sampled at every cycle, reset included, so a read is never missed (some
counted reads are not used).

## The target list

`share/picorv32/targets.json`, under the form's root, is what `--list-targets`
prints, minus `designs/picorv32/exclude.txt`:

```json
{"name": "reg_pc", "width": 32, "kind": "flop"}
{"name": "irq_mask", "width": 32, "kind": "flop", "dead": "param"}
```

`kind` is `flop` or `memory_word`. `"dead": "param"` (0.3.0) marks a target
no output the testbench reads depends on, with this build's parameters and
port ties (`designs/picorv32/dead.txt`, from Yosys); `"dead_bits": [..]`
would name the dead bits of a target only partly dead (none in this build).
A core that does not know these keys reads the list as before.

The testbench exits with 2, and prints no JSON, on a bad option, an unknown
target or a bit outside its width (in batch mode a bad fault line is an
error line instead).

## Batch mode

```text
hfim-rtl-picorv32 --batch --program - --max-cycles 8510 --init-addr 0x64 --observe 0x2e4:4
```

stdin, with `--program -`: the program first (its size in bytes on a line,
then the bytes), then one fault per line, `TARGET:BIT:CYCLE:MODEL` as the
value of `--fault`. With `--program <file>` stdin holds the fault lines
only. The program and the options on the command line hold for every fault.

For each line the testbench builds a new model (a new `VerilatedContext` and
`Vpicorv32`, the RAM loaded again), runs the program from reset with that
fault and prints one result line, then flushes stdout. PicoRV32 resets
neither its register file nor many of its flops, so no state is carried from
one fault to the next: the line is byte for byte the one the same command
line with `--fault` prints. The process exits with 0 at the end of stdin.

A line the testbench cannot run (not `TARGET:BIT:CYCLE:MODEL`, an unknown
target, a bit outside its width) is answered by an error line, and the next
line is read:

```json
{"protocol": 1, "error": "no state element nope", "line": "nope:1:3:bitflip"}
```

A record has `status`, an error line has `error` and no `status`. A bad
option or program is still an exit with 2 before the first line.

In the docker form the client runs `docker run -i` and writes the program and
the fault lines to the container's stdin: no file of the client is mounted.
