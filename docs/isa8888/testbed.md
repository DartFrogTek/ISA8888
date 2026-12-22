# Testbed

The testbed holds everything a test needs apart from the emulator: the programs, their configs, card and program profiles, and disk images. It is the same for every emulator and for real DOS.

Source: [`software/testbed`](../../software/testbed). Runs in Windows PowerShell 5.1 or PowerShell 7 (Windows, Linux or macOS).

## Get the programs

```powershell
./software/testbed/fetch.ps1          # everything
./software/testbed/fetch.ps1 -List    # what is in place and what is missing
```

[`catalog.psd1`](../../software/testbed/catalog.psd1) lists every item, where it comes from and its license.

- **Downloads** (freely redistributable): DOOM shareware 1.9, Second Reality, Scream Tracker 3.21. They are cached in `cache/` and checked by SHA-256.
- **Bring your own** (not ours to hand out): Duke Nukem 3D and Rise of the Triad shareware (they come as installers), the Gravis UltraSound `ULTRASND` folder, mTCP and the NE2000 packet driver. Put the files in `byo/<id>/`, in any layout, and run `fetch.ps1` again: it finds them, checks them and copies them into place.

Everything lands in `hdd/`, which is laid out the way the runners mount it. Our own config files there (`DOOMGUS.CFG`, `DUKE3D.CFG` and so on) are tracked in git and never overwritten.

## Build a disk image

```powershell
./software/testbed/mkdisk.ps1
```

This builds `out/hdd.img`, a raw hard disk image (MBR and one FAT16 partition, 256 MB, 16 heads, 63 sectors) with the layout in [`disks/default.psd1`](../../software/testbed/disks/default.psd1): `DOOM`, `ST3`, `2NDREAL`, `DUKE3D`, `ROTT`, `NET`. It needs no emulator, so the same image works in DOSBox-X (`imgmount`), QEMU (`-hda`), 86Box, or on a real PC from a CF card or USB stick. It is a data disk: boot DOS from somewhere else.

## Profiles

- `cards/*.psd1`: one per card setup (resources, mixer levels, which runner).
- `programs/*.psd1`: one per program (how to start it, its sound setup per card).
- `testkit.ps1` reads both; the emulator runners use it.

## Regression runs on the card

`software/testbed/regress.ps1` runs a fixed set of tests on the fitted card, compares them with this PC's known-good results and says PASS or FAIL. Run it after every change to the driver, it8888ctl or `software/core`.

Run it in an elevated Windows PowerShell with DOSBox-X closed, after a full power-off and boot. One card per boot.

```powershell
cd software\testbed
.\regress.ps1 -Card fdc -Disk dos33 -DryRun   # print the steps, touch nothing
.\regress.ps1 -Card fdc -Disk dos33 -Accept   # first run: save the results as known-good
.\regress.ps1 -Card fdc -Disk dos33           # later runs: compare
```

| `-Card` | Tests |
| --- | --- |
| `fdc` | READ ID on both heads, then the whole disk against its known-good image. `-Disk` names the disk. `-WriteTest` first formats, writes and reads back one track, which **destroys that track**: scratch disks only. Needs DMA channel 2 in the allow mask. |
| `gus` | PicoGUS in GUS mode: one 8 KB and ten 512-byte DDMA uploads, first and last 16 bytes of each verified |
| `ne2k` | station address from the PROM, and a buffer RAM write and read |

Every run also checks the driver version and state, the bridges above the IT8888 (`bridge-path`, first run of a boot only) and the driver's counters for slow or refused accesses.

A result with no known-good value yet shows as NEW. Check it, then run again with `-Accept`. After a step that fails on the hardware, no later card step runs. Known-good values and logs are in `software/testbed/regress/`.

## Checking audio without listening

Record the card's line-out on the PC's line-in with `software/tools/audiocap`, and compare levels and timing between runs with `levels.ps1`.
