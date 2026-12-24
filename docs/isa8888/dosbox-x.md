# DOS games on the real card through DOSBox-X

DOSBox-X runs the game; the ISA8888 bridge passes the game's port I/O, DMA and IRQs for one card to the real ISA card through the Windows driver.

Source: [`software/emulators/dosbox-x`](../../software/emulators/dosbox-x).

## Build

Needs Git and Visual Studio 2022. The scripts run in the Windows PowerShell 5.1 that comes with Windows, or in PowerShell 7. From the repo root:

```powershell
.\software\emulators\dosbox-x\build.ps1
```

If Windows refuses to run scripts, use `powershell -ExecutionPolicy Bypass -File software\emulators\dosbox-x\build.ps1`, or allow local scripts once with `Set-ExecutionPolicy -Scope CurrentUser RemoteSigned`.

It checks out DOSBox-X at the pinned commit as the submodule `software/emulators/dosbox-x/upstream` (adding it on the first run), applies `patches/dosbox-x-hooks.patch`, copies the bridge in, and builds `upstream\bin\x64\Release SDL2\dosbox-x.exe`.

- `-SimOnly` builds a DOSBox-X that can only use the simulated card (no driver code at all) into `bin\x64\SimOnly\`.
- `-NoBuild` stops after copying, for building another way. `build.sh` does the same from Git Bash, MSYS2 or Linux.

## Run

1. Install and bring up the card ([driver](windows-driver.md), [bring-up](bring-up.md)).
2. Get the test programs: `.\software\testbed\fetch.ps1` ([testbed](testbed.md)).
3. Run one of the runners in `software\emulators\dosbox-x\run`, elevated:

| Runner | Card | Example |
| --- | --- | --- |
| `dev_gus_doom.ps1` | PicoGUS in GUS mode | `.\dev_gus_doom.ps1` (music on; `-NoMusic` for effects only) |
| `dev_sb.ps1` | PicoGUS in Sound Blaster mode | `.\dev_sb.ps1 -Game duke3d` |
| `dev_ne2k.ps1` | NE2000 | `.\dev_ne2k.ps1` |
| `run_test.ps1` | any card and program profile | `.\run_test.ps1 -Program doom -Card sb20-picogus` |
| `dev_floppy.ps1` | the floppy drive on a DTK PII-101 FDC | `.\dev_floppy.ps1` (live A:), `-Snapshot` (whole-disk image first) |

Each runner checks the card and driver state before it starts DOSBox-X and writes its log and trace into `software\testbed\hdd`.

The `[isa8888]` settings are documented in [`glue/isa8888.conf.example`](../../software/emulators/dosbox-x/glue/isa8888.conf.example).

## The real floppy as A:

`[isa8888] card = fdc` turns the floppy drive on the card's FDC (87F0h) into a read-only A: in DOSBox-X. There is no image file: each sector DOS asks for is read from the disk at that moment, a track at a time, over DDMA channel 2 (`software/core/cards/isa8888_floppy.c`, it8888ctl fdc-image's proven sequence). A program that reads waits for it as on a real PC, about 4 s for the first read, then about 0.3 s per new track, and sound, timer and keyboard interrupts go on meanwhile (`fdc background = false`: all of DOSBox-X waits). A sector that keeps its CRC error after the retries reaches DOS with the bytes as read, and the DOSBox-X log names it.

Once per boot, set the FDC's window: `it8888vdma\tests\dev_fdc_readid.ps1` (channel 2 must be in the driver's allow mask: `set_channel_mask.ps1 -Mask 0x0E`, then a power-off). Then `run\dev_floppy.ps1` starts DOSBox-X with `conf\fdc-live.conf`, mounts A: and lists it. In DOSBox-X, `ISAFLOP` reads a swapped disk, `ISAFLOP /U` unmounts and `ISAFLOP /S` shows the read counters.

`.\dev_floppy.ps1 -Sim <file.img>` runs the same path on a simulated FDC that holds an image, with no card and no driver.

## A sound card and the real floppy together

With two ISA8888s in the PC ([testbed](testbed.md#two-isa8888-cards-in-one-pc)), one DOSBox-X can use a sound or network card on one and the real floppy as A: on the other. Passed on the M93p on 2026-12-23: Doom with sound and music on a PicoGUS in GUS mode, with a 360K disk as A:. Sound Blaster mode with the floppy has run on simulated cards only, the NE2000 with it not at all.

Set up each card once per boot, then name both:

```powershell
# in software\drivers\windows\win10-kmdf\it8888vdma\tests
.\dev_fdc_readid.ps1 -Slot asm1083
# in software\emulators\dosbox-x\run
.\dev_gus_doom.ps1 -Slot it8893 -FloppySlot asm1083
```

`dev_sb.ps1` and `dev_ne2k.ps1` take `-FloppySlot` too. In a conf file the same is `card = gus`, `slot = it8893`, `floppy = true` and `fdc slot = asm1083`.

- The two are different ISA8888s, except for a PicoGUS in GUS mode ([below](#both-cards-on-one-isa8888)). If the floppy can't start, the DOSBox-X log and `ISAFLOP` say why, and the other card runs without it.
- Music goes on while a program waits for the floppy, as on a real PC. Passed on the M93p on 2026-12-23: Scream Tracker kept playing through 6 reads of A:. The exceptions: DOSBox-X's own shell commands (`dir a:`) and the first mount make all of DOSBox-X wait, a program that plays its sound from its main loop instead of from interrupts falls silent during the wait, and in V86 or protected mode (Windows 3.x) all of DOSBox-X still waits. `ISAFLOP /S` shows how many waits were of each kind.
- A sound card and the NE2000 together: only a PicoGUS in GUS mode, with all three cards on one ISA8888 ([below](#three-cards-on-one-isa8888)).

### Both cards on one ISA8888

A PicoGUS in GUS mode and the floppy controller can sit on one ISA8888, through a [backplane](testbed.md#two-cards-on-one-isa8888). Name the same card twice:

```powershell
# in software\emulators\dosbox-x\run, after a full power-off (or after one_card.ps1 in the same boot)
.\dev_gus_doom.ps1 -Slot asm1083 -FloppySlot asm1083
```

Passed on the M93p on 2026-12-23, behind the ASM1083: Doom with 6849 DMA uploads, and Scream Tracker playing through floppy reads (4180 PicoGUS accesses while the floppy's DMA ran), slowest access 29 us. Uploads during floppy reads passed too: `-App gusflop` added to the command above reads a 360K disk twice, the second time with DMA uploads from a timer interrupt. All 80 track sides were the same, 2043 uploads had no wrong byte in the 16 checked of each, and 80 of them waited for a floppy track (0.34 s on average, longest 0.4 s).

- The script's card setup opens a window for each card. It needs channels 1 and 2 (`it8888ctl channels 1,2 save`). A boot set up for the PicoGUS or the floppy alone is refused.
- One DMA channel is armed at a time. A sound upload that comes during a floppy track waits for the end of the track, up to about 0.5 s. Since 2026-12-23 the game runs on meanwhile and sees the upload as still running. It waits too only when it does something that needs the upload: a write to GF1 register 41h, 42h or 4Ch, a new setup of the DMA channel, a read or write of the card memory the upload fills, or the start of a voice that plays from it. Sounds already in the card play on. Passed on the M93p on 2026-12-23 with the `gusflop -Net` test below: 80 uploads waited for a track (0.36 s on average, longest 0.48 s), the game waited for none of them, and DOSBox-X ran at 96% of real time, against 72% before. No byte was wrong, and 521 of 521 pings were answered, against 227 in the slower run. `-UploadWait` runs the old way.
- The game's port accesses to the PicoGUS go on while a track comes in, at least 20 us apart, because port reads back to back during floppy DMA twice timed out behind the ASM1083.
- A slow access on either card stops both. The DOSBox-X log ends with a line that counts the turns and the waits.
- Not for Sound Blaster mode (its DMA channel stays armed for the whole session) or for the NE2000 without the PicoGUS: those need a second ISA8888 for the floppy.

### Three cards on one ISA8888

An NE2000 can join the PicoGUS and the floppy controller on the backplane, at 300h and IRQ 3. Add `-Net`:

```powershell
# in software\emulators\dosbox-x\run, after a full power-off, with the network cable in
.\dev_gus_doom.ps1 -App gusflop -Net -Slot asm1083 -FloppySlot asm1083   # the test
.\dev_gus_doom.ps1 -Net -Slot asm1083 -FloppySlot asm1083                # Doom, with the packet driver loaded
```

Passed on the M93p on 2026-12-23, behind the ASM1083, with an Edimax EN-2000PXA in 8-bit mode. While the second read of a 360K disk ran, `gusflop` made 2049 DMA uploads and sent 227 pings of 1000 bytes. All 80 track sides were the same, every ping was answered with every byte right, and no upload had a wrong byte in the 16 checked of each. The network card was used 30456 times while the floppy's DMA ran. 80 uploads waited for a floppy track (0.34 s on average, longest 0.4 s). Doom with the packet driver loaded ran in the same boot, with 5360 uploads.

- The card setup opens a third window, 300h-31Fh. A boot set up without it is refused, also one set up by `one_card.ps1`.
- `N:` in the guest is `software\testbed\hdd\net`: the packet driver (INT 60h) and mTCP. It needs `NE2000.COM` and `DHCP.EXE` there.
- With `-Net`, `gusflop` first gets an address by DHCP. During the second read of the disk it also pings the gateway ten times a second with 1000 bytes and compares every byte that comes back.
- Network accesses wait for the end of a PicoGUS upload, and are at least 20 us apart while a floppy track comes in.
- In a conf file: `net = true`, with `net base` (default 300) and `net irq` (default 3), next to `card = gus` and `floppy = true`.

### A 16-bit NE2000 in an 8-bit slot

A Realtek RTL8019 type card checks the slot width at reset. In an 8-bit slot it moves only bytes and has 8 KB of buffer RAM instead of 16 KB. DOS packet drivers expect a 16-bit card, so the bridge shows them one: it moves each word as two bytes and keeps the receive ring inside the 8 KB. `ne2k bus = auto` (the default) finds the width from the card's PROM; `8` and `16` set it by hand. Passed on the M93p on 2026-12-23 with DHCP, the pings above and a TELNET session to telehack.com (`dev_ne2k.ps1 -Internet`).

If DHCP stops at once with only its version text, look at `software\testbed\hdd\net\MTCP.CFG`: it needs the line `PACKETINT 0x60`. The scripts write a new file when that line is missing.

## PicoGUS uploads while the game runs

A 512-byte GUS upload takes the card about 4 ms, and Doom sends about 83 a second. With `gus upload background = true` (the default) the game runs on during each one, as with a real UltraSound, and gets its interrupt at the end. The card itself sees the same accesses in the same order: between the start and the end of an upload only the bridge's own check for the end reaches it. The game's card writes in that time are held and sent at the end, and a card read waits for the end.

- The first 32 uploads of a run always make DOSBox-X wait, so that each step is on disk in the trace file before the next.
- The DOSBox-X log ends with a line that counts the background uploads, how many the game had to wait for and for how long.
- `.\dev_gus_doom.ps1 -UploadWait` runs the old way, for a comparison.
- Passed on the M93p on 2026-12-23: 7755 uploads in one Doom run, none without terminal count, no slow access. The effects sounded better than before. How far DOSBox-X ran behind real time in play, one run of about 90 s each:

| | typical | 1 in 10 worse than | worst |
|---|---|---|---|
| Game waits (`-UploadWait`) | 20 ms | 45 ms | 110 ms |
| Game runs on | 6 ms | 21 ms | 90 ms |

## Without the card

`sim\simrun.ps1` runs a program on the simulated card with the `-SimOnly` build, for work on the bridge without hardware.
