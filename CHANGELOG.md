# Changelog (software)

Format: [Keep a Changelog](https://keepachangelog.com/). Versions: [Semantic Versioning](https://semver.org/). Hardware revisions have their own CHANGELOG in each board folder.

## [Unreleased]

### Added
- Repository created from the research repository (DartFrogTek/PCIe-PCI-ISA): Windows 10 KMDF driver (it8888vdma) and it8888ctl, floppy driver (dftfdc), DOS tool (it8dos), portable bridge core with win32 and simulator backends, DOSBox-X bridge, testbed with card and program profiles.
- `software/emulators/dosbox-x/build.ps1`: pinned DOSBox-X submodule, hook patch, bridge copy and build in one step.
- `software/testbed/fetch.ps1` and `catalog.psd1`: downloads redistributable test programs, checks SHA-256, and takes "bring your own" files for the rest.
- `software/testbed/mkdisk.ps1`: raw FAT16 hard disk image from a disk profile, without an emulator.
- CI: core tests, DOSBox-X patch check, disk image check, PowerShell parse check.
- `software/core/hw/vdma8237.c`: the 8237 shadow as portable core code, with host tests. The Windows driver and the DOS tool use it in place of their own copies.
- it8888vdma config lock for the ASMedia ASM1083/1085: behind that bridge a config cycle on the IT8888's bus after card I/O freezes the PC, so from the first card access the driver answers IT8888 config reads from a copy and refuses config writes that would change something (error 22). it8888ctl `bridge-reset` recovers config access with a secondary bus reset; `safety cfglock=auto|off|on` sets the mode. The driver now also fills in GET_INFO's bus, device and function. See `docs/isa8888/asm1083.md`.
- it8888vdma slow decode behind the ASMedia ASM1083/1085: the freeze there comes from IT8888 I/O windows (58h-6Ch) set to fast DEVSEL decode, so behind that bridge the driver writes every enabled fast window as slow. The config lock is no longer closed in `auto` mode. `it8888ctl safety` shows the count (`docs/isa8888/asm1083.md`, "Root cause").
- it8888ctl `bridge-path` (read-only) and `bridge-open`: find the bridges between bus 0 and the IT8888 and open the 8000h-8FFFh I/O window where needed, for PCIe-to-PCI adapters other than the IT8893, first the ASMedia ASM1083 ([docs](docs/isa8888/asm1083.md)). The setup scripts use `bridge-open` in place of `bridge-iowin 0 28 3` + `bridge-iowin 3 0 0`.
- IOCTL contract version 1: `IOCTL_IT8888_GET_VERSION`. The win32 backend refuses a driver built for an incompatible contract; `it8888ctl version` shows both sides.
- `software/core/fdc`: floppy controller logic (geometry, C/H/S, command bytes, result checks) as portable core code, with host tests. The dftfdc driver and it8888ctl's `fdc-read` and `fdc-image` use it in place of their own copies; the driver gains the 360K-in-a-360K-drive (250 kbps) and 320K geometries, and `fdc-read` the 320K ones.
- `software/core/hw/ddma.c` and `hw/safety.c`: the IT8888 DDMA register writes and request checks, and the hang rules (rule 6, slow-access latch and gate, the channel allow mask, no reads of a live window) as portable core code, with host tests. it8888vdma, dftfdc and it8dos build their DDMA writes from it in place of their own copies; it8888vdma's rule 6 and slow-access decisions come from it.
- `software/core/hw/it8888_cfg.c`: IT8888 and PCI bridge config values (command bits, default init, DDMA window bases, positive decode words, bridge I/O window) as portable core code, with host tests. it8888vdma, dftfdc and it8dos use it in place of their own copies.
- `software/core/hw/service_hw.c` and the platform contract (`include/isa8888/platform.h`): the service contract (`isa8888_backend`) straight on the hardware, for DOS and later Linux, with no driver. Each call makes the same bus cycles as the Windows backend plus it8888vdma for that call (checked over 60 million random calls against that code). Host tests, also built as 16-bit DOS code. Its first user is it8dos `gusup`.
- `software/drivers/dos/it8dos/build.ps1`: builds it8dos from PowerShell; asks for the Open Watcom folder (default `tools\watcom`, ignored by git) and downloads Open Watcom there if it is missing.
- it8dos `path`, `gussetup`, `gusup` and `clock`: the PCI path to the IT8888 and its GUS set-up, the once-per-boot set-up Windows does before a GUS run, one GUS DRAM upload by DDMA through `service_hw` with a read-back of every byte, and a check of the PIT microsecond clock. Not yet run on the card.
- `software/emulators/dosbox-x/run/dev_floppy.ps1`: the real floppy on the card in DOSBox-X as drive A:, read-only; `-Image`/`-Last` reopen an image with no card access.
- it8dos `-sim[:mode]`: runs `path`, `gussetup` and `gusup` on a simulated root port, IT8893, IT8888 and GF1, so they can be tested in DOSBox or DOSBox-X with no card; modes `ok`, `notc`, `nocard`, `gone`, `slow`. it8dos also runs several commands in one go joined by ` + `.
- DOSBox-X `[isa8888] card = fdc`: the floppy drive on the card's FDC as a read-only A: that DOSBox-X reads from the real disk while it runs, a track at a time (`glue/isa8888_fdc.cpp`, `ISAFLOP.COM` on Z: to re-read a swapped disk, `/U` to unmount, `/S` for counters). `dev_floppy.ps1` now does this by default; the whole-disk image is `-Snapshot`, and `-Sim <img>` runs it with no card. Not yet run on the card.
- `software/core/cards/isa8888_floppy.c`: reads a real floppy sector by sector through the service contract with it8888ctl fdc-image's sequence (one-track cache, retries, 360K/1.2 MB detection, 320K from the boot sector, motor off when idle, stop on any slow access). The contract gains ISA->RAM DDMA (`dma_read`, `dma_isa_offset`, `ddma_arm_read`), and the win32 backend implements it on channel 2. `backends/sim/isa8888_fdc_sim.c` is a simulated FDC and drive for it, used by the new `test_floppy` host tests.

### Changed
- it8888vdma README: one command to rebuild, test-sign and reinstall (`install_rebuild_it8888vdma_signed.ps1`), with the reboot and binding checks.
- `dev_gus_doom.ps1` plays Doom music by default; `-NoMusic` turns it off (was `-Music` to turn it on). Without a patch set it plays sound effects only and says so.
- Scripts run in Windows PowerShell 5.1 as well as PowerShell 7; the docs no longer ask for `pwsh`.
- `pgus_set_gus_mode_safe.ps1` now runs `pgus_set_sb_mode_safe.ps1 -BackToGus`, which checks the boot first. The old version re-ran the bridge setup on a boot that was already set up and froze the PC (2026-12-15).

### Changed
- it8888ctl `aspm` and `ddma-precheck` use the root port above the IT8888 when no `rp=` is given (was 0:28.3); the precheck decodes an ASM1083 in place of the IT8893.

### Fixed
- it8dos `build.ps1` left Open Watcom on PATH in the PowerShell window, so a later `run_tests.ps1` there compiled with Watcom's `cl.exe` and failed. It now puts the environment back, and `run_tests.ps1` ignores Watcom's `cl`.
- `service_hw` took a clock read lower than the one before as a 32-bit wrap and moved its time 71 minutes ahead; it now keeps the earlier time unless the step back is more than half the range. The it8dos PIT clock no longer steps back one tick (55 ms) when the counter reloads before the timer interrupt shows (seen in DOSBox with `-sim`).
- it8dos wrote byte and word config registers as a read-modify-write of the whole dword, which wrote the status half of 04h back and cleared its error bits. It writes the byte or word lane only now, as the Windows driver does.
- it8dos wrote the IT8888 command register back as FFFFh when its read returned all ones (device not answering). It now stops the init there, as the Windows driver does.
- it8dos wrote DDMA command 04h for ISA to RAM (8237 "controller disable", which stopped the first Windows floppy read after 1-2 bytes) and 08h for RAM to ISA (compressed timing). It writes 00h now, as the Windows driver does.
- it8dos: channel 5 and 7 address and count writes to the 8237 shadow were dropped (old 16-bit decode). Fixed by moving to the core copy, which has the driver's decode.
- The run scripts looked for `it8888ctl_dev.exe`, which this repository never builds, so their driver-state check before and after a run was skipped without a word. They use the built `it8888ctl.exe` now.
- `fetch.ps1` used a .NET call that only PowerShell 7 has; it failed on Windows PowerShell 5.1 at the first unpack.
