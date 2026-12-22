# Notice

`designs/picorv32/picorv32.v` is PicoRV32 by Claire Xenia Wolf, from
https://github.com/YosysHQ/picorv32 at commit ef203c2b0a3fb793280f5114941416c425c5b461,
unchanged, under the ISC licence in `designs/picorv32/COPYING`.

`designs/c906/openc906/` is part of openC906 by T-Head Semiconductor Co., Ltd.
(Copyright 2020-2021), from https://github.com/T-Head-Semi/openc906 at commit
b0c06eb1f8b3bae663bd8b87eac89ff48e68a57f, under the Apache License 2.0 in
`designs/c906/openc906/LICENSE` (also `LICENSES/Apache-2.0.txt`): the 247 RTL
files of `C906_RTL_FACTORY` that upstream's `C906_asic_rtl.fl` lists, its
`LICENSE` and `README.md`, unchanged (`designs/c906/openc906.sha256`,
`scripts/openc906_check.sh`). The build modifies two of them in its scratch
copy, never here:

- `designs/c906/patches/0001-tdt_dm-sbaddr1-one-assignment-kind.patch`
  changes `C906_RTL_FACTORY/gen_rtl/tdt/rtl/debug/tdt_dm.v` (the debug module) so
  that the constant high bits of `sbaddr1` are assigned in the same clocked block
  as its low bits, which Verilator requires (BLKANDNBLK); the logic is the same.
- `designs/c906/patches/0002-sysmap-devices-strong-order.patch` (0.8.0)
  changes `C906_RTL_FACTORY/gen_rtl/mmu/rtl/sysmap.h`, the C906's system map
  (the memory attributes of each physical address range, a synthesis-time
  table an SoC sets for its own map). Upstream's region 0 makes every address
  below `0x8FFFF000` cacheable and bufferable (flags `01111`), so the
  testbench's devices (the exit device at `0x100000`, the UART at
  `0x10000000`, the QEMU virt map) would be cached with the D-cache on: line
  fills from device registers, device stores kept in the cache. The patch
  makes `[0x0, 0x80000000)` strong order, not cacheable, not bufferable
  (`10011`) and keeps upstream's map from `0x80000000` up (its regions 4 and
  5, adjacent and both `01111`, become one to free a region). No SoC with a
  C906 publishes its sysmap.h (searched: Allwinner D1, Sophgo CV180x/SG200x,
  Bouffalo BL808), so the flags come by analogy: `10011` is upstream's own
  device region (region 1, `0x8FFFF000` to `0xBFFFF000`) and the attributes
  Linux gives T-Head IO pages (`_PAGE_IO_THEAD`: strong order, not cacheable,
  `arch/riscv/include/asm/pgtable-64.h` at v6.6), and the Sophgo FSBL, which
  turns on the D-cache with write-back and write-allocate (MHCR `0x7f`,
  `lib/cpu/riscv/bl1_entrypoint.S:81` at 5a80c12) and then drives its UART
  from M-mode, works only with such a device region. In M-mode with the MMU
  off the sysmap alone gives the attributes (`mmu/rtl/aq_mmu_ptw.v:719-720`).
  It changes the timing of device accesses (strong order, not bufferable)
  even with the D-cache off, not what any program computes.
The image and the native install carry the verilated, so modified, design and
`share/c906/LICENSE.openc906`.

`designs/rocket4/verilog/` (0.9.0) is SystemVerilog generated from
[Rocket Chip](https://github.com/chipsalliance/rocket-chip) at commit
052ab7b5bfc43d21022399bdb3561874286a3eaa with its submodules cde
52768c97a27b254c0cc0ac9401feb55b29e18c28, diplomacy
fe5e131d4fc8adec14a3ce4a4935bb5c0a269871 and hardfloat
d93aa570806013dea479a92ba9bb33d1f2d4f69f (chisel 6.7.0 from Maven Central;
the chisel submodule, e3bcc90db37f1aec9f8048813f4f0666098d9bee, is only read
by the build), lowered by CIRCT firtool 1.62.1, with the configuration in
`designs/rocket4/HfimConfigs.scala` (HFIM's, MIT) and three of Rocket Chip's
Verilog blackboxes (`EICG_wrapper.v`, `plusarg_reader.v`, `SimDTM.v`).
`designs/rocket4/generate.sh` regenerates it, and gives the same files
(`designs/rocket4/verilog.sha256`); nothing in it is edited. Rocket Chip is
under the Apache License 2.0 (`designs/rocket4/LICENSE.SiFive`) and a BSD
3-clause licence (`designs/rocket4/LICENSE.Berkeley`); the floating-point
units come from hardfloat, under a BSD 3-clause licence
(`designs/rocket4/LICENSE.hardfloat`). Chisel and CIRCT (Apache-2.0, with
the LLVM exception for CIRCT) put no licence of their own on their output.
Rocket Chip's `SimDTM.cc` (the debug transport's host side, which needs
fesvr) is not shipped: the testbench answers its DPI call itself, idle. The
image and the native install carry the verilated design and these three
licence files in `share/rocket4/`.

The image is built on `verilator/verilator` 5.030 (LGPL-3.0 or Artistic-2.0); the
testbenches link Verilator's runtime library.
