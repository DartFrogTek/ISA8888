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

Run it in an elevated Windows PowerShell with DOSBox-X closed, after a full power-off and boot. Since 2026-12-24 one run tests every fitted card. It passed four times that day on the M93p with a floppy controller, a PicoGUS and an NE2000 behind the ASM1083: twice after a power-off, once after three `recover.ps1` resets in the same boot, and once after sleep. A fifth run with `-WriteTest` passed too: one track formatted, written and read back, and the whole disk the same as before. After sleep, run `recover.ps1` instead of powering off.

```powershell
cd software\testbed
.\regress.ps1 -Disk dos33 -DryRun         # print the steps, touch nothing
.\regress.ps1 -Disk dos33 -Accept         # first run: save the results as known-good
.\regress.ps1 -Disk dos33                 # later runs: compare
.\regress.ps1 -Card fdc,gus -Disk dos33   # only these cards
```

Without `-Card` it tests the cards that answer, and a card that answered at the last `-Accept` and does not now is a failure. With a floppy controller and a PicoGUS it also uses both at once (`one_card.ps1`).

| `-Card` | Tests |
| --- | --- |
| `fdc` | READ ID on both heads, then the whole disk against its known-good image. `-Disk` names the disk. `-WriteTest` first formats, writes and reads back one track, which **destroys that track**: scratch disks only. Needs DMA channel 2 in the allow mask. |
| `gus` | PicoGUS in GUS mode: one 8 KB and ten 512-byte DDMA uploads, first and last 16 bytes of each verified |
| `ne2k` | station address from the PROM, and a buffer RAM write and read |

Every run also checks the driver version and state, the bridges above the IT8888 (`bridge-path`, first run of a boot only) and the driver's counters for slow or refused accesses.

A result with no known-good value yet shows as NEW. Check it, then run again with `-Accept`. After a step that fails on the hardware, no later card step runs. Known-good values and logs are in `software/testbed/regress/`. The bridge path has one known-good value per adapter (IT8893 or ASM1083), so changing adapters is not a failure.

The `gus` run leaves ASPM off on the root port, as `dev_gus_doom.ps1` does. A reboot or `it8888ctl aspm restore` puts it back.

## One card setup per boot

Since 2026-12-24 every card script uses the same setup, `it8888ctl setup`. The first script after a power-on runs it, and the others find it done, in any order. It opens the ports of all known card types, ISA memory and the DMA buffer, then lists the cards that answer:

| ISA ports | Host ports | Cards |
| --- | --- | --- |
| 200h-27Fh | 8200h-827Fh | Sound Blaster, GUS |
| 300h-37Fh | 8300h-837Fh | NE2000, GUS |
| 380h-3FFh | 8780h-87FFh | AdLib, video, floppy controller |
| 280h-2FFh, 46E8h | 8680h-86FFh | PicoMEM, VGA switch-on port |
| 100h-107h | 8500h-8507h | VGA 102h |

A port window of the IT8888 has at most 128 ports (data sheet, config 58h-6Ch), and five are used. So the PicoGUS control port (1D0h) and the VGA's 102h do not fit together. Only a change of the PicoGUS's mode needs the control port: `pgus_set_sb_mode_safe.ps1` runs `it8888ctl setup pgus`, which opens 1D0h at 85D0h in place of 102h. It needs its own power-on.

`it8888ctl setup plan` prints the windows and touches nothing. Run a second time in one boot, `setup` writes nothing and lists the cards again. A boot set up by hand or by a script from before 2026-12-24 is refused.

Passed on the M93p on 2026-12-24 behind the ASM1083: one setup, then `regress.ps1` twice with a floppy controller, a PicoGUS and an NE2000. Not tried yet: a video card, a PicoMEM and `setup pgus`.

## Recovery without a power-off

`recover.ps1` resets the slot, the IT8888 and the ISA bus, runs the card setup again and lists the cards. It is meant for after sleep or hibernation, and for when a program ended with DMA still running (that second case has not been tried on the card). It needs driver 0.6. On 2026-12-24 it passed on the M93p behind the ASM1083 with three healthy cards, three times in a row (about 2.2 s each), and once after sleep.

**After an access that timed out** (behind the ASM1083, while the PC still runs) `recover.ps1` goes through sleep. It asks first, resets only the PCIe link, which closes the bridge, puts the PC to sleep so that the slot loses its power, and does the normal recovery after you wake it. Leave the PC asleep for at least 30 s. This passed twice on the M93p on 2026-12-24, with time-outs made on purpose, and a full `regress.ps1` passed after each. It can still freeze the PC, and the sure way stays a power-off at the wall. Without the sleep it does not work: part 2 of the test froze the PC that day, so `it8888ctl recover` alone refuses after a time-out.

`recover.ps1` needs an `it8888ctl.exe` that lists `recover [yes [force]]`. To rebuild only the tool, from `software\drivers\windows\win10-kmdf\it8888vdma` in PowerShell:

