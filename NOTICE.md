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

The image is built on `verilator/verilator` 5.030 (LGPL-3.0 or Artistic-2.0); the
testbenches link Verilator's runtime library.
