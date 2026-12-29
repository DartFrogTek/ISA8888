# DOSBox-X bridge

Passes one ISA card's port I/O, 8237 DMA and IRQ from a game running in DOSBox-X to the real card behind the ISA8888, through the Windows driver. With `card = fdc` it instead makes the floppy drive on the card's FDC a read-only A: that DOSBox-X reads from the real disk as it runs (`run/dev_floppy.ps1`). With `floppy = true` it does both, each on its own ISA8888, or a PicoGUS and the floppy on one. Build and run: [docs/isa8888/dosbox-x.md](../../../docs/isa8888/dosbox-x.md).

| Path | What | License |
| --- | --- | --- |
| `upstream/` | DOSBox-X submodule at `05b0cfa68f9a95aacc0d462e96e3911cd597c98d`, added by `build.ps1` on first run | GPL-2.0-or-later |
| `patches/dosbox-x-hooks.patch` | 4 hooks: `[isa8888]` config section, device init, build lists | GPL-2.0-or-later |
| `patches/dosbox-x-fdc.patch` | build lists for `card = fdc` (applied after the hooks, also to trees patched earlier) | GPL-2.0-or-later |
| `patches/dosbox-x-scsi.patch` | build entries for the disk on a SCSI card | GPL-2.0-or-later |
| `patches/dosbox-x-cdrom.patch` | `IMGMOUNT` takes `ISA8888-CD`, the CD-ROM drive on the real card | GPL-2.0-or-later |
| `patches/dosbox-x-core.patch`, `patches/dosbox-x-share.patch`, `patches/dosbox-x-pair.patch`, `patches/dosbox-x-bootcard.patch`, `patches/dosbox-x-legacyboot.patch` | build lists for the IT8888 config values and for two cards on one ISA8888, and the hooks for `boot card` and the PicoMEM | GPL-2.0-or-later |
| `glue/isa8888.cpp` | DOSBox-X side: config, I/O handlers, DMA channel, PIC, 1 ms tick | GPL-2.0-or-later |
| `glue/isa8888_fdc.cpp` | `card = fdc`: the real floppy as A: (a DOSBox-X disk), `ISAFLOP.COM` on Z: | GPL-2.0-or-later |
| `patches/dosbox-x-screen.patch` | one hook after each picture, for `screen = picogfx` | GPL-2.0-or-later |
| `glue/isa8888_picogfx.cpp`, `glue/picogfx/` | `screen = picogfx`: the DOS screen on a PicoGFX's own monitor; the headers are copies from the PicoGFX-ISA repository | GPL-2.0-or-later |
| `glue/isa8888_scsi.cpp` | the disk on a SCSI card, `ISASCSI.COM` | GPL-2.0-or-later |
| `glue/isa8888_cd.cpp` | the PicoGUS's CD-ROM drive for DOSBox-X's MSCDEX | GPL-2.0-or-later |
| `software/core/cards`, `software/core/backends` | all bridge logic, copied into `upstream/src/hardware` by `build.ps1` | MIT |
| `software/core/cards/isa8888_floppy.c`, `fdc/`, `backends/sim/isa8888_fdc_sim.c` | the floppy reader and its simulated FDC, copied into `upstream/src/hardware/isa8888core` | MIT |
| `conf/` | DOSBox-X configs used by the runners | MIT |
| `run/` | runners for GUS, Sound Blaster, NE2000 and any profile | MIT |
| `sim/` | simulator-only runs and the fake it8888ctl build | MIT |

`COPYING` is the GPL v2 text that covers `glue/` and `patches/`.
