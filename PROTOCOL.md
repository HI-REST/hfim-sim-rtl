# Testbench contract, protocol 1

`hfim-rtl-<design>` runs one program from reset with at most one fault and
prints one JSON object as the last line of its stdout. The package has three
designs, each a testbench of its own with this contract: `hfim-rtl-picorv32`
(the manifest's `archs.riscv32`), `hfim-rtl-c906` (`archs.riscv64`, 0.4.0;
[openC906](#openc906)) and, 0.9.0, `hfim-rtl-rocket4` (`machines.hfim-rtl-rocket4`,
four Rocket cores; [rocket4](#rocket4)). HFIM runs the one its campaign's
board names when the board is a key of the manifest's `machines` (0.9.0,
[Design selection](#design-selection-by-machine)), else the one its `arch`
names (riscv32 when it names none), and the campaign's board must be that
arch's `machine`. HFIM reads it with
`fim/core/rtl_protocol.py`. The manifest's `protocol: 1` names this contract.
With `--batch` (0.3.0, the manifest's `batch: true`) one process runs fault
after fault and prints one such object per fault (see [Batch mode](#batch-mode)).
With checkpoints (0.4.0, the manifest's `checkpoints: true`) a fault run
starts from the golden's state at a cycle before the fault, and a bit flip
can stop early (see [Checkpoints](#checkpoints)). 0.5.0 adds
`fault.state_equal_at_end` to every fault run's record (see
[State at the end](#state-at-the-end)) and the openC906 read trace. 0.6.0
adds faults in the testbench's RAM and the golden's `sp_min` and RAM read
trace (see [Memory faults](#memory-faults)). 0.7.0 makes openC906's
memories (its caches, BHT, JTLB) targets, one per memory, a fault naming a
word, and adds the golden's line trace of its L1 caches (see
[Caches](#caches-openc906)). 0.8.0 (openC906 only, the manifest's
`archs.riscv64.dcache: true` and `archs.riscv64.mhcr_trace: true`) maps the
devices strongly ordered and not cacheable ([openC906](#openc906)), reads
`observed` through the D-cache, gives the D-cache's line layout, dirty bits
and check and the `cache_line` of a D-cache fault, and adds the golden's
MHCR trace ([D-cache and MHCR](#d-cache-and-mhcr-openc906)); every PicoRV32
record is the one 0.7.0 prints, byte for byte. 0.9.0 adds the design
`rocket4` and its fields, still protocol 1 ([Why protocol 1](#why-protocol-1));
every PicoRV32 and openC906 record is the one 0.8.0 prints, byte for byte.

## Command line

```text
hfim-rtl-picorv32 --program <elf|hex|-> [--max-cycles N] [--init-addr A]
                  [--observe ADDR:SIZE]... [--fault TARGET:BIT:CYCLE:MODEL]
                  [--fault memory:ADDR:SIZE:BITS:CYCLE:MODEL] [--sp-min] [--ram-trace]
                  [--read-trace] [--checkpoints-out <file|-> [--checkpoint-count N]]
                  [--checkpoints <file|-> [--early-stop M]]
hfim-rtl-picorv32 --batch --program <elf|hex|-> [--max-cycles N] [--init-addr A]
                  [--observe ADDR:SIZE]... [--read-trace]
                  [--checkpoints <file|-> [--early-stop M]]
hfim-rtl-picorv32 --list-targets <names file>
```

| Option | Meaning |
|---|---|
| `--program` | a 32-bit RISC-V ELF (every PT_LOAD segment in RAM, entry 0x0) or a hex file of 32-bit words; `-` reads it from stdin: a line with its size in bytes (decimal), then the bytes |
| `--max-cycles` | the cycle at which the run stops as `timeout` (default 1000000) |
| `--init-addr` | the address whose first instruction fetch is reported as `fim_init_cycle` |
| `--observe` | bytes of RAM read at the end of the run, reported in `observed` (openC906, 0.8.0: as a load of the core reads them, through the D-cache) |
| `--fault` | `TARGET`: a state element (`reg_pc`, `cpuregs[10]`) or, 0.7.0, a word of a memory target (`<memory>[INDEX]`, INDEX from 0 to its depth - 1); `BIT`: inside its width; `CYCLE`: from 0; `MODEL`: `bitflip`, `stuck0`, `stuck1` |
| `--fault memory:..` | 0.6.0: a fault in the RAM ([Memory faults](#memory-faults)) |
| `--sp-min`, `--ram-trace` | 0.6.0, a run without a fault: the lowest sp and the RAM words read ([Memory faults](#memory-faults)) |
| `--cache-trace` | 0.7.0, openC906, a run without a fault: each L1 cache line's valid bit and tag over the run ([Caches](#caches-openc906)) |
| `--mhcr-trace` | 0.8.0, openC906, a run without a fault: the MHCR the core runs with, at fim_init, at the end and at every change ([D-cache and MHCR](#d-cache-and-mhcr-openc906)) |
| `--batch` | the faults come on stdin, one per line (no `--fault`) |
| `--read-trace` | add `read_trace` to the result: the targets the run never reads (0.3.0, the manifest's `read_trace: true`) |
| `--checkpoints-out` | a run without a fault (the golden) writes its checkpoints there; `-` frames them on stdout (0.4.0) |
| `--checkpoint-count` | the most checkpoints `--checkpoints-out` keeps (default 64) |
| `--checkpoints` | a fault run starts from the golden's checkpoints in that file; `-` reads them from stdin, after the program (0.4.0) |
| `--early-stop` | with `--checkpoints`: the checkpoints after a bit flip at which its state is compared with the golden's (default 0: none) |

Cycle 0 is the first rising edge with `resetn` high (after 10 reset cycles).
`bitflip` XORs the bit once, right after the rising edge of `CYCLE`. `stuck0`
and `stuck1` force it after every rising edge from `CYCLE` to the end.

## The memory map (PicoRV32)

The openC906 map is in [openC906](#openc906).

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
| `fault.state_equal_at_end` | 0.5.0, the fault's last key: whether the run's state at its end is the golden's at the golden's end ([State at the end](#state-at-the-end)); `fault` is null without a fault |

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

## State at the end

0.5.0. In every record of a run with a fault (`--fault`, or a line in
batch mode) the `fault` object ends with one more key; a run without a
fault (the golden) has `"fault": null`, so it has none. A core that reads
protocol 1 ignores it, and the record outside `fault` is unchanged (a
fault-free comparison of the record with the golden's, `fault` set aside,
still holds):

```json
"fault": {..., "reapplied": 0, "state_equal_at_end": false}
```

(openC906: after `fault.instret`; a fault that never landed:
`{..., "applied": false, "state_equal_at_end": true}`.)

It is `true` when the run ended as the golden did (the same `status`,
`crash_reason`, `exit_code` and `cycles`) and its whole state then is the
golden's then, byte for byte: the model's, as Verilator's `--savable`
serializes it (every variable of the verilated design: flip-flops,
register files, the inputs the testbench drives, Verilator's own internal
state), and the testbench's, as a checkpoint encodes it (PicoRV32: the RAM,
the first fetch of `--init-addr` and the MMIO result; openC906: the RAM,
the AXI slave's queues, the counters and the UART). Otherwise it is
`false`. A masked fault with `false` left a difference in the state (a
latent fault: a register the program never reads again, a flag no later
instruction looks at); with `true` nothing of it is left. It is a
measurement on top of the record: every other field is the one 0.4.1
prints, byte for byte (apart from openC906's `fault.instret`, below).

The golden's end comes from the checkpoint file when the run has
`--checkpoints` and that golden ended before this run's `--max-cycles`
(the file holds the model's state at the end, 0.5.0). Otherwise (no
`--checkpoints`, or a golden that ran past this run's last cycle) the
testbench runs the fault-free program with the same options once, on a
model of its own, before the fault's: once per process in batch mode, once
more per run with `--fault`.

A run that early stop cut (`checkpoint.cut` not null) is the golden from
the cut on, so its state at the end is the golden's: `true` by
construction, with no comparison. On openC906 a cut with `unread`
registers (set to the golden's values because the golden never reads
them again) is `true` only when the golden writes each of them at or after
the cut (its data, as everything else is the golden's); a register the
golden never writes again keeps the fault's value to the end, so the run
to the end ends `false`, and the cut run reports what it would have.

## Memory faults

0.6.0, the manifest's `memory_faults: true`. A core that does not read the
key never sends one, and every record of a register fault is the one 0.5.0
prints, byte for byte. The RAM is the testbench's (PicoRV32: 128 KiB at
`0x0`; openC906: 64 MiB at `0x80000000`), not the design's: a memory fault is
a fault in the memory chip, `fault: memory` of QEMU and gem5, with the same
address, access size and bits (hfim's `docs/manual/fault-targets/memory.md`).

**The fault.** `--fault` (or a batch line) takes a second form, six fields:

```text
memory:ADDR:SIZE:BITS:CYCLE:MODEL        e.g.  memory:0x80001008:8:3,17:1200:bitflip
```

| Field | Meaning |
|---|---|
| `memory` | the literal word: a memory fault (a state element's line has four fields) |
| `ADDR` | the address of the access, `0x` hex or decimal; aligned to `SIZE` |
| `SIZE` | the access, 1, 2, 4 or 8 bytes, inside the RAM |
| `BITS` | the bits changed, comma separated, each in `0` to `8*SIZE-1` and named once (one bit: `5`; `bit_width` 4: four bits) |
| `CYCLE`, `MODEL` | as a state element's: `bitflip`, `stuck0`, `stuck1` |

The access is little-endian: bit 0 is the low bit of the byte at `ADDR`,
bit 8 the low bit of the byte at `ADDR+1`.

**When.** At `CYCLE` the testbench reads the `SIZE` bytes, applies the model
to each named bit (XOR, clear, set), writes them back and reads them again.
It does so after the rising edge of `CYCLE` and after the RAM writes that
edge makes (a store the bus completes at `CYCLE` is in `before`), before the
slave answers any later read: a read the slave answers at cycle `c` sees
the fault exactly when `c > CYCLE` (PicoRV32: the bus request sampled before
the edge of `c`; openC906: the R beat whose handshake is the edge of `c`,
its data driven after the edge of `c-1`). A bit flip is written once.

**Stuck-at holds to the end.** `stuck0` and `stuck1` are written at `CYCLE`,
and again after every later write the bus makes into the RAM that covers
any byte of the access (PicoRV32: a store whose `wstrb` holds one of those
bytes; openC906: a W beat whose `wstrb` does): right after that write, before
anything reads it, the named bits are forced to the stuck value. A write
that covers only bytes of the access without a named bit, or writes the
stuck value itself, leaves them as they are. No read, at any cycle after
`CYCLE`, returns another value of a named bit, and the RAM at the end (the
`observed` bytes, `state_equal_at_end`) holds it. `reapplied` counts the
writes after which a named bit had to be forced again.

**The record.** `fault` is, for a memory fault:

```json
"fault": {"target": "memory", "address": "0x2e4", "size": 4, "bits": [3],
          "cycle": 300, "model": "bitflip", "width": 32, "applied": true,
          "before": "0x9b", "after": "0x93", "reapplied": 0,
          "state_equal_at_end": false}
```

`address` is `ADDR` in hex, `width` is `8*SIZE`, `bits` the named bits in
the order given, `before` and `after` the access's value (little-endian, hex
without leading zeros, as a state element's) read before the write and
after it, at `CYCLE`; `reapplied` (stuck-at) as above. openC906 adds
`"instret"` after `reapplied`, as for a state element. A fault that never
landed (the run ended before `CYCLE`) is `{"target": "memory", "address":
.., "size": .., "bits": .., "cycle": .., "model": .., "width": ..,
"applied": false, "state_equal_at_end": true}`. HFIM checks `after` against
the model applied to `before` with the mask of `bits`, as for a register:
any other value is an infrastructure failure.

**Errors.** A line that is not one of the two forms (a line whose first
field is `memory` and that has not six fields:
`a memory fault is memory:ADDR:SIZE:BITS:CYCLE:MODEL, got ..`), a size not 1, 2, 4 or
8, an address not aligned to its size or whose access is not inside the
RAM, a bit outside the access or named twice: in batch mode an error line
(`{"protocol": 1, "error": "memory fault 0x20000:4 is outside the RAM 0x0-0x1ffff", "line": ".."}`)
and the next line is read; with `--fault`, exit 2.

**Checkpoints and early stop.** A memory fault starts from the last
checkpoint at or before `CYCLE`, as any fault, and the fault is written on
the restored RAM. A memory bit flip compares with the golden at the next
`--early-stop` checkpoints: the RAM is part of the state compared (PicoRV32:
the whole RAM; openC906: its words that differ from the program, the
faulty one among them, also in a page the program never wrote), so a flip
the program has not overwritten is never a cut, and one it has
overwritten is cut at the next checkpoint where the rest of the state is
the golden's. A stuck-at is never compared (it goes on writing).

**Golden outputs for memory campaigns.** Two options of a run without a
fault and without `--checkpoints` (usage error otherwise; they go with
`--checkpoints-out` and `--read-trace`) add fields to its record, after
`read_trace`:

- `--sp-min`: `"sp_min": "0x1ff40"`, the lowest value of `x2` (sp) at the
  end of any cycle from `fim_init_cycle` (the cycle of the first fetch,
  PicoRV32, or retire, openC906, of `--init-addr`) to the run's end, read
  through the register file (PicoRV32 `cpuregs[2]`, openC906
  `x_aq_idu_id_gpr_gated_reg_2.reg_dout`); from cycle 0 without
  `--init-addr`; `null` when `--init-addr` is given and never reached. For
  `section: .stack-live` (the window `sp_min` to `__stack_top`).
- `--ram-trace`: `"ram_trace": {"word": 4, "reads": [[0, 0, 840], [4, 1, 838], ..]}`,
  for each RAM word the slave ever read, in address order, `[address,
  first, last]`: the word's address (an integer) and the first and the last
  cycle a read of it was answered, in the sense above (a fault at `N`
  reaches no read of the word when `last <= N`). Words are 4 bytes on
  PicoRV32 (a bus read is one word) and 8 bytes on openC906 (a beat drives
  a 16-byte line: both its words count as read, whatever lanes the core
  takes). The `--observe` bytes are read at the end: their words count as
  read at the run's last cycle. A word not listed is never read: a fault in
  it is masked at any cycle (its RAM differs at the end, so
  `state_equal_at_end` is false). Instruction fetches are reads. For the
  optional never-read pruning of a memory campaign (off by default).

**Caches (openC906).** What reaches the RAM depends on the MHCR the
program writes (a fault in the caches themselves is in
[Caches](#caches-openc906)). With the D-cache off (MHCR `0x71`, the C906
template before 0.5.0) data loads and stores go to the RAM, so a fault in a
data word acts at the next load of it, as on QEMU. With it on (0.8.0,
[D-cache and MHCR](#d-cache-and-mhcr-openc906)) a load that hits a valid line
reads the line, so a fault in a data word acts only when its line is next
filled from the RAM, and a store stays in its line (write-back) until the
line is evicted: the RAM word under a dirty line is stale, a fault there is
overwritten by the write-back or never read, and `observed` reads the
line. Instruction
fetches go through the I-cache: a fault in code acts only when its line is
next filled from the RAM (a read in `ram_trace`), so a fault in a loop the
I-cache already holds can be masked where QEMU, which models no cache,
executes the faulty instruction. PicoRV32 has no cache: every fetch reads
the RAM. Measured on `tests/sum_riscv64.elf`: a flip in the loop's
`c.addw` (`memory:0x80000058:2:2:CYCLE:bitflip`) is an sdc at cycle 1100,
before the loop's line is filled (cycle 1132 in `ram_trace`), and masked at
1300 and 1600; a flip of `data[22]` (`memory:0x80000228:4:4:1505:bitflip`),
after the first read of its line (1499) and before the load of that word,
is an sdc: the line is read from the RAM again at every load.

## The target list

`share/picorv32/targets.json`, under the form's root, is what `--list-targets`
prints, minus `designs/picorv32/exclude.txt`:

```json
{"name": "reg_pc", "width": 32, "kind": "flop"}
{"name": "irq_mask", "width": 32, "kind": "flop", "dead": "param"}
{"name": "cpuregs[10]", "width": 32, "kind": "flop", "arch_reg": "x10"}
```

The fields are `name`, `width`, `kind`, `depth`, `family`, `arch_reg`,
`dead` and `dead_bits`. `kind` is `flop` for a flip-flop or a register-file
word (PicoRV32's `cpuregs[N]`, which 0.5.0 listed as `memory_word`), and,
0.7.0, `memory` for a whole memory of the design (an unpacked array an
always block writes with `<=`; openC906's only): `width` is a word's,
`depth` its words (indexed 0 to depth - 1), and `family` what it holds,
from the hand-written `designs/c906/memories.txt` (first regular
expression of the whole name that matches; `cache_l1i` and `cache_l1d` the
data arrays of the L1 caches, `cache_tag` their tags, valid, dirty and
replacement bits, `branch_pred` the BHT, `tlb` the JTLB, `array` a register
array):

```json
{"name": "x_cpu_top.x_aq_top_0.x_aq_core.x_aq_ifu_top.x_aq_ifu_icache.x_aq_ifu_icache_data_array.x_aq_spsram_2048x32_0.x_aq_f_spsram_2048x32.ram0.mem", "width": 8, "kind": "memory", "depth": 2048, "family": "cache_l1i"}
```

A fault in a memory names one word, `<name>[INDEX]:BIT:CYCLE:MODEL`, and is
written and read back as a flip-flop's. The flip-flops, their order and
their widths are those of 0.5.0. `"arch_reg": "xN"` (0.6.0 on PicoRV32, as
openC906) names the integer register a target is
(`designs/picorv32/arch_regs.txt`: `cpuregs[N]` is `xN`, x1 to x31). `"dead": "param"` (0.3.0) marks a target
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

A line the testbench cannot run (not `TARGET:BIT:CYCLE:MODEL` or a memory
fault, an unknown target, a bit outside its width, a memory fault outside
the RAM) is answered by an error line, and the next
line is read:

```json
{"protocol": 1, "error": "no state element nope", "line": "nope:1:3:bitflip"}
```

A record has `status`, an error line has `error` and no `status`. A bad
option or program is still an exit with 2 before the first line.

In the docker form the client runs `docker run -i` and writes the program and
the fault lines to the container's stdin: no file of the client is mounted.

## Checkpoints

0.4.0, the manifest's `checkpoints: true`. A core that does not read the
key never passes these options, and a run without them is the run of 0.3.0,
record for record (the model is built with Verilator's `--savable`, which
adds the save and restore functions and changes nothing it computes).

**The golden.** `--checkpoints-out FILE` on a run without `--fault` takes a
checkpoint at the start of every cycle `c` that is a multiple of the
interval `K`: the state from which the loop runs cycle `c` (before its
falling edge). The interval starts at 1 and doubles, dropping every other
checkpoint, whenever there would be more than `--checkpoint-count` (64), so
a run of any length keeps between half that many and that many, evenly
spaced: on `sum` (851 cycles) `K` is 16 and there are 54, cycles 0 to 848.
A checkpoint is the whole state the rest of the run depends on:

- the model's, as Verilator's `--savable` serializes it: every variable of
  the verilated design (flip-flops, register file, inputs the testbench
  drives, Verilator's own internal state);
- the testbench's own: the RAM (the memory model, kept as the words that
  differ from the RAM at reset), the cycle of the first fetch of
  `--init-addr` and the MMIO result word. The cycle counter is the
  checkpoint's cycle; the exit device and the end marker end the run, so a
  run that goes on has written neither;
- the hash of both (64-bit, over the model's bytes, the testbench's fields
  and the whole RAM).

The file also holds how the run ended (status, crash reason, exit code,
cycle, the testbench's state then and, 0.5.0, the model's, for
state_equal_at_end), the hash of the testbench binary
and a hash of the program and the `--init-addr` and `--observe` options.
Its layout is in `tb/checkpoint.h`. With `-` the testbench prints, before
the result line, a line `hfim-checkpoints <size>`, the file's bytes and a
newline; HFIM splits them off. The result line is the one the same run
without `--checkpoints-out` prints.

**A fault run.** With `--checkpoints FILE` the testbench restores the last
checkpoint at or before the fault's cycle (model, RAM, fields) and runs
from there instead of from reset: up to that cycle a faulty run is the
golden. With `--early-stop M`, a bit flip then compares its state with the
golden's at each of the next `M` checkpoints after its cycle: the model's
state byte for byte, then (when it is equal) the testbench's fields and the
whole RAM, and the hash of the whole, which must be the checkpoint's. A
hash alone never makes a fault masked. At the
first one that is equal the rest of the run is the golden's, so the
testbench stops there and reports the golden's end: `status`,
`crash_reason`, `exit_code`, `cycles`, `fim_init_cycle`, `mmio_result` and
`observed` are the golden's, `fault` is this run's (written before the
checkpoint). That is the record the run to the end gives. A fault still
different after `M` checkpoints (latent) runs to the end as without
`--early-stop`, and so does every stuck-at: it goes on forcing its bit, so
a state equal to the golden's at one cycle says nothing of the next. No
comparison is made when the golden ended at or after this run's
`--max-cycles`. A state that differs only in a variable that no longer
matters is not equal: the comparison can miss a cut, never make a wrong one.

The record gets one more field (a core that reads protocol 1 ignores it):

```json
"checkpoint": {"restored": 288, "compared": 1, "cut": 304}
```

`restored` is the checkpoint the run started from (null: from reset),
`compared` the checkpoints compared, `cut` the cycle it stopped at (null:
it ran to the end).

`--checkpoints -` reads the file from stdin as `--program -` reads the
program, after it: a line with its size in bytes, then the bytes. In batch
mode it is read once, before the fault lines, and every fault starts from
it. In the docker form the client sends both on `docker run -i`'s stdin
(`--program - --checkpoints -`), so nothing is mounted. A file of another
build of the testbench, of another program or other `--init-addr` and
`--observe` options, or a damaged one is a usage error (exit 2, before any
fault). `--checkpoints-out` with `--fault` or `--batch`, `--checkpoints`
with `--read-trace`, and `--early-stop` without `--checkpoints` are too.

Nothing in the checkpoint container is PicoRV32's: another design's
testbench serializes its own model the same way and encodes its own
memories and devices as the testbench part.

## openC906

`hfim-rtl-c906` (0.4.0) is the same contract on T-Head's openC906 (commit
b0c06eb, RV64GC, its default configuration: FPU, 32 KiB I-cache and
D-cache, Sv39 MMU, PMP), verilated with `designs/c906/c906_top.sv` around it.
Every option above means the same; what differs:

- `--program` is a 64-bit RISC-V ELF (no hex form), every PT_LOAD segment in
  the RAM; the reset vector (RVBA) is its entry. Cycle 0 is the first rising
  edge with `rst_b` high, after 16 reset cycles.
- The testbench is the slave of the core's 128-bit AXI4 port (INCR, WRAP and
  FIXED bursts, up to four outstanding a channel, answered in order), with
  the memory map of QEMU virt, so a program linked for the C906 QEMU
  template runs unchanged:

  | Address | What | Attributes (sysmap, 0.8.0) |
  |---|---|---|
  | `0x80000000` to `0x83ffffff` | RAM, 64 MiB | cacheable, bufferable (upstream's) |
  | `0x100000` | exit device (sifive_test), as PicoRV32's | strong order, not cacheable |
  | `0x10000000` | UART, a 16550 subset: bytes written to THR go to `uart`, LSR reads `0x60` | strong order, not cacheable |

  Any other address is answered with DECERR (read or write) and counted in
  `bus_errors`; the core raises an access fault for it. The attributes are
  the C906's system map (`mmu/rtl/sysmap.h`, a synthesis-time table; in
  M-mode with the MMU off it alone decides, `aq_mmu_ptw.v:719-720`).
  Upstream maps everything below `0x8FFFF000` cacheable, the devices
  included; 0.8.0 patches it (`designs/c906/patches/0002-sysmap-devices-strong-order.patch`,
  NOTICE.md): physical `0x0` to `0x7fffffff` strong order, not cacheable,
  not bufferable (flags `10011`, as upstream's region 1), and from
  `0x80000000` up upstream's map unchanged. So with the D-cache on, a store
  to the exit device or the UART goes to the bus, never into a line, and a
  read of the UART is one beat, never a line fill. It does not wait for
  older stores to RAM: one that misses and waits for its line's fill can
  still be in the store buffer when the exit store ends the run (`observed`
  lays it on, [D-cache and MHCR](#d-cache-and-mhcr-openc906)). The patch changes the
  timing of the device accesses with the D-cache off too: every openC906
  record of 0.8.0 can differ from 0.7.0's in `cycles` (and what follows
  from it), e.g. `tests/sum_riscv64.elf` ends at 1699 instead of 1702.
- A run ends as `crash` at the first exception the core takes (the retire
  unit's `rtu_yy_xx_expt_vld`, brought out by the wrapper): a bare-metal
  program has no handler. `crash_reason` is `trap: <cause> (mcause <n>)`,
  with `, first bus error at 0x..` when the bus answered DECERR before it.
  Interrupts are not exceptions (no interrupt source is wired).
- The record has these fields more (a core that reads protocol 1 ignores
  them); `mmio_result` is always null:

  ```json
  "instret": 59199, "fim_init_instret": 7386, "axi_beats": {"r": 8224, "w": 563},
  "bus_errors": 0, "uart": "",
  "fault": {..., "instret": 28608}
  ```

  `instret` is the instructions the core retired (its retire port),
  `fim_init_instret` the count with the first instruction of fim_init, and
  `fault.instret` the count when the fault was written: the instructions
  retired at the rising edges up to and including its cycle's, since the
  fault is written right after that edge (0.5.0; 0.4.x left out an
  instruction that retired on that same edge, one short on such a fault). `--gprs` adds `gprs`
  (x1 to x31 at the end), and `--trace-retire` prints `retire <cycle>
  <instret> <pc>` on stderr for every instruction; neither is used by HFIM.
- `--read-trace` (0.5.0) judges the 63 registers of the two register files,
  x1 to x31 and f0 to f31: `elements` are their targets
  (`x_aq_idu_id_gpr_gated_reg_<n>.reg_dout`,
  `x_aq_vidu_vid_gpr_reg_fp_<n>.reg_dout`) and `never_read` the ones whose
  index stood on none of their file's three read ports at any cycle of the
  run, reset included. A register's flops leave its file only through
  those muxes, which its index selects (`read_data_<n>` is the register,
  or the data written to it on the same edge), so a fault there reaches
  nothing until the register is written again: on the golden every fault
  on a `never_read` register is masked, at any cycle, for every fault
  model. The ports are sampled before every rising edge, the cycles the
  golden's last reads (below) come from. Before 0.5.0 `elements` and
  `never_read` were empty.
- A checkpoint's testbench part holds the AXI slave's queues, the counters
  above and the UART, and the RAM as the 8-byte words that differ from the
  program, in address order; the hash is over the model's bytes and that
  encoding (equal states encode to equal bytes). A checkpoint file of
  `mmult` (108,325 cycles) is about 20 MB: 64 checkpoints of about 300 KB
  of model state.
- Early stop also cuts a bit flip whose state, at a compared checkpoint,
  differs from the golden's only in registers of the integer (x1 to x31)
  or floating-point (f0 to f31) register file that the golden never reads
  again: their index is on none of the file's three read ports at any
  cycle from that checkpoint to the golden's end (the golden samples the
  ports every cycle; the last read of each register is in the checkpoint
  file, after the end record, then the model's state at the end and the
  last cycle each register was written, 0.5.0). A register's flops leave its file only
  through those three muxes, which its index selects, so it reaches
  nothing for the rest of the run, and no record field holds it. The
  testbench sets those registers to the golden's values, evaluates both
  states once and compares them byte for byte (then the testbench state
  and the hash); if they are equal the run ends as the golden did, and
  `checkpoint` names them: `"unread": ["x8"]`. Otherwise the run goes on
  from its own state, unchanged. A register file's index field that a
  non-register instruction leaves on a port counts as a read, so the check
  can miss a cut, never make a wrong one. `--diff-names FILE` (a
  diagnosis) prints on stderr, at each compared checkpoint that differs,
  which of the named elements and testbench fields differ; `--trace-retire`
  also prints the read indices (`rd <cycle> <reg>`) and the integer write
  strobes (`wb <cycle> <reg> <port>`).
- The targets (`share/c906/targets.json`) are the flip-flops of every
  instance below `c906_top` (4,317, 30,128 bits) and, 0.7.0, its 544
  memories (585,566 bits; [Caches](#caches-openc906)), named by their instance
  path (`x_cpu_top.x_aq_top_0.x_aq_core.x_aq_rtu_top.x_aq_rtu_retire.retire_vld`),
  minus the wrapper's own (`designs/c906/exclude.txt`). The integer
  registers carry `"arch_reg": "x1"` to `"x31"` (`designs/c906/arch_regs.txt`;
  each is a 64-bit flop bank, `x_aq_idu_id_gpr_gated_reg_<n>.reg_dout`), and
  317 targets (2,127 bits) are `"dead": "param"` (`designs/c906/dead.txt`,
  from Yosys, as PicoRV32's). Before 0.7.0 the memories were targets only
  in a build with `HFIM_RTL_C906_MEMORIES=1`, one per word (332,628
  targets, a 71 MB list, `"kind": "memory_word"`); 0.7.0 always lists them,
  one per memory (a list of 0.75 MB), and the option is gone. Measured on
  `mmult` against 0.6.0: the same build time (c906 alone, 8 jobs: 105.4 s
  both), the same golden time (6.4 to 7.0 s against 6.4 to 8.5 s, five runs each, alternated, at load 15) and the same
  rows of every campaign on the flip-flops, registers and RAM.

## Caches (openC906)

0.7.0, the manifest's `archs.riscv64.cache_trace: true` (PicoRV32 has no
cache). The C906's L1 caches, 32 KiB each, are memories of the design
(`designs/c906/memories.txt`), and a fault in one of their words is a
target's (`<memory>[INDEX]`). Lines are numbered `set * ways + way`:

| | I-cache (`aq_ifu_icache`) | D-cache (`aq_dcache_top`) |
|---|---|---|
| geometry | 256 sets, 2 ways, 64-byte lines | 64 sets, 8 ways, 64-byte lines |
| data (`family`) | 16 RAMs of 2048 x 8 bits (`cache_l1i`) | 256 RAMs of 1024 x 1 bit (`cache_l1d`) |
| valid bit and tag | `aq_f_spsram_256x59`: `ram2.mem[set]` way 0, `ram1.mem[set]` way 1; bit 28 valid, bits 27:0 the tag (address bits 39:12) | `x_aq_dcache_tag_array_bank<0,1>` ways 0-3, 4-7, each two `aq_f_spsram_64x58` of 58 one-bit RAMs: per way 29 bits, the tag then the valid bit |
| line layout | given (below) | given, 0.8.0 ([D-cache and MHCR](#d-cache-and-mhcr-openc906)) |
| dirty bits | none (read only) | `x_aq_dcache_dirty_array`, 8 one-bit RAMs of 128 words, 0.8.0 |

**The golden's line trace.** `--cache-trace` on a run without a fault and
without `--checkpoints` (usage error otherwise) adds, after `ram_trace`:

```json
"cache_trace": {"l1i": {"sets": 256, "ways": 2, "line_bytes": 64, "tag_low_bit": 12,
                        "initial": [], "events": [[1097, 0, 1, "0x80000"], [1135, 2, 1, "0x80000"]],
                        "layout": {"set_shift": 3, "word_bits": 8, "memories": [..16 names..], "ways": [[[0, 1], ..], [..]]},
                        "dirty": null, "dirty_events": [], "check": {"valid": 3, "equal": 3}},
                "l1d": {"sets": 64, "ways": 8, .., "layout": {..}, "dirty": {..}, "dirty_events": [..], "check": {..}}}
```

(0.8.0 adds `word_bits` to `layout`, `dirty` and `dirty_events` to both
caches, `null` and `[]` on the I-cache, and gives the D-cache's layout and
check: [D-cache and MHCR](#d-cache-and-mhcr-openc906).)

`initial` holds the lines valid before the first cycle, `[line, 1, tag]`
(none: the arrays start at zero); `events` every change of a line after a
rising edge, `[cycle, line, valid, tag]`: a fill (valid 1 with its tag), an
invalidation or the start of a refill (valid 0). A tag RAM latches the set
it accesses (`addr_holding`) and writes only that set, so after each edge
the testbench reads the lines of the set each tag RAM names and records
what changed: a line is valid at cycle `N` (a fault written after the
rising edge of `N` finds it valid) when its last event at or before `N`
has valid 1. `layout` gives, for each way, the line's 64 bytes in address
order as `[memory, low]`: byte `b` of line (set, way) is the word
`memories[memory][set << set_shift | low]` (the I-cache's data array,
`aq_ifu_icache_data_array`: four 32-bit SRAMs, each of four byte RAMs,
whose index ends in a bit that picks the way). The tag gives the address,
`tag << tag_low_bit | (set * line_bytes) mod 2^tag_low_bit`, and `check`
reads every line valid at the end against the bytes it should hold
(`equal` of `valid`: the layout's proof). `null` without a layout. 0.7.0
compared an I-cache line with the RAM at its address at the end; 0.8.0
compares it with the 64 bytes its last fill read from the bus (the R beats
of AXI ID 0, the I-cache's refills, and of ID 1, its prefetches of the next
line with MHINT.IPLD set, `aq_ifu_icache.v:1362`: a prefetch is decided on
a miss before its request and then writes every beat into the array,
`:1163`), exactly what the line was written with. The D-cache's prefetches
(MHINT.DPLD, `aq_lsu_pfb`) fill through the line fill buffer like any
refill, so its layout, dirty bits and check hold for them unchanged. The I-cache and the D-cache are not coherent on
this core: with the D-cache on, a line of code that shares bytes with data
the program writes can be filled while the data is still dirty in the
D-cache, and the RAM at the end then differs from the line in bytes the
I-cache never executes.

**A fault in a cache word.** A fault in a word of the I-cache's data array
adds `"cache_line"` to its record, after `instret`: the line it is in and
its state when the fault is first written (a data word changes no tag):

```json
"cache_line": {"cache": "l1i", "set": 1, "way": 0, "line": 2, "byte": 24, "valid": true, "tag": "0x80000"}
```

Measured on `tests/sum_riscv64.elf`: byte 24 of line 2 (0x80000058, the
low byte of the loop's `c.addw a5,a5,a3`, 0xb5) is
`x_aq_spsram_2048x32_0.x_aq_f_spsram_2048x32.ram0.mem[11]`; bit 2 flipped
there at cycle 1300, the line valid since 1135, gives `result`
`0x80000255` (sdc) where the same flip in the RAM is masked (the loop runs
from the cache, [Memory faults](#memory-faults)); at 1100, before the fill,
the refill overwrites it and the run is the golden's (`state_equal_at_end`
true). The core uses a data word only on a hit of its line, so a fault in a
line that is not valid is overwritten by the line's next fill or never
read, and one in the D-cache's data array with the D-cache off is never
read. A fault in a word of the D-cache's data array has its `cache_line`
from 0.8.0 ([D-cache and MHCR](#d-cache-and-mhcr-openc906)). Checkpoints and early
stop hold the memories as every other variable of the model.

## D-cache and MHCR (openC906)

0.8.0, the manifest's `archs.riscv64.dcache: true` (everything below but the
MHCR trace) and `archs.riscv64.mhcr_trace: true` (`--mhcr-trace`). A core
that does not read them never passes `--mhcr-trace` and reads the rest as
0.7.0's fields (it ignores the keys it does not know). PicoRV32 has no cache
and no MHCR: none of this applies to it.

The D-cache is on when the program sets MHCR.DE. Its write policy is fixed:
MHCR.WB is the constant 1 in this RTL (`cp0/rtl/aq_cp0_ext_csr.v:694`,
`assign wb = 1'b1`), so there is no write-through: a store that hits a line
writes the line and marks it dirty, and the RAM gets it only when the line
is evicted (a write-back burst). MHCR.WA (write-allocate) decides whether a
store miss fills the line (WA 1) or goes to the bus (WA 0). The natural
configuration, the one boot firmware of real C906 parts writes, is
`0x7F` (IE, DE, WA, WB, RS, BPE, BTB; it reads back `0x17F`, WBR being the
constant 1).

**MHCR trace.** `--mhcr-trace`, on a run without a fault and without
`--checkpoints` (usage error otherwise; it goes with `--cache-trace`,
`--ram-trace`, `--sp-min`, `--read-trace` and `--checkpoints-out`), adds,
after `cache_trace`:

```json
"mhcr": {"reset": "0x108", "changes": [[1084, "0x17f"]], "fim_init": "0x17f",
         "end": "0x17f", "de_window": "on"}
```

(`tests/c906/sum_mhcr7f.elf`: the startup's `csrs mhcr, 0x7f` takes effect
at cycle 1084, fim_init is at 1150. The same program with `0x71` reads
`0x179` and `"de_window": "off"`.)

The value is MHCR as the core reads it (`mhcr_value`,
`aq_cp0_ext_csr.v:724`), built from its flip-flops in `targets.json`,
`x_cpu_top.x_aq_top_0.x_aq_core.x_aq_cp0_top.x_aq_cp0_regs.x_aq_cp0_ext_csr.`
`ie` (bit 0), `de` (1), `wa` (2), `rse` (4), `bpe` (5) and `btbe` (6), and
its constants: WB (bit 3) and WBR (bit 8) 1, IBPE (bit 7) 0, the rest 0. It
is read after every rising edge (a fault at cycle `N` runs with the value
after the edge of `N`). `reset` is the value before cycle 0 (`0x108`: every
flop resets to 0); `changes` every change, `[cycle, value]`, the value from
the rising edge of `cycle` on; `fim_init` the value at `fim_init_cycle`
(`null` when `--init-addr` is not given or never reached); `end` the value
at the run's end; `de_window` whether the D-cache was on over the
injection window, from `fim_init_cycle` (cycle 0 without `--init-addr`) to
the end: `"on"` (DE 1 at every cycle), `"off"` (DE 0 at every cycle) or
`"mixed"`, `null` when `--init-addr` is given and never reached. A core
judges from it whether a campaign's D-cache is on, instead of assuming the
template's start.S.

**Reading the result through the D-cache.** The `observed` bytes are what a
load of the core would read at the end of the run, once the core's pending
writes are done:

- *Pending writes*, with the D-cache on (DE 1 at the end). The exit store
  is strongly ordered but does not wait for older stores to RAM: a store
  that misses (with write-allocate it waits for its line's fill, which
  may wait for a dirty victim's write-back) can still be in the store
  buffer, and the victim in the victim buffer, when the exit store's beat
  ends the run. So `observed` is the end's caches and RAM (as below) with
  the writes pending at the end laid on top, in order, and nothing the
  core does after the end (the model is not clocked past it; a store
  younger than the exit store never counts):
  1. the victim buffer's line, when it holds all of it and has not written
     it (`x_aq_lsu_vb.vb_cur_state` `VB_BUS_REQ` or `VB_BUS_WFC`;
     `vb_addr`, `vb_data0` to `vb_data3`);
  2. the store buffer entries (`x_aq_lsu_stb.x_aq_lsu_stb_entry_<0-3>`)
     still busy with a store to the RAM that are older than the exit store,
     oldest first (`stb_entry_age`), each its 8-byte word's strobed bytes
     (`stb_entry_pa`, `stb_entry_data`, `stb_entry_bytes_vld`). The
     testbench follows the order over the run: the entries busy when the
     exit store entered the buffer, each dropped as it goes idle (an idle
     entry's age bits go stale: its clock is gated). A run that ended
     otherwise (timeout, trap) takes every busy store entry.

  An entry whose data is not ready (`stb_entry_src2_depd`, it waits for a
  forwarded result) is not applied. With the D-cache off nothing is
  applied: `observed` is the RAM at the end, as 0.7.0 reads it (0.8.0's
  sysmap makes the exit store strongly ordered, so a program that stores
  after it, `tests/c906/postexit.c`, ends earlier than on 0.7.0, before
  those stores reach the RAM). A record with anything pending says so,
  after `observed`:

  ```json
  "observed_pending": {"stores": 1, "victim": false, "unready": 0, "unordered": 0}
  ```

  `stores` and `victim` the writes applied, `unready` the entries not
  applied for want of data, `unordered` the busy entries not applied
  because the exit store entered the buffer before the run's first
  testbench cycle (a run restored from a checkpoint taken in between) so
  their order to it is unknown. Absent: nothing pending, `observed` is the
  end's caches and RAM. Every other field is the end's. Measured:
  `tests/c906/evict_mhcr7f.elf` has its last store pending at the end
  (`"stores": 1`, observed); stopped by timeouts during its write-backs
  (`--max-cycles` 24320 to 24456), the victim buffer's line pending
  (`"victim": true`) and every stored byte equal; `postexit` gives
  0x600d, not the 0xbad stored after the exit; the other test programs
  have nothing pending.
- *The lookup*, as the RTL's (`aq_lsu_dc.v`): when DE is 1 at the end, the
  load looks up the four ways of the group its address bit 12 picks
  (`:1213`; in M-mode the virtual index is the physical address, so a
  line of a group always has that bit) and ORs the data of every way of
  that group whose valid bit is set and whose tag is the address bits
  39:12 (`:1936-1939`). With no hit there and one in the other group (an
  alias, `:1220-1224`, which only a fault in a tag makes in M-mode) the
  line is moved: the refill takes the alias line's data from the victim
  buffer (`aq_lsu_vb.v`, `VB_ALIAS_REQ`/`VB_ALIAS_WFC`), so the byte is the
  OR of the other group's hits. Otherwise, and for every byte when DE is 0
  at the end, it comes from the RAM. Measured against the RTL's own loads
  (written to the UART) after a tag fault: `tests/c906/alias.c` (an alias
  hit: the moved line's byte) and `alias2.c` (both groups hit: the own
  group's).

A program needs no cache clean before `fim_exit`, and with the D-cache off
`observed` is the RAM as before. The same holds for every record: a fault
run, a run cut by early stop (the golden's end: the golden's model and
testbench state at its end: the golden's `observed` and `observed_pending`,
which the checkpoint file holds) and the golden. `state_equal_at_end` and early stop compare the whole state, the
cache arrays included, as before; the RAM trace counts the `--observe`
words as read at the end, as before. There is no `mmio_result` on openC906.

**The D-cache's line layout.** `cache_trace.l1d` has, from 0.8.0, the
fields the I-cache has, with the same meaning, and two more:

```json
"l1d": {"sets": 64, "ways": 8, "line_bytes": 64, "tag_low_bit": 12, "initial": [],
        "events": [[1129, 72, 1, "0x80000"], [1160, 73, 1, "0x80004"], ..],
        "layout": {"set_shift": 3, "word_bits": 1, "memories": [..256 names..],
                   "ways": [[[0, 0], [1, 0], ..512 words..], ..8 ways..]},
        "dirty": {"set_shift": 0, "memories": [..4 names..], "ways": [[0, 0], .., [3, 64], ..]},
        "dirty_events": [[1130, 72, 1], [1163, 73, 1]],
        "check": {"valid": 4, "clean": 2, "dirty": 2, "equal": 4,
                  "stored": {"bytes": 20, "equal": 20}}}
```

(`tests/c906/sum_mhcr7f.elf`. Measured on the package's test programs with
MHCR `0x7f`: every check all equal, `mmult` 49 lines, all dirty, 3,084 stored
bytes; `ways`, ten lines 4 KiB apart written with 8-, 4-, 2- and 1-byte
stores, 512 lines in all 8 ways, 505 dirty, two evictions, 41,004 stored
bytes; with `0x71` no line and every stored byte equal in the RAM.)

- `layout.ways[w]` lists the words that hold line (set, w), in the order
  of the line's bits: bit 0 of byte 0 first, `8 * line_bytes / word_bits`
  entries, each `[memory, low]`: the word `memories[memory][set << set_shift | low]`.
  `word_bits` is a word's width: 8 on the I-cache (one entry a byte), 1 on
  the D-cache (one entry a bit: 512 a line). 0.7.0's I-cache layout is
  this one without `word_bits`.
- D-cache data (`aq_dcache_top`, `aq_lsu_lfb.v:1088-1108`,
  `aq_lsu_arb.v:661-664`): four banks
  `x_aq_dcache_data_array_bank<k>.x_aq_spsram_1024x64.x_aq_f_spsram_1024x64.RAM_DIN_VEC[n].ram_instance.mem`,
  each 64 one-bit RAMs (`n` the bit of an 8-byte word) of 1024 words. Way `w`
  is `f = w % 4` of tag bank `t = w / 4` (ways 0-3, 4-7, as the tags); byte
  `8d + i` of the line's 16-byte quarter `q` (address bits 5:4, `d` bit 3)
  is in bank `2 * (f / 2) + (d xor f % 2)`, bits `8i` to `8i + 7`, at word
  `t << 9 | set << 3 | q << 1 | d` (`low = t << 9 | q << 1 | d`).
- `dirty`: the line's dirty bit, `[memory, low]` per way, the word
  `memories[memory][set << set_shift | low]`
  (`x_aq_dcache_dirty_array.x_aq_spsram_128x8.x_aq_f_spsram_128x8.RAM_DIN_VEC[n].ram_instance.mem`:
  `n` = `f`, bit `f` of word `t << 6 | set`, `aq_lsu_lfb.v:1084-1087`; bits
  4 to 7 are the set's replacement pointer). `null` on the I-cache.
- `dirty_events`: every change of a line's dirty bit after a rising edge,
  `[cycle, line, dirty]` (a store that hits a clean line sets it; a fill
  or a write-back clears it); a line is dirty at cycle `N` when its last
  dirty event at or before `N` has dirty 1 (none: clean). `[]` on the
  I-cache.
- `check`: every line valid at the end, `clean` and `dirty` of `valid`, against
  what it should hold: a clean line the RAM at its address, a dirty line
  the stores of the core, that is the RAM at reset with every store the
  core's store buffer completed applied in order (an entry leaving the
  buffer into the cache or onto the bus, `aq_lsu_stb_entry.v:455`, with its
  address, data and byte strobes), never the bus's write-backs. `equal`
  counts the lines that hold exactly that, all 64 bytes. `stored` is the
  proof of the reading above: every RAM byte the core stored, read at the
  end as `observed` reads it (`bytes`), against the last store to it
  (`equal`), the pending stores counted.

**A fault in a D-cache data word.** Its record has `cache_line`, as an
I-cache word's, after `instret`, with the bit of the byte the word holds and
the line's dirty bit when the fault is first written:

```json
"cache_line": {"cache": "l1d", "set": 9, "way": 0, "line": 72, "byte": 16, "bit": 4,
               "valid": true, "tag": "0x80000", "dirty": true}
```

Measured on `tests/c906/sum_mhcr7f.elf`: `result` (`0x80000250`) is byte 16 of
line 72, so bit 4 of its low byte is
`x_aq_dcache_data_array_bank0...RAM_DIN_VEC[4].ram_instance.mem[74]`. Flipped
at 1485, after the store of `result` (the line dirty since the startup's
zeroing of .bss, 1130), `observed` is `0x8b` (sdc) though the RAM never
held 155; at 1300 the store overwrites it, at 1100 (the line not yet valid)
the fill does; the same flip in the RAM word at 1485 is never read.

An I-cache word's `cache_line` is 0.7.0's (no `bit`, no `dirty`). A fault in
a tag or dirty word has none.

## rocket4

`hfim-rtl-rocket4` (0.9.0, the manifest's `machines.hfim-rtl-rocket4`,
board `hfim-rtl-rocket4`) is this contract on four Rocket cores: Rocket
Chip's `TestHarness` (`designs/rocket4/`, generated from rocket-chip
052ab7b, NOTICE.md) of a 4-core RV64GC system, each core with a 32 KiB 8-way
I-cache and D-cache (64 sets of 64-byte lines), the D-caches coherent through
a TileLink broadcast hub, no L2, no TileLink protocol monitors. The cores
share one clock: a cycle names one instant of the whole machine. Every
option above means the same; what differs, and what is new, follows.

### Command line

```text
hfim-rtl-rocket4 --program <elf|-> [--max-cycles N] [--init-addr A] [--exit-addr A]
                 [--crash-addr A] [--observe ADDR:SIZE]... [--fault TARGET:BIT:CYCLE:bitflip]
                 [--arrival-addr A] [--dcache-check] [--checkpoints-out <file|-> [--checkpoint-count N]]
                 [--checkpoints <file|-> [--early-stop M]] [--gprs] [--trace-retire]
hfim-rtl-rocket4 --batch --program <elf|-> [--max-cycles N] [--init-addr A] [--exit-addr A]
                 [--crash-addr A] [--observe ADDR:SIZE]... [--checkpoints <file|-> [--early-stop M]]
hfim-rtl-rocket4 --list-targets
```

| Option | Meaning |
|---|---|
| `--program` | a 64-bit RISC-V ELF, every PT_LOAD segment inside the DRAM (no hex form) |
| `--init-addr` | the address whose first retirement by any core is `fim_init_cycle` (each core's own first one is in `cores`) |
| `--exit-addr` | the address whose first retirement by any core ends the run as `completed` (Zephyr's `fim_exit` is a `wfi` loop and writes no device) |
| `--crash-addr` | the address whose first retirement by any core ends the run as `crash` (the program's fatal handler, Zephyr's `z_fatal_error`); with it, a trap is a crash only before the core has a handler (below) |
| `--arrival-addr` | a run without a fault and without `--checkpoints`: every retirement of the address, by any core, in `arrivals` (the instants of `injection_mode: breakpoint`, `inject_at_symbol`) |
| `--dcache-check` | a run without a fault and without `--checkpoints`: the proof of the `observed` reading, in `dcache_check` (below) |
| `--gprs` | add `gprs`, x1 to x31 of every core at the end (the map test; HFIM does not use it) |
| `--trace-retire` | print `retire <cycle> <core> <pc>` on stderr for every instruction a core retires (not used by HFIM) |
| `--list-targets` | print the target list (no names file: the targets are fixed) |

`--read-trace`, `--sp-min`, `--ram-trace`, `--cache-trace`, `--mhcr-trace`
and memory faults are openC906's and PicoRV32's: rocket4 refuses them (exit 2,
or an error line in batch mode). The only fault model is `bitflip`:
`stuck0` and `stuck1` are refused the same way
(`rocket4 takes bit flips only, got stuck0`).

### The machine

| Address | What |
|---|---|
| `0x10000` | the boot ROM: every core starts there at reset and jumps to `0x80000000` with `a0` its hart id and `a1` the ROM's device tree |
| `0x2000000` | CLINT (msip, mtimecmp per hart, mtime); mtime counts one tick every 100 cycles |
| `0xc000000` | PLIC (no interrupt source is wired) |
| `0x60000000` | UART, a 16550 subset with registers 4 bytes apart (`reg-shift` 2, as PolarFire's MMUART): bytes written to THR (`0x60000000`) go to `uart` (not while LCR.DLAB, `0x6000000c` bit 7, is set), LSR (`0x60000014`) reads `0x60` |
| `0x60000800` | exit device (sifive_test, as the other designs' `0x100000`): `0x5555` ends the run `completed` with exit code 0, `(code << 16) \| 0x3333` with `code`, any other value as `crash` (`sifive_test write 0x..`) |
| `0x80000000` | DRAM, `ram_size` bytes (the manifest's `machines.hfim-rtl-rocket4.ram_size`) |

The UART and the exit device are words of the design's 4 KiB MMIO memory
at `0x60000000` (uncached; the rest of it is plain memory), read by the
testbench at its write port. Any address outside the map is an access fault
of the core that makes it.

The ELF is written into the DRAM before reset. When it loads nothing in
`[0x80000000, 0x8000000c)` and its entry is not `0x80000000`, the testbench
writes there a jump to the entry, `auipc t0, %hi; addi t0, t0, %lo; jalr
x0, 0(t0)` (12 bytes, only `t0` changed: `a0` and `a1` reach the entry as
the boot ROM set them), so a program linked elsewhere (zephyr_pi at
`0x81200000`) needs no boot code of its own. Cycle 0 is the first rising
edge with `reset` low, after 40 reset cycles.

### Cores and the target list

Core `k` is the core whose hart id (`mhartid`) is `k`, 0 to 3: the tile
`ldut.tile_prci_domain` for 0 and `ldut.tile_prci_domain_<k>` for 1 to 3
(proven by the map test, `tests/rocket4/`). A target belongs to one core.

`share/rocket4/targets.json` (also `--list-targets`) holds the 4 x 31
integer registers and nothing else, core by core, x1 to x31:

```json
{"name": "ldut.tile_prci_domain_2.element_reset_domain_rockettile.core.rf_ext.Memory[21]", "width": 64, "kind": "flop", "core": 2, "arch_reg": "x10"}
```

Rocket's integer register file is a memory of 31 words of 64 bits
(`rf_31x64`, `RocketCore.scala:1350`), and every port of it takes the
register's index inverted (`rf(~addr(4,0))`): `xN` is `Memory[31 - N]`
(x1 is `Memory[30]`, x31 is `Memory[0]`; x0 is not stored). `kind` is `flop`,
as PicoRV32's register-file words. `core` (new, 0.9.0) is the core's number
and `arch_reg` the register, so a fault on register xN of core k is the
target whose `core` is k and whose `arch_reg` is xN. A fault names its
target by `name`, as on the other designs:
`ldut.tile_prci_domain_2.element_reset_domain_rockettile.core.rf_ext.Memory[21]:5:1200:bitflip`.

The bit is XORed once right after the rising edge of `CYCLE`, and the model
is evaluated again before the next edge, so every read of the register
after that edge, the first one included, sees it (`tests/rocket4/`: a flip
that lasts one cycle is seen by exactly the one read made in it). Other
targets of the design (flip-flops, caches, memories, float registers) are
not in this version.

### The record

```json
{"protocol": 1, "status": "completed", "crash_reason": null, "exit_code": 0,
 "cycles": 6106900, "max_cycles": 12213800, "fim_init_cycle": 196257, "mmio_result": null,
 "fim_init_core": 1, "exit_core": 1,
 "cores": [{"core": 0, "instret": 1234567, "fim_init_cycle": null, "fim_init_instret": null},
           {"core": 1, "instret": 2345678, "fim_init_cycle": 196257, "fim_init_instret": 54321}, ..],
 "uart": "*** Booting Zephyr OS ..",
 "observed": {"0x812080d8": "3331..."},
 "fault": {"target": "ldut...Memory[21]", "bit": 5, "cycle": 1200, "model": "bitflip", "width": 64,
           "core": 2, "arch_reg": "x10", "applied": true, "before": "0x..", "after": "0x..",
           "reapplied": 0, "instret": 345, "state_equal_at_end": false}}
```

(Numbers for the shape only.) The fields of the other designs keep their
meaning; what rocket4 adds or fixes:

| Field | Meaning |
|---|---|
| `fim_init_cycle` | the cycle of the first retirement of `--init-addr` by any core; `null` without `--init-addr` or when no core reaches it |
| `fim_init_core` | the core of that retirement (the lowest core when two retire it on the same edge); `null` with `fim_init_cycle` |
| `exit_core` | the core that ended the run: the one that retired `--exit-addr` or `--crash-addr`, wrote the exit device or took the trap that is the crash; `null` on a timeout |
| `cores` | one entry per core, by core number: `instret` the instructions it retired, `fim_init_cycle` and `fim_init_instret` the cycle of its own first retirement of `--init-addr` and its count with it (`null`: it never retired it) |
| `uart` | the bytes written to the UART's THR |
| `exit_code` | the exit device's code; at the retirement of `--exit-addr`, `a0` (x10) of the exiting core after that edge as a signed 32-bit number (Zephyr's `fim_exit(code)`); `null` on a crash or a timeout |
| `mmio_result` | always `null` |
| `fault.core`, `fault.arch_reg` | the target's `core` and `arch_reg` (after `width`) |
| `fault.instret` | the instructions the fault's core retired at the rising edges up to and including the fault's cycle's (after `reapplied`, as openC906's) |
| `arrivals` | with `--arrival-addr`: `[[cycle, core], ..]`, every retirement of the address, in cycle order and core order within a cycle, from cycle 0 (a campaign keeps those in its window); at most 65536, then `"arrivals_truncated": true` |
| `gprs` | with `--gprs`: `[{"x1": "0x..", .., "x31": "0x.."}, ..]`, one object per core |

An instruction retires when it leaves Rocket's write-back stage valid and
neither replayed nor excepting (`wb_valid`, the CSR file's `io_retire`); the
testbench reads `wb_valid` and `wb_reg_pc` of each core before every rising
edge, and an instruction retired at cycle `N` retires on the edge of `N`.

### End of the run

The testbench checks, after every rising edge, in this order:

1. the exit device: a write to it ends the run at that cycle (`completed`,
   or `crash` on an unknown value); `exit_core` is the core whose store it
   was (the last core whose TileLink A channel carried a put to the exit
   device's address);
2. a trap: a core whose write-back stage takes an exception (not an
   interrupt: `mcause` bit 63 clear) at that edge. Without `--crash-addr`
   every exception is a crash, as on openC906 (a bare-metal program has no
   handler). With `--crash-addr` it is a crash only when the core's `mtvec`
   still holds its reset value, 0: the program has not installed a handler
   (under Zephyr a trap is normal: an ecall, a timer interrupt, a page of
   the stack). `crash_reason` is `trap before a handler: <cause> (mcause
   <n>) on core <k>` or, without `--crash-addr`, `trap: <cause> (mcause
   <n>) on core <k>`;
3. `--crash-addr` retired by a core: `crash`, `crash_reason`
   `fatal handler 0x.. on core <k>`;
4. `--exit-addr` retired by a core: `completed`.

Two at once on one edge: the first in this order; within one, the lowest
core. A run that reaches `--max-cycles` is a `timeout` (`exit_core`
`null`), whatever its cores are doing (one of them spinning in `wfi` is
not an end: only the four ends above are). So with `--crash-addr` a trap
taken inside the program's handler (Zephyr saving its context on a
corrupted sp, trapping again and again without reaching `z_fatal_error`)
is no crash: the run goes on to `--max-cycles`, a `timeout`, by this
definition (a nested trap is not detected).

A checkpoint file whose golden ended by `timeout` (it ran with a smaller
`--max-cycles`) gives no golden end to a fault run: rocket4 does not early
stop from it and runs the fault-free program itself for
`state_equal_at_end`, as with no file (its checkpoints still serve as
starting points).

### The observed value

`observed` is what a load would read at the end: for each byte, the line
of a core's D-cache that holds it in the TileLink state Dirty (at most one
can: Dirty is exclusive), else the DRAM. A line in Branch or Trunk is clean,
equal to the DRAM (`dcache_check` proves it, below). Then the stores each
core has committed but not yet written into its data array (Rocket's
`pstore2`, then a held `pstore1`) are laid on, in that order. A line a core
is releasing (a write-back of a Dirty victim, or a probe's answer with data)
stays Dirty in its tags, and its data array holds it, until the meta write
that ends the release (the core takes no grant meanwhile), so it is read
from that core until then. After that meta write the data is on its way to
the DRAM and no cache holds it Dirty: for a write-back until the core gets
its ReleaseAck (`release_ack_wait`, the line `release_ack_addr`; the hub
acknowledges once the DRAM has the put), for a probe's answer while a hub
tracker is busy with the line. Then the DRAM may be stale, and when such a
line holds an observed byte the record says so after `observed` (0.9.0,
corrected after review: the first commit of this section missed the
write-back after its meta write and skipped the releasing core's line):

```json
"observed_pending": {"stores": 1, "releases": 0}
```

(absent: nothing pending). A program needs no cache flush before
`fim_exit`. The D-cache's layout, as the testbench reads it
(`designs/rocket4/` generated Verilog): the tag array
`rockettile_dcache_tag_array_64x176`, word `set`, way `w` in bits `22w` to
`22w + 21`: bits 0-19 the tag (physical address bits 31:12), 20-21 the
state (0 Nothing, 1 Branch, 2 Trunk, 3 Dirty); the data array
`rockettile_dcache_data_arrays_0_512x512`, word `set << 3 | (addr >> 3 & 7)`,
way `w` in bits `64w` to `64w + 63`, little-endian.

`--dcache-check` (golden only) adds, after `observed`:

```json
"dcache_check": {"valid": 210, "clean": 120, "dirty": 90, "equal": 210,
                 "stored": {"bytes": 5000, "equal": 5000},
                 "cores": [{"valid": 60, "clean": 30, "dirty": 30, "equal": 60}, ..]}
```

every line valid at the end in each core's D-cache, `clean` and `dirty` of
`valid`, against what it should hold: a clean line the DRAM at its address,
a dirty line the stores of all cores, that is the DRAM at reset with every
store any core wrote into its data array applied in cycle order (its
`pstore` drain: address, data and byte mask, AMOs and SCs included), never
the refills. `equal` counts the lines that hold exactly that, all 64 bytes.
`stored` reads every DRAM byte the cores stored as `observed` reads it,
against the last store to it, pending stores counted.

### Checkpoints and early stop

The options and the file are those of [Checkpoints](#checkpoints), but
the interval starts at 65536 cycles instead of 1 (and doubles as there):
a save copies the whole model, the 256 MiB DRAM array among it (zephyr_pi:
131072 cycles, 47 checkpoints, a file of about 15 MB). What rocket4
encodes:

- the model: Verilator's `--savable` stream, the DRAM array among its
  variables. Checkpoint 0 holds its 8-byte words that are not zero, every
  later one (and the end's) the words that differ from checkpoint 0's, each
  `[u32 index, u64 word]` in index order: equal states encode to equal bytes.
- the testbench: the cycle counters of every core (`cores`), `fim_init`,
  the UART and LCR, the last core that put to the exit device, the
  incremental DRAM hash (below). Not the arrivals nor the stores that
  `--dcache-check` follows: both are refused with `--checkpoints`.

**Early stop** compares in two levels. At each golden checkpoint after a
bit flip (at most `--early-stop M` of them) the cheap state is compared
first: the 4 register files, each core's `wb_reg_valid` and `wb_reg_pc`
and the DRAM's hash (a sum over its words, kept up to date from its write
port every cycle), against the golden's at that checkpoint. Only when it is
equal is the whole state compared, byte for byte: the model's encoding,
the testbench's and the hash of both, as on the other designs; at most 3
such comparisons a run (each copies the model, the DRAM included). The
cheap state never makes a fault masked: equal on it and different in a
dirty D-cache line is the case G0 measured (a fault equal on it ended
with another DRAM). `checkpoint` gets `"full": n`, the whole-state
comparisons made, after `compared` (the checkpoints whose cheap state was
compared).

### Batch mode

As on the other designs: one model a line, built new (a new context and
`VTestHarness`, the DRAM loaded again), the same record as `--fault` gives.

## Design selection by machine

0.9.0. Two designs are riscv64 (openC906 and rocket4), so an arch no longer
names one design. The manifest keeps `archs` as 0.8.0 wrote it (riscv32
PicoRV32, riscv64 openC906) and adds `machines`, keyed by board name:

```yaml
machines:
  hfim-rtl-rocket4:
    arch: riscv64
    design: rocket4
    cores: 4
    binary: rocket4        # the key of runtime.<form>.binary
    targets: share/rocket4/targets.json
    ...
```

A core that reads `machines` (1.26.0) picks the design so:

1. the campaign's board (its board.yaml's `board.name`) is a key of
   `machines`: that entry is the design. The campaign's `arch`, when
   stated, must be the entry's `arch`;
2. otherwise `archs.<arch>` as before, and the board must be its `machine`.

So a campaign that runs openC906 today (board `hfim-rtl-c906`, or no
board, arch riscv64) gets `archs.riscv64`, openC906, with nothing changed.

**A core before 1.26.0 never runs a rocket4 campaign.** Such a core reads
neither `machines` nor `runtime.<form>.binary.rocket4`; for a rocket4
campaign (arch riscv64) it would take `archs.riscv64`, openC906. Three
things stop it, each on its own:

1. the manifest's `core: ">=1.26.0,<2"`: an older core refuses the whole
   0.9.0 package when it resolves it (`hfim-sim-rtl@0.9.0 requires hfim
   >=1.26.0,<2, this core is 1.25.1`), before any design is chosen; it keeps
   0.8.0, whose records are 0.9.0's for PicoRV32 and openC906;
2. were the pin edited out: an older core checks the campaign's board
   against the arch's `machine` when the package has more than one arch
   (hfim 1.21.0 and newer, `_check_board`), and `hfim-rtl-rocket4` is not
   `archs.riscv64.machine` (`hfim-rtl-c906`): `board 'hfim-rtl-rocket4' is
   not the riscv64 design of hfim-sim-rtl@0.9.0`;
3. a rocket4 campaign that states `num_cores: 4` is refused by every core
   before 1.26.0 on the RTL backend (`num_cores: 4; the RTL design has one
   core.`).

## Why protocol 1

rocket4 adds fields and options to protocol 1; it does not bump to 2.

- The single-core designs must print the records 0.8.0 prints, byte for
  byte, `"protocol": 1` included. A protocol 2 for the package would change
  every one of them, or need a protocol per design, which the manifest's
  `protocol` key, as every core before 1.26.0 reads it, cannot say.
- A bump guards nothing the core pin does not: a core before 1.26.0 never
  reads a rocket4 record (Design selection above). A core that reads
  rocket4's fields is a core that knows them.
- Every rocket4 difference is new (`cores`, `fim_init_core`, `exit_core`,
  `arrivals`, `dcache_check`, `observed_pending.releases`, `fault.core`,
  `fault.arch_reg`) or comes with a new option (`--exit-addr`,
  `--crash-addr`, `--arrival-addr`): a field that keeps its name keeps its
  meaning, read across cores (`fim_init_cycle` is the first retirement by
  any core, which on one core is the old one; `observed` is what a load
  reads, as openC906's since 0.8.0). That is how 0.3.0 to 0.8.0 grew
  protocol 1.
