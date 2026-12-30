# software/core

Portable C99, MIT licensed. Everything about the IT8888, the ISA bus and the cards that more than one platform or emulator needs lives here, so it is written, tested and fixed once.

```
core/
  include/isa8888/  headers for hw/ and fdc/ code (types.h, vdma8237.h, fdc.h,
               ddma.h, safety.h, it8888_cfg.h, pci_path.h, aspm_auto.h, platform.h,
               service_hw.h, setup.h, recover.h)
  hw/          hardware logic shared by the drivers; only service_hw does I/O,
               through the platform contract
    vdma8237.c   the 8237 shadow (Windows driver, DOS tool)
    ddma.c       DDMA window writes (arm, finish), request checks, window
                 config word, read and unmask rules (all three drivers)
    safety.c     rule 6 and slow-access decisions, no clock (Windows driver)
    it8888_cfg.c config values: command bits, default init, DDMA window
                 bases, positive decode words and their match, bridge I/O
                 window (all three, DOSBox-X glue)
    pci_path.c   the bridges above the IT8888: the walk, the bridge right
                 above it, names, subtractive decode, window decode, what a
                 bridge needs for the alias block, alias choice, ASM1083 slow
                 decode (it8888vdma, it8888ctl bridge-*, it8dos path/gussetup)
    aspm_auto.c  when to turn PCIe ASPM off and back on for the card's link:
                 the two times and what blocks a switch, no clock (it8888vdma)
    setup.c      one setup per boot for every card: the port windows, the
                 order of the steps, and whether a boot had it already; the
                 caller does each step (it8888ctl setup, it8dos setup)
    recover.c    back to a clean IT8888 without a power-off: link reset, bridge
                 registers, bus reset, one read (it8888vdma; later it8dos)
    service_hw.c the service contract (isa8888_backend) straight on the
                 hardware through the platform contract: the bus cycles of
                 the Windows backend plus it8888vdma, with no driver (it8dos
                 gusup and test; later Linux)
  fdc/         floppy controller logic with no I/O: geometry, C/H/S, command
               bytes, result checks (dftfdc driver, it8888ctl, core floppy)
  cards/       card-level logic: Sound Blaster, GUS and NE2000 stream mapping,
               IRQ synthesis, the DDMA rules on the guest side (isa8888_bridge);
               a real floppy drive read, written and formatted through the
               service (isa8888_floppy: it8888ctl fdc-*, DOSBox-X card = fdc, fd8888);
               the GF1 and PicoGUS registers, DRAM peek/poke and the GUS DDMA
               upload sequence (isa8888_gf1: it8888ctl gus-*/pgus-*, it8dos
               gusup; the bridge takes its register layout from it); an NE2000's
               address and buffer RAM (isa8888_ne2k: it8dos test); sending and receiving
               with it (isa8888_nic: the DOS packet driver ne8888); a SCSI card and
               the disk on it (isa8888_scsi, isa8888_scsi_disk: DOSBox-X, hd8888); a disk on an IDE
               port (isa8888_ide, isa8888_ide_disk); an Ortec card that the
               user names, because it cannot be found (isa8888_ortec: it8888ctl setup, it8dos cards); the PC around a
               sound card on real DOS: shadow 8237, interrupts (isa8888_dosfront: gus8888)
  backends/    implementations of the service contract (isa8888_backend in
               cards/isa8888_bridge.h)
    win32/     user mode on Windows: IOCTLs to it8888vdma.sys
    sim/       a simulated IT8888 and PicoGUS, no hardware
  tests/       host tests: run_tests.ps1 (any OS) or run_tests.sh
```

`hw/` and `fdc/` files include their headers by relative path, so a consumer can compile one into its own source file without new include paths. The drivers and tools all do this (`it8888vdma/driver/vdma8237.c`, `ddma.c`, `it8888_io.c` and `it8888_pci.c`, `dos_vdma.c`, `dos_ddma.c`, `dos_pci.c` and `dos_svc.c`, `dftfdc/driver/fdc_media.c`, `it8888_ddma.c` and `it8888_io.c`, `it8888ctl.c`), which keeps their build scripts unchanged.

## Contracts

| Contract | Where | Version | Implemented by |
| --- | --- | --- | --- |
| Service: what card logic needs (port I/O, DMA buffer, DDMA arm/finish, time) | `struct isa8888_backend` in `cards/isa8888_bridge.h` | 0.1 | `backends/win32`, `backends/sim`, `hw/service_hw.c` |
| Platform: what hardware code needs from the machine to touch the IT8888 itself (port I/O, IT8888 config space, a microsecond clock, a DMA buffer below 16 MiB) | `struct isa8888_platform` in `include/isa8888/platform.h` | 0.1 | it8dos (`dos_svc.c`); planned: Linux |

Contracts stay at 0.x, open to change, until a second implementation has used them.

## Rules

- C99 and fixed-width types. No OS headers outside `backends/`, no globals: state lives in a struct the caller owns.
- Code meant for drivers (the planned `hw/` and `fdc/`) uses no malloc and no floating point, and must also build as 16-bit real-mode DOS with Open Watcom: no 64-bit math on hot paths, time as 32-bit ticks with wraparound.
- Every file starts with `/* SPDX-License-Identifier: MIT */`.