```powershell
cmd /v:on /c 'call scripts\find_vs.bat && call "!VSDEV!" && msbuild tools\it8888ctl\it8888ctl.vcxproj /t:Build /p:Configuration=Debug /p:Platform=x64 /p:SpectreMitigation=false /v:minimal'
copy tools\it8888ctl\x64\Debug\it8888ctl.exe dist\Debug_x64\
```

```powershell
cd software\testbed
.\recover.ps1 -DryRun          # print the steps, touch nothing
.\recover.ps1 -Test            # reset a healthy card, three times
.\recover.ps1 -Test -Part 2    # make one access time out, then reset: FREEZES THE PC, only for another PC or a changed reset
.\recover.ps1 -Test -Part 3    # the same time-out, then the way through sleep: passed twice, CAN FREEZE THE PC
.\recover.ps1                  # recover now; after a time-out it asks, then puts the PC to sleep
```

Parts 2 and 3 ask before they start. Save your work and close HWiNFO and similar tools first. If the PC freezes, hold the power button, switch off at the wall for 30 s, and look at the last line of `regress\runs\<time>-recover\run.log`: each line is on the disk before its step runs.

## Two ISA8888 cards in one PC

Passed on the M93p on 2026-12-23, with a floppy controller behind the ASM1083 and a PicoGUS in GUS mode behind the IT8893. `two_cards.ps1` read a 360K disk with 0 retries while the PicoGUS did DMA uploads: 50 verified, 40 of them during the read, slowest access 21 us. Only this pair, one run. For both in one DOSBox-X, see [A sound card and the real floppy together](dosbox-x.md#a-sound-card-and-the-real-floppy-together).

Each ISA8888 gets its own driver state, its own device name and its own 4 KB port block: 8000-8FFF for the first card Windows finds, 9000-9FFF for the second. Each card has its own card setup, once per boot, and its own DMA channel mask.

```powershell
# in software\drivers\windows\win10-kmdf\it8888vdma\dist\Debug_x64
.\it8888ctl.exe cards                          # number, root port, adapter, ports and channels of each card
.\it8888ctl.exe card=it8893 state              # one command on one card
.\it8888ctl.exe card=it8893 channels 1,3 save  # its DMA channels, at once and for later boots
```

- A card is named by its number, its root port (`28.3`) or its adapter (`asm1083`, `it8893`). The setup and run scripts and `regress.ps1` take the same as `-Slot`. With two cards and no name given, they stop and list the cards.
- In it8888ctl, port numbers starting with 8 always mean the named card's own block, so `in 0x8246 1` works on both cards.
- After fitting the second card, boot once so that Windows installs the driver for it, then shut down, power off and boot again before the first test. DMA tests refuse to run in the boot in which the driver was installed.
- Only allow DMA channels that a card on that ISA8888 drives: `1,3` for a PicoGUS, `2` for a floppy controller alone.
- `regress.ps1` keeps separate known-good values for the bridge path and the mask when there are two cards, because bus numbers change.
- `two_cards.ps1 -Disk <name>` reads the whole floppy on one card while the other does verified PicoGUS uploads. Run `regress.ps1` for each card first, in the same boot.
- `driver_safety_check.ps1` always tests the first card.
- If one card is missing from `cards`, or `alive` reads FFFFFFFF, power off and reseat it first. On 2026-12-23 a badly seated card dropped out this way, with a parity error in its PCI status (8A80 instead of 0280).
- Two cards behind the same bridge or root port are not supported yet: the bridge needs one window for both blocks.

## Two cards on one ISA8888

Through a passive ISA backplane, for example: the ISA8888's own slot goes to the backplane with a male-to-male connector that keeps row A on A and row B on B. On the M93p on 2026-12-23, with an ISA8888 behind the ASM1083, a floppy controller and a PicoGUS on the backplane each passed `regress.ps1` with the other one fitted.

`one_card.ps1` uses both in the same run. It reads the whole floppy and compares it with the known-good image. After each track it uploads to the PicoGUS by DMA and reads every byte back. From a quarter of the disk on it also uses the PicoGUS's ports while a track comes in, every 50 ms, then 10 ms, then 3 ms. Passed on the M93p on 2026-12-23: all 720 sectors the same as the known-good image, 80 uploads and 1524 PicoGUS checks during floppy DMA with none bad, slowest access 129 us, 43 s in all.

```powershell
cd software\testbed
.\one_card.ps1 -Disk dos33 -DryRun         # print the steps, touch nothing
.\one_card.ps1 -Disk dos33                 # needs a boot after a full power-off
.\one_card.ps1 -Disk dos33 -Pace 0,0,0,0   # leave the PicoGUS alone while a track comes in
```

- It uses the [card setup of the boot](#one-card-setup-per-boot), so it can run before or after the other card scripts.
- Allow both channels first: `it8888ctl channels 1,2 save`. The two are never armed at the same time.
- DOSBox-X can use both in the same boot: [both cards on one ISA8888](dosbox-x.md#both-cards-on-one-isa8888).

A third card can sit on the same backplane. On the M93p on 2026-12-23, with an NE2000 (Edimax EN-2000PXA) next to the floppy controller and the PicoGUS, each of these passed in its own boot:

- `dev_ne2k_prom.ps1`: the NE2000 answered at 300h with the same station address as in a slot of its own.
- `one_card.ps1`, with the NE2000 fitted but not used: all 720 sectors the same as known-good, 80 uploads and 1196 PicoGUS checks during floppy DMA with none bad.

The male-to-male connector carries only the 8-bit part of the slot, so the NE2000, a 16-bit card, ran as an 8-bit one. Its chip is a Realtek RTL8019 type (page 0 registers 0Ah and 0Bh read 50h 70h), which checks the slot width at reset. The last PROM bytes read 42h 42h there and 57h 57h in a 16-bit slot. With `dev_ne2k_prom.ps1`, only the PROM read has been tested this way. The script's other tests move bytes in an 8-bit slot too, but have not run on the card that way yet. [DOSBox-X](dosbox-x.md#three-cards-on-one-isa8888) has: `-App gusflop -Net` used all three cards at once and passed on 2026-12-23.

## DMA channels without a power-off

`it8888ctl channels 1,2` changes which DMA channels a card may use at once. `channels_test.ps1` checks that with a floppy controller, in a few seconds. Passed on the M93p on 2026-12-23, behind the ASM1083: with channel 2 taken away both DMA attempts were refused with no card access, and after it was allowed again the sector read the same.

```powershell
cd software\testbed
.\channels_test.ps1 -DryRun    # print the steps, touch nothing
.\channels_test.ps1            # any readable 360K disk in the drive, nothing is written to it
```

- It reads one sector by DMA and takes channel 2 away. A floppy read and a direct DMA start must then both be refused before anything reaches the card. It then allows channel 2 again and reads the same sector.
- It uses the [card setup of the boot](#one-card-setup-per-boot). DOSBox-X must be closed.
- The channels are put back at the end, also after a failure. The saved setting is not changed.

`it8888ctl channels 1,2 save` also keeps the setting for later boots. On the M93p on 2026-12-23 it was still there after a power-off.

## Card memory and BIOSes

VGA cards, a PicoMEM and other cards with a BIOS or RAM answer to memory addresses, not only to ports. `card_memory.ps1` sets the ISA8888 up for that, lists what is at ISA A0000-FFFFF and saves each card BIOS it finds. It needs driver 0.5. On the M93p on 2026-12-23 it ran with a floppy controller, a PicoGUS and an NE2000 fitted: the window opened and everything read `nothing (FF)`, as expected. A card with memory has not been tried yet.

```powershell
cd software\testbed
.\card_memory.ps1 -DryRun            # print the steps, touch nothing
.\card_memory.ps1                    # look, save the BIOSes
.\card_memory.ps1 -PicoMem           # fail if no PicoMEM answers
.\card_memory.ps1 -Vga               # fail if no video card answers
.\card_memory.ps1 -Test d2000-d3fff  # also test RAM there, and put it back as it was
```

- It uses the [card setup of the boot](#one-card-setup-per-boot), which looks for a video card and a PicoMEM too.
- The setup checks whether a video card answers at 87B0h-87DFh, which [DOSBox-X needs](dosbox-x.md#a-vga-card): a VGA card, or a CGA, Hercules, MDA, Tandy or EGA type. For that it sets an index register (and a cursor register on the types without VGA registers), and if nothing answers it switches the card on through ports 46E8h, 102h and 3C3h, as a PC BIOS does.
- Without `-Test` the script itself only reads. Some cards have registers in their memory area, so give `-Test` only an area you know is RAM.
- A floppy controller, a PicoGUS and an NE2000 without a boot ROM have no memory, so with only those fitted the scan should list everything as `nothing (FF)`.

The steps by hand, in this order and before the first card access:

```powershell
.\it8888ctl.exe init                             # once per boot
.\it8888ctl.exe bridge-open
.\it8888ctl.exe mem-open dry                     # what mem-open would write
.\it8888ctl.exe mem-open
.\it8888ctl.exe mem-scan
.\it8888ctl.exe mem-read 0xC0000 0xC7FFF out=vgabios.bin
```

`mem-open` picks the lowest free 16 MB boundary among the PCI addresses Windows has given out, and the driver checks the bridges before it maps anything. `mem-open base=0xD0000000` names one. The PC's own VGA at A0000 is not touched: the card is reached at a high PCI address. The mapping lasts until the driver restarts.

## Checking audio without listening

Record the card's line-out on the PC's line-in with `software/tools/audiocap`, and compare levels and timing between runs with `levels.ps1`.
