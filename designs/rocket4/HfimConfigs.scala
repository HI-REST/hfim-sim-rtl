// SPDX-FileCopyrightText: 2026 HI-REST and the HFIM contributors
// SPDX-License-Identifier: MIT
//
// The rocket4 design of hfim-sim-rtl: Rocket Chip's TestHarness of a 4-core
// Rocket system, close to a PolarFire SoC U54 complex (4 x RV64GC, 32 KiB
// 8-way I$ and D$), coherent through Rocket Chip's broadcast hub, no L2.
// generate.sh copies this file into rocket-chip's src/main/scala/system/.
package freechips.rocketchip.system

import org.chipsalliance.cde.config.Config
import freechips.rocketchip.subsystem._
import freechips.rocketchip.devices.tilelink.BootROMLocated
import freechips.rocketchip.rocket.{WithNBigCores, WithL1ICacheWays, WithL1DCacheWays}

// Power-on reset vector = the boot ROM's _start (0x10000), which jumps to
// the DRAM at 0x80000000 with a0 = mhartid and a1 = the ROM's device tree.
class WithBootToDram extends Config((site, here, up) => {
  case BootROMLocated(x) => up(BootROMLocated(x)).map(_.copy(hang = 0x10000))
})

// 4 x RV64GC, I$ and D$ 64 sets x 8 ways x 64 B = 32 KiB each.
class HfimQuadU54Config extends Config(
  new WithBootToDram ++
  new WithL1ICacheWays(8) ++
  new WithL1DCacheWays(8) ++
  new WithNBigCores(4) ++
  new WithCoherentBusTopology ++
  new BaseConfig
)

// Without the TileLink protocol monitors (simulation-only checkers, not
// hardware): the study's build, 3-4x faster.
class HfimQuadU54FastConfig extends Config(new WithoutTLMonitors ++ new HfimQuadU54Config)

// rocket4: HfimQuadU54FastConfig as it is, its DRAM 256 MiB at 0x80000000
// (rocket-chip's default). A 32 MiB DRAM would make the checkpoints and the
// whole-state comparisons cheaper, but zephyr_pi's devicetree would need a
// smaller RAM node, and its libc heap set-up then runs 240 cycles shorter:
// another golden (measured, 0.9.0). The checkpoints hold only the words that
// differ (PROTOCOL.md, rocket4).
class HfimRocket4Config extends Config(new HfimQuadU54FastConfig)