## Planned extraction from the drivers

The Windows drivers still carry their own copies of the IT8888 code. They move here one step at a time, each built and tested on hardware before the next:

1. `hw/vdma8237.c`: the 8237 shadow. Done: it8888vdma and it8dos call it. Checked against the old driver code over a million random port accesses, the tests pass built as 16-bit DOS code with Open Watcom, and on hardware (2026-12-15) the rebuilt driver passed the shadow checks and ran GUS Doom with 1,255 DDMA uploads.
2. `fdc/`: floppy controller logic. Code done and the drivers build on Windows (2026-12-15); waiting on a floppy run: the dftfdc driver and it8888ctl's `fdc-read`/`fdc-image` call it instead of their own copies. The driver was checked against its old code over 200,000 random command sequences on a simulated controller (every port write, delay and result identical). Adds the 360K-in-a-360K-drive (250 kbps) and 320K geometries to the driver, which it8888ctl already had.
3. `hw/ddma.c` and `hw/safety.c`: DDMA arm/finish and the hang rules. Done, on hardware 2026-12-15: the rebuilt it8888vdma ran GUS Doom with 1,116 DDMA uploads, 0 fallbacks to PIO, 0 slow accesses. it8888vdma, dftfdc and it8dos build their DDMA writes from core, and it8888vdma takes its rule 6 and slow-access decisions from it. it8888vdma was checked against its old code over 1.5 million random steps (arm, start, finish, poll, raw window access, port I/O, rule 6 checks, safety settings, with slow accesses and config read failures) in five settings of its safety switches: every port access, config cycle, trace entry and result identical. dftfdc: identical over 300,000 random arms. it8dos: identical except the command byte, now 00h as in Windows (was 04h/08h).
4. `hw/it8888_cfg.c`: default init and I/O windows. Done, on hardware 2026-12-15: the rebuilt it8888vdma ran its init and GUS Doom with 1,299 DDMA uploads, 0 fallbacks to PIO, 0 slow accesses. it8888vdma, dftfdc and it8dos take their config values from core. Each was checked against its old code over 300,000 random calls (command bits, default init, DDMA bases, bridge window, FDC decode) with failing and all-ones config reads: every config cycle and result identical, except that it8dos now refuses to write the command register back when it reads all ones, as Windows does.
5. `hw/service_hw.c`: the service contract directly on `hw/`, so DOS and later Linux need no IPC. Code done (2026-12-15); its first user, it8dos `gusup` (a GUS DDMA upload from real DOS), has not run on the card, but `it8dos test` passed there on 2026-12-24 (floppy reads and GUS uploads by DMA, stop at the first slow access added): a program that fills in `isa8888_platform` (port I/O, config space, clock, DMA buffer) gets an `isa8888_backend` that makes, call for call, the bus cycles of `backends/win32` plus it8888vdma with its default switches: rule 6 guard read and gate, settle reads, mask 04h at finish, the 20 config retries, the 54h clear, the channel allow mask and port allowlist. Checked against that code itself (the win32 backend over the driver's DDMA, port and config code, with a mock bus) over 60 million random calls in 1,200 runs, with slow and failing accesses and a device that stops answering: every bus cycle and result identical. Of six planted changes, five were caught; the sixth changes nothing a bus can see. Two differences, on purpose: the watchdog runs when the owner calls `isa8888_svc_poll()` (no thread), and after `stop_all` every call is refused, also without a guard port. Default init at open is optional and matches `It8888ApplyDefaultInit` (300,000 random runs). The Windows driver is unchanged. The host tests also pass built as 16-bit DOS code.
6. `cards/isa8888_floppy.c` writes too (2026-12-20): format, write, read back, write protect. it8888ctl's four floppy commands are now thin wrappers on it (no FDC code of their own left). Dry runs on the simulated FDC: a whole disk read byte for byte, written and verified, write protect refused, a slow access stops everything. Waiting on a run on the card.
7. `hw/pci_path.c` (2026-12-20): the bridge walk and the ASM1083 rules, from it8888ctl, it8888vdma and it8dos. Checked against the three old copies over 200,000 random topologies (the walk, the bridge right above the IT8888, the ASM1083 test) and random window writes (slow decode): identical. it8dos gussetup now also turns off ISA Enable, skips the window on a subtractive bridge and writes the GUS windows as slow decode behind an ASM1083, as Windows does (new `-sim:asm` mode; tried in DOSBox-X). Waiting on a run on the card.
8. `cards/isa8888_gf1.c` (2026-12-20): GF1 register access, DRAM peek/poke, voice stop, PicoGUS control port, and the GUS DDMA upload (arm, kick, wait off the bus, poll 41h for TC, finish). it8888ctl's 34 GUS and PicoGUS helpers and it8dos gusup use it. Checked: every it8888ctl GUS command makes the same port accesses as before on the simulated card, and the upload matches gusup's old code over 300,000 random runs (TC, no TC, slow reads, failed writes, a watchdog finishing first). One change on purpose: `gus-dram-dump`, `ddma-step-test` and the landing tests put DRAM address bits 23-16 in 44h's high byte, the layout confirmed on the PicoGUS; their old helper put them in the low byte, which only matters at 64 KB and above. Waiting on a run with the PicoGUS.
