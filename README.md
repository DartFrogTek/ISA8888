# ISA8888
👷‍🚧🏗️👷‍WIP👷‍🏗️🚧👷‍

A real ISA bus, with ISA DMA, on a modern PC.

The ISA8888 are PCIe and PCI cards built around the ITE IT8888 PCI-to-ISA bridge, PCIe version includes an ASM1083 PCIe-to-PCI bridge on the card.
The PCI Behind a PCIe-to-PCI bridge it gives a current Windows 10 machine a working 8/16-bit ISA slot.
Sound cards (Sound Blaster, Gravis UltraSound, via PicoGUS), floppy controllers and NE2000 network cards have been run on it, including bus-master DMA, from Windows tools and from DOS games running in DOSBox-X.

![ISA8888 PCI](ISA8888_PCI_FrontBack.png)
![ISA8888 PCIe](ISA8888_PCIe_FrontBack.png)

---


[![PCIe to PCI to ISA: PicoGUS playing PCM audio on Windows 10](docs/images/thumbnail.png)](https://youtu.be/vemvmwXZD8I?t=32)

**Status:** prototype hardware (isa8888-rev0) and a working Windows 10 driver. Software is at `v0.x`: interfaces can still change. Development history is in the [research repository](https://github.com/DartFrogTek/PCIe-PCI-ISA) and on [Vogons](https://www.vogons.org/viewtopic.php?t=111221).

## What is here

| Folder | What it holds | License |
| --- | --- | --- |
| [`hardware/`](hardware) | Board designs (KiCad), one folder per board and revision | CERN-OHL-P v2 |
| [`software/core/`](software/core) | Portable C99 core: card logic and bridge backends, shared by every driver and emulator | MIT |
| [`software/drivers/`](software/drivers) | OS drivers: Windows 10 (KMDF), DOS | MIT |
| [`software/emulators/`](software/emulators) | Emulator bridges: DOSBox-X today | glue and patches: the emulator's license (GPL-2.0-or-later for DOSBox-X) |
| [`software/testbed/`](software/testbed) | Test programs, disk images and card profiles, the same for every emulator and real DOS | MIT |
| [`software/tools/`](software/tools) | Host tools (audio capture and level analysis) | MIT |
| [`docs/isa8888/`](docs/isa8888) | Using the card: build, install, run | |
| [`docs/dev/`](docs/dev) | Design notes and the DDMA rules | |
| [`docs/reference/`](docs/reference) | Datasheets, pin maps, specifications | their owners' terms |

## Getting started

1. [Build and install the Windows 10 driver](docs/isa8888/windows-driver.md) (test-signing mode).
2. [Bring up the card](docs/isa8888/bring-up.md) with `it8888ctl`.
3. [Run DOS games on the real card through DOSBox-X](docs/isa8888/dosbox-x.md).
4. [Use the testbed](docs/isa8888/testbed.md) to fetch test programs and build disk images.

What works with which board revision: [compatibility](docs/isa8888/compatibility.md).

## Contributing

See [CONTRIBUTING.md](CONTRIBUTING.md). Card reports ("card X works / fails on board Y") are welcome as issues.

## AI Disclosure

See [AI_Disclosure.md](AI_Disclosure.md).
