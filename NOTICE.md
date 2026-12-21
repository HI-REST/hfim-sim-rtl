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
`scripts/openc906_check.sh`). The build modifies one of them in its scratch
copy, never here: `designs/c906/patches/0001-tdt_dm-sbaddr1-one-assignment-kind.patch`
changes `C906_RTL_FACTORY/gen_rtl/tdt/rtl/debug/tdt_dm.v` (the debug module) so
that the constant high bits of `sbaddr1` are assigned in the same clocked block
as its low bits, which Verilator requires (BLKANDNBLK); the logic is the same.
The image and the native install carry the verilated, so modified, design and
`share/c906/LICENSE.openc906`.

The image is built on `verilator/verilator` 5.030 (LGPL-3.0 or Artistic-2.0); the
testbenches link Verilator's runtime library.
