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

## Checking audio without listening

Record the card's line-out on the PC's line-in with `software/tools/audiocap`, and compare levels and timing between runs with `levels.ps1`.
