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

`[isa8888] card = fdc` turns the floppy drive on the card's FDC (87F0h) into a read-only A: in DOSBox-X. There is no image file: each sector DOS asks for is read from the disk at that moment, a track at a time, over DDMA channel 2 (`software/core/cards/isa8888_floppy.c`, it8888ctl fdc-image's proven sequence). DOSBox-X waits while the card reads: about 4 s for the first read, then about 0.3 s per new track. A sector that keeps its CRC error after the retries reaches DOS with the bytes as read, and the DOSBox-X log names it.

Once per boot, set the FDC's window: `it8888vdma\tests\dev_fdc_readid.ps1` (channel 2 must be in the driver's allow mask: `set_channel_mask.ps1 -Mask 0x0E`, then a power-off). Then `run\dev_floppy.ps1` starts DOSBox-X with `conf\fdc-live.conf`, mounts A: and lists it. In DOSBox-X, `ISAFLOP` reads a swapped disk, `ISAFLOP /U` unmounts and `ISAFLOP /S` shows the read counters.

`.\dev_floppy.ps1 -Sim <file.img>` runs the same path on a simulated FDC that holds an image, with no card and no driver.

## Without the card

`sim\simrun.ps1` runs a program on the simulated card with the `-SimOnly` build, for work on the bridge without hardware.
