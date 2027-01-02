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
.\regress.ps1 -Scsi -Disk dos33           # with a SCSI card in the slot and no PicoGUS: first script after a power-off
```

Without `-Card` it tests the cards that answer, and a card that answered at the last `-Accept` and does not now is a failure. With a floppy controller and a PicoGUS it also uses both at once (`one_card.ps1`).

| `-Card` | Tests |
| --- | --- |
| `fdc` | READ ID on both heads, then the whole disk against its known-good image. `-Disk` names the disk. `-WriteTest` first formats, writes and reads back one track, which **destroys that track**: scratch disks only. |
| `gus` | PicoGUS in GUS mode: one 8 KB and ten 512-byte DDMA uploads, first and last 16 bytes of each verified |
| `ne2k` | station address from the PROM, and a buffer RAM write and read |
| `sb` | DSP version, 10 s of an 8-bit and 10 s of a 16-bit tone by DMA, then [DMA 5](#16-bit-dma) if the card and the slot have it (since 2026-12-29) |
| `scsi` | `scsi-test`: the bus lines, then the disk is read by hand and through the card's fast mode. Only in a boot that was set up with `-Scsi` or `it8888ctl setup scsi`; then a run without `-Card` includes it (since 2026-12-29) |

Every run also checks the driver version and state, the bridges above the IT8888 (`bridge-path`, first run of a boot only) and the driver's counters for slow or refused accesses.

A result with no known-good value yet shows as NEW. Check it, then run again with `-Accept`. After a step that fails on the hardware, no later card step runs. Known-good values and logs are in `software/testbed/regress/`. The bridge path has one known-good value per adapter (IT8893 or ASM1083), so changing adapters is not a failure.

### With the logic analyzer

`-Tla` (2026-12-31, first run passed with a PicoGUS: both captures show the first DMA bytes) captures the bus on the TLA714 during the run and puts it next to the log. It is off by default, and nothing about the TLA changes a result: without an answer from it within 60 s, the run goes on without it.

```powershell
.\regress.ps1 -Card gus -Tla              # the run, with a capture
.\regress.ps1 -Card gus -Tla -DryRun      # print the steps, touch nothing
.\regress.ps1 -TlaCollect                 # after a freeze and a reboot: get the capture. Touches no card
```

Set the trigger on the TLA first, by hand, and leave `tla_helper` running there. The capture replaces the one in the TLA. At the end the run's folder has `tla-isa.csv` (all of LA 1) and `tla-pci.csv` (65,536 samples of LA 2, about 40 s; `-TlaSamples 0` gets all, about 10 minutes for 1M). If no trigger came, the TLA is stopped after the last card step and the last samples are saved.

**What it can't do:** an ordinary trigger, such as MEMR# low, fires at the first such cycle, which may be in the card setup. If it never fires, the TLA overwrites the oldest samples while it waits. So after a freeze the last cycles are there only if the trigger fires on the freeze itself: see [a trigger for a freeze](../../software/testbed/tla/README.md#a-trigger-for-a-freeze).

The `gus` run leaves ASPM off on the root port, as `dev_gus_doom.ps1` does. A reboot or `it8888ctl aspm restore` puts it back.

One card alone, with a trigger and a check for each bus operation: [card-captures.md](card-captures.md).

## Card sets: which cards go together

A set is a small file in `software\testbed\sets\` that says which cards are behind which ISA8888. What every card has on the bus (ports, IRQ, DMA, memory) is in `sets\cards.cfg`. `card_sets.ps1` works out where each card goes, or which ones collide; looking needs no hardware and touches no card.

```powershell
cd software\testbed
.\card_sets.ps1                                  # every set: does it fit?
.\card_sets.ps1 two-boards-all                   # one set: ports, IRQ and DMA of each card
.\card_sets.ps1 -Cards floppy,picogus,scsi       # cards of your choice on one ISA8888
.\regress.ps1 -Set now -Disk dos33               # test the cards of a set (elevated)
.\regress.ps1 -Set two-boards-all -Disk dos33 -DryRun   # what that would run
```

| Set | Cards | |
|---|---|---|
| `now` | floppy, PicoGUS, Sound Blaster PnP, NE2000, SCSI at 280h | MIDI works |
| `new-cards` | floppy, PicoGUS, Sound Blaster with IDE, NE2000, SerdaVision, PicoMEM; a SCSI card can stay in, asleep | take all IRQ and DMA jumpers off the PicoMEM. Uses `setup low`, so it needs a power-off first if the boot had another setup. On the M93p it tests the PicoMEM's RAM, and only the ports of the SerdaVision. SCSI and a PicoMEM do not work in one boot: for SCSI use `one-board-all` after a power-off |
| `two-boards-all` | ASM1083: floppy, PicoGUS, NE2000, modem, SerdaVision. IT8893: Sound Blaster with IDE, SCSI at 340h | nothing is left off, no card is swapped |
| `two-boards-memory` | the same with a PicoMEM; the modem goes to the second board | |
| `one-board-all` | everything on one ISA8888, SCSI at 320h | MIDI is off; the SerdaVision has to answer without its switch 46E8h |
| `sound-network` | all but SCSI on one ISA8888 | MIDI and IDE work |
| `clash-scsi-gus`, `clash-scsi-sb` | the cards of `now`, the SCSI card told to go to 340h or 220h | the tool must refuse and write nothing there, and the other cards must still pass |
| `clash-irq`, `clash-memory-cards`, `clash-one-board-ide` | cards that cannot be together | found on paper; no card is touched |

A set file:

```ini
name = everything on two ISA8888s
expect = ok                    ; or collision

[board1]
slot = asm1083                 ; which ISA8888: number, root port or adapter
cards = floppy picogus ne2000 modem? serdavision?
tests = gus floppy floppy+gus  ; optional: only these, in this order

[board2]
slot = it8893
cards = sb16-ide scsi
```

Cards that come first win: the Sound Blaster's MIDI port stays off if a PicoGUS before it has 330h. `modem?` may be missing. `scsi@340` puts the card there and nowhere else. The names of the tests are those of the cards, and `floppy+gus`, `midi` and `ide`.

The IT8888 has six windows for ports and there are seven uses for them, so a boot is set up in one of four ways, and the script picks the one the set needs: `setup` (no SCSI), `setup low` (the same ports, with card memory below 1 MB: for a PicoMEM), `setup scsi` (SCSI at 280h; no IDE, no PicoMEM, no COM2) or `setup disks` (SCSI and IDE; nothing at 280h-2FFh). Another way needs a power-off, and the script says so before it touches a card.

Protection does not depend on the sets: `scsi-test` and `ide-test` read the ports first and write nothing when something answers there. A card whose jumpers put it on another card's ports cannot be kept off that way: the sets are for finding that before the cards go in.

`now`, `clash-scsi-gus` and `clash-scsi-sb` passed on the M93p on 2026-12-30, in one boot. The others were tried in simulation only.

## One card setup per boot

Since 2026-12-24 every card script uses the same setup, `it8888ctl setup`. The first script after a power-on runs it, and the others find it done, in any order. It opens the ports of all known card types, ISA memory and the DMA buffer, then lists the cards that answer:

| ISA ports | Host ports | Cards |
| --- | --- | --- |
| 200h-27Fh | 8200h-827Fh | Sound Blaster, GUS |
| 300h-37Fh | 8300h-837Fh | NE2000, GUS |
| 380h-3FFh | 8780h-87FFh | AdLib, video, floppy controller |
| 280h-2FFh, 46E8h | 8680h-86FFh | PicoGFX, PicoMEM, VGA switch-on port |
| A78h-A7Fh | 8A78h-8A7Fh | Plug and Play cards (A79h) |
| 100h-107h | 8500h-8507h | VGA 102h, only with `setup vga`, in place of the row above |
| 1C0h-1FFh | 85C0h-85FFh | PicoGUS control port (1D0h), IDE on a sound card (1E8h or 1F0h) |

These are all the port windows the IT8888 has: six of the IT8888 (config 58h-6Ch, at most 128 ports each). The last one, 58h, is used since 2026-12-26 and passed on the M93p that day with a whole `regress.ps1` run. Before, the PicoGUS control port took the place of the VGA's 102h and needed a power-on of its own.

`it8888ctl setup plan` prints the windows and touches nothing. Run a second time in one boot, `setup` writes nothing and lists the cards again. A boot set up by hand or by a script from before 2026-12-24 is refused.

Plug and Play cards need port A79h, and since 2026-12-26 it has the place of the VGA's port 102h (simulation only). A VGA card that stays silent without 102h needs `it8888ctl setup vga` (`it8dos setup vga` on DOS) as the first setup after a power-on. The setup says so when it sees a video BIOS and no video card. In such a boot, Plug and Play cards are not looked for.

Passed on the M93p on 2026-12-24 behind the ASM1083: one setup, then `regress.ps1` twice with a floppy controller, a PicoGUS and an NE2000. On 2026-12-30 a SerdaVision and a PicoMEM 2 were found by the setup too, but their memory read FFh ([why](#8-bit-cards-with-memory)).

**DMA channels (2026-12-26, passed on the M93p with a floppy controller, a PicoGUS and an NE2000, and with the PicoGUS as a Sound Blaster 2.0; Sound Blaster 16 only in simulation):** the setup also allows the DMA channels of the cards that answer, and no others, so you no longer set them by hand. Its `CHANNELS:` line shows them.

| Card | DMA channel |
| --- | --- |
| Floppy controller | 2 |
| Sound Blaster 16, or a PicoGUS in that mode | 1 or 3, read from the card |
| GUS, older Sound Blaster, PicoGUS in those modes | 1, because the card cannot say. If yours uses 3: `it8888ctl channels 3 save` before the setup |
| NE2000, video card | none |

- If no card that uses DMA answers, the channels stay as they were.
- For a DMA card that the setup does not know, run the setup first, then `it8888ctl channels` with all the channels you need. A later `setup` in the same boot adds missing channels but takes none away.
- Nothing is saved: each boot starts with the saved channels, and the setup then chooses again.

### An Ortec card

An 8-bit Ortec ADC card has ports 292h-2A2h and 64 KB of memory at C0000h or D0000h, chosen by a jumper on the card. The numbers are from the settings of its own Windows XP software (2026-12-29). No safe way to find it is known, so you name it, with the address its jumper gives:

```powershell
.\it8888ctl.exe setup ortec=d000      # or ortec=c000
```

- Its ports are then kept from Plug and Play cards. Without `ortec=` the setup does not know it is there.
- A PicoGFX (2A0h-2AFh) or a PicoMEM (2A0h-2A7h) has some of the same ports, so neither can be on the same ISA8888. If one answers, or another card's BIOS is inside its 64 KB, the setup stops.
- With `c000` a video card with a BIOS at C0000h is in its way.
- After that its ports are at 8692h-86A2h if it looks at 10 address bits only (not known), and `it8888ctl mem-read 0xD0000 0xDFFFF` reads FFh in the high window of a plain `setup` ([why](#8-bit-cards-with-memory)). Do not run `mem-test` there: what a write does is not known.
- Its interrupt, if it has one, is not known, and nothing here uses it.

**Status:** the setup with `ortec=` has run in simulation only. On its owner's Windows XP PC the card works behind an IT8888 with its own software, which goes to C0000h or D0000h and 292h directly. For that the bridge's memory window (config 70h) is C2000D00h, 64 KB at D0000h, and the PC's own BIOS must leave that area free: option ROMs of USB, RAID or network adapters land there too. Our Windows driver reaches ISA memory at a high PCI address in place of that, clear of those, but the card does not answer there: on 2026-12-30 its owner tried windows at C00D0000h and F00D0000h, and it answered only at 000D0000h ([why](#8-bit-cards-with-memory)).

### 8-bit cards with memory

An 8-bit card has only the strobes SMEMR# and SMEMW# (B12, B11). The IT8888 data sheet calls them outputs "for access under 1MB; otherwise, tri-state", and MEMR# and MEMW# (C9, C10, on the 16-bit part of the slot) outputs for all cycles. The chip goes by the PCI address, not the ISA address, so in the high window of `mem-open` such a card sees no strobe and all its memory reads FFh.

**Measured (M93p, 2026-12-31):** with a PicoMEM 2 as the only card, in a logic analyzer's probe card directly in the ISA8888, one write and one read of ISA D4001h through the high window (PCI F00D4001h) pulsed MEMW# and MEMR# for 544 ns each. SMEMW# and SMEMR# stayed high, and the read gave FFh. Through a window below 1 MB (PCI 000D4001h) both pairs pulsed together. The captures are `isa-high-window-1` and `isa-trigger-3` in `software\testbed\tla\runs`.

Two 8-bit cards read the same way before that (M93p, 2026-12-30, behind the ASM1083, seven cards in): a PicoMEM 2 answers at 2A0h and a SerdaVision at its VGA ports, but D0000-D5FFF and C0000-C7FFF both read FFh through the high window. Every other test passed in the same boot.

**Reads and writes work below 1 MB (M93p, 2026-12-31):** with the PicoMEM 2 as the only card, in a logic analyzer's probe card directly in the ISA8888, `setup low` found its RAM at D4000h-D5FFFh, and 5Ah written to D4001h read back as 5Ah. SMEMR# was low for 544 ns, and the card had its byte on the data lines after 104 ns. The day before, on a backplane with six other cards, writes arrived (confirmed through its ports) but every read gave FFh. It comes and goes: on 2026-12-31 D4001h read 5Ah on the backplane with other cards in too, and later that day, after a power-off, again only FFh, with just a floppy controller, a PicoGUS and the PicoMEM in. In that run SMEMR# was low for 540 ns at the probe card, as in the good read, and the PicoMEM never drove the data lines. So NE2000, SerdaVision, SCSI and Sound Blaster are not the cause. An open SMEMR# (B12) between the backplane and the card is suspected, not measured yet. The FFh of the two cards above can come from the high window, from this, or from both. `software\testbed\memory_check.ps1`, after the setup of the boot, tells a lost read from a lost write with a PicoMEM.

**Below 1 MB (needs driver 0.7.5):** `it8888ctl setup low`, as the first setup of a boot, opens card memory at its own address in place of the high window. It takes only a part of C0000h-DFFFFh that Windows lists as passed to the PCI bus and that no device uses, which on the M93p is D4000h-DFFFFh. The rest is the PC's RAM and copies of its BIOSes, so a card's memory at C0000h (a VGA BIOS) or D0000h-D3FFFh stays out of reach there. Only one ISA8888 at a time can have it. To see what it would do and write nothing: `it8888ctl mem-open low dry`.

A PicoMEM has 16 KB of BIOS at D0000h and 8 KB of RAM at D4000h, so on the M93p only the RAM is in reach. `BIOS D800` in `config.txt` on its SD card moves both, to D8000h-DDFFFh (from its source code, not tried yet).

So in the high window, FFh from an 8-bit card's memory, or no BIOS found, does not mean that the card is bad. Its ports are not affected. A 16-bit card that uses MEMR# and MEMW# is not affected either.

## PicoGUS: GUS or Sound Blaster

The setup asks a PicoGUS for its firmware and mode and lists them. To change the mode, close DOSBox-X and run from `software\testbed` in an administrator PowerShell:

```powershell
.\picogus_mode.ps1 sb     # Sound Blaster
.\picogus_mode.ps1 gus    # GUS
.\picogus_mode.ps1 psg    # also usb, adlib and midi: see "The rest of the PicoGUS" below
```

It saves the mode in the card, then resets the slot and the ISA bus as `recover.ps1` does, which restarts the PicoGUS in the new mode while the PC runs. Every card on that ISA8888 is reset with it and set up again. The last line says which mode the card runs in. Passed on the M93p on 2026-12-26 behind the ASM1083: to Sound Blaster and 12 s later back to GUS, about 10 s each, with a floppy controller and an NE2000 on the same bus and no slow access.

`dev_gus_doom.ps1` and `dev_sb.ps1` do this by themselves when the card is in the other mode.

Without the bus reset, `pgus_set_sb_mode_safe.ps1` (and `-BackToGus`) in `software\drivers\windows\win10-kmdf\it8888vdma\tests` only saves the mode:

- The card changes when it starts again: after a power-off at the wall for 30 s, or after at least 30 s of sleep and then `recover.ps1`. Until then it plays on in the old mode, the setup says which mode is waiting, and the other command takes the change back.
- It needs an `it8888ctl.exe` built on or after 2026-12-26 ([rebuild only the tool](#recovery-without-a-power-off)). A boot that was set up by an older one has to be started again first.
- Passed on the M93p on 2026-12-26 behind the ASM1083: GUS to Sound Blaster, 5 minutes after a whole `regress.ps1` run in the same boot, then a power-off, and back to GUS with sleep and `recover.ps1`. The setup found `picogus-sb-dbopl3 v4.1.1` with DSP 2.01, then `picogus-gus v4.1.1`.

## The rest of the PicoGUS

**Passed on the M93p on 2026-12-26 and 27, firmware v4.1.1:** Tandy, CMS and AdLib sounded right, the joystick's four axes and four buttons moved with an Xbox gamepad, a USB mouse sent 1196 messages, and the CD-ROM drive read 128 KB twice at 189 KB/s, both the same. The MIDI port played every note on a Roland SC-88. For games see [DOSBox-X](dosbox-x.md#the-other-parts-of-a-picogus).

A PicoGUS is more than a GUS and a Sound Blaster. What it has depends on its mode:

| Mode | Has |
| --- | --- |
| `gus` | GUS, MIDI, joystick |
| `sb` | Sound Blaster, AdLib, CD-ROM, MIDI, joystick |
| `psg` | Tandy 3-voice, CMS/Game Blaster, MIDI, joystick, mouse |
| `usb` | CD-ROM, MIDI, joystick, mouse |
| `adlib` | AdLib, MIDI, joystick, mouse |
| `midi` | MIDI with its interrupt, joystick |

`it8888ctl pgus-test` tries all that the present mode has. Names after it pick parts: `midi`, `tandy`, `cms`, `adlib`, `cd`, `joy`, `mouse`.

1. Take a real Sound Blaster out first: it has the same ports, and the test leaves those out next to one.
2. Plug what you want to test into the PicoGUS's own USB socket, not the PC's: an Xbox-type or DualShock 4 gamepad, a mouse, or a stick formatted as FAT32 with an .iso file in its top folder. One at a time, or all on a hub.
3. Headphones or speakers go on the PicoGUS as usual. MIDI comes out of its 3.5 mm MIDI jack and needs a synthesizer, with an adapter to the 5-pin plug wired as "Type A". On a Roland SC-88, set the COMPUTER switch on the back to MIDI.

From `software\testbed` in an administrator PowerShell:

```powershell
.\picogus_mode.ps1 psg            # Tandy and CMS
& ..\drivers\windows\win10-kmdf\it8888vdma\dist\Debug_x64\it8888ctl.exe pgus-test
.\picogus_mode.ps1 usb            # CD-ROM
& ..\drivers\windows\win10-kmdf\it8888vdma\dist\Debug_x64\it8888ctl.exe pgus-test
.\picogus_mode.ps1 gus            # back
```

Each sound part plays C E G C. The Tandy chip cannot be read, so for that one your ears are the whole test. The CD-ROM test reads 128 KB twice and compares. For the joystick and the mouse it waits 10 seconds (`seconds=N`) while you move them. The joystick is good only when all four axes and all four buttons moved.

`it8888ctl pgus-set` shows the card's settings. `joy=1`, `mouse=3F8`, `cd=250` and the others change one until the card starts again, or for good with `save`. The test itself puts back what it changes.

## A Sound Blaster 16 CT2230

**Passed on the M93p behind the ASM1083 on 2026-12-26**, next to a floppy controller and an NE2000: DSP 4.11, 10 s of 8-bit and 10 s of 16-bit tones over DMA 1 (107 and 215 interrupts, none late), and Doom for 55 s with effects by DMA and music on the card's own OPL3. `it8dos setup` on DOS: simulation only.

This card has jumpers for its ports, but none for IRQ and DMA. It keeps those in its mixer and loses them with the power. `it8888ctl setup` (and `it8dos cards` on DOS) looks at them and, when they are missing, sets IRQ 5 and DMA 1. It also takes out a 16-bit DMA channel, because the ISA8888 has 8-bit DMA; the card then sends 16-bit sound over DMA 1. One valid IRQ and one valid 8-bit channel stay as they are. A Plug and Play card does not take the write, and the setup says so.

1. Jumpers as from the factory, all closed: `IOS0` and `IOS1` (port 220h), `MSEL` and `MPUEN` (MIDI at 330h), `JYEN` (joystick) ([settings](https://th99.classic-computing.de/i/C-D/53587.htm)).
2. Power off at the wall. Take the PicoGUS out, or leave it in [in GUS mode](#a-ct2230-next-to-a-picogus).
3. In an administrator PowerShell, from `software\drivers\windows\win10-kmdf\it8888vdma\dist\Debug_x64`, with an `it8888ctl.exe` built on or after 2026-12-26 ([rebuild only the tool](#recovery-without-a-power-off)):

```powershell
.\it8888ctl.exe setup             # must say: Sound Blaster: answers at 220h, DSP 4.11, IRQ 5, DMA 1
.\it8888ctl.exe sb-step-test 2    # reset and version, ports only
.\it8888ctl.exe sb-step-test 7 mode=autoinit session=1 sb16=1    # a tone by DMA, 10 s, 8-bit
.\it8888ctl.exe sb-step-test 7 mode=autoinit session=1 sb16=2    # the same, 16-bit over DMA 1
```

4. Then Doom, from `software\emulators\dosbox-x\run`: `.\dev_sb.ps1 -Card sb16-ct2230 -CardOpl`.

Stop at the first step that fails or reports a slow access.

### A CT2230 next to a PicoGUS

**Both cards passed on the M93p behind the ASM1083 on 2026-12-26**, one at a time in the same boot: Doom on the PicoGUS, and Doom on the CT2230 over IRQ 7 and DMA 3 with music on its own OPL3. The PicoGUS keeps its jumpers (IRQ 5, DMA 1). The setup sees it and gives the CT2230 IRQ 7 and DMA 3, also when the CT2230 had IRQ 5 or DMA 1. Each card has its own speaker output.

1. The PicoGUS must be in GUS mode (`picogus_mode.ps1 gus`) **before** the CT2230 goes in: in Sound Blaster mode both cards answer at 220h. Leave it in GUS mode while both are fitted.
2. Power off at the wall, add the CT2230, boot.
3. With an `it8888ctl.exe` built after this change:

```powershell
.\it8888ctl.exe setup             # must say: Gravis Ultrasound: answers at 240h, and Sound Blaster: ... IRQ 7, DMA 3
.\it8888ctl.exe sb-step-test 7 mode=autoinit session=1 sb16=1 ch=3    # a tone over DMA 3
```

4. Doom on each card, from `software\emulators\dosbox-x\run`: `.\dev_sb.ps1 -Card sb16-ct2230 -CardOpl` (it takes IRQ 7 and DMA 3 from the setup), then `.\dev_gus_doom.ps1`.

The CT2230's FM music is quiet next to its effects at the level the card starts with. Its profile sets the FM level to the maximum, which sounded better in Doom. `-MixerFm 192` gives the old level.

5. Both in one game, effects on the CT2230 and music on the PicoGUS (passed 2026-12-26): `.\dev_sb.ps1 -Card sb16-ct2230 -GusMusic` ([docs](dosbox-x.md#two-sound-cards-in-one-game)).

## A Plug and Play Sound Blaster 16 (CT4170)

**Passed on the M93p behind the ASM1083 on 2026-12-26 with a CT4170 next to a PicoGUS in GUS mode:** DSP 4.16 at 220h, IRQ 7 and DMA 3, 10 s of an 8-bit tone (107 interrupts, none late), and Doom for 38 s with effects and the card's own FM music. **A CT2940 passed the same day in the same place:** DSP 4.13, a tone, and Doom for 74 s. Not run yet: 16-bit sound, and the setup on DOS.

A Plug and Play card has no jumpers and answers nowhere until software has found it and given it its ports, IRQ and DMA channel. `it8888ctl setup` does that after each power-on (`it8dos cards` on DOS). It takes the first of the card's own choices that is free: a Sound Blaster 16 gets 220h, 330h, 388h, IRQ 5 and DMA 1, or IRQ 7 and DMA 3 next to a GUS. 16-bit sound goes over the same 8-bit channel. A card that is on already stays as it is, and one that wants card memory is not switched on. A Plug and Play NE2000 that is off gets 300h and IRQ 3; its boot ROM stays off.

1. Take every other Sound Blaster out. A PicoGUS must be in GUS mode or out.
2. Power off at the wall, put the card in, boot.
3. In an administrator PowerShell, from `software\drivers\windows\win10-kmdf\it8888vdma\dist\Debug_x64`, with an `it8888ctl.exe` built after this change ([rebuild only the tool](#recovery-without-a-power-off)):

```powershell
.\it8888ctl.exe setup             # must list the card in its PNP: lines, then: Sound Blaster: answers at 220h ... (Plug and Play)
.\it8888ctl.exe sb-step-test 2    # reset and version, ports only
.\it8888ctl.exe sb-step-test 7 mode=autoinit session=1 sb16=1    # a tone by DMA, 10 s, 8-bit
.\it8888ctl.exe sb-step-test 7 mode=autoinit session=1 sb16=2    # the same, 16-bit over the 8-bit channel
```

4. Then Doom, from `software\emulators\dosbox-x\run`: `.\dev_sb.ps1 -Card sb16-ct4170 -CardOpl`.

Stop at the first step that fails or reports a slow access. The `PNP:` lines also show what the card's registers hold: `8220` means that the card looks at all 16 address bits, so it is set to the port where the bridge passes 220h on. Next to a GUS, add `ch=3` to the two tone commands. For a CT2940 use `-Card sb16-ct2940`.

The music in Doom is quiet next to its effects on this card too, with the FM level at its maximum. `-SfxVol 4` lowers the effects for one run.

## A modem or serial port

**Passed on the M93p behind the ASM1083 on 2026-12-26** with a Jaton Communicator V.90 set to Plug and Play, next to a CT2940, a PicoGUS, an NE2000 and a floppy controller. `it8888ctl modem-test` looks for a serial port at COM1 (3F8h), COM2 (2F8h) and COM3 (3E8h), checks the chip and asks the modem who it is with `AT`, `ATI` and `ATI3`. It uses no interrupt, never dials and needs no phone line. `modem-test 0x2F8` looks at one port only.

The Jaton Communicator V.90 takes COM1 with jumpers on pins 5, 7 and 11, COM2 with 1, 7 and 9, or Plug and Play with all of 9 to 27 and none on 1 to 7 ([manual](https://www.manualsdir.com/manuals/131713/jaton-communicator-v90.html?page=15)). COM2 uses IRQ 3, which the NE2000 has.

```powershell
.\it8888ctl.exe setup             # with Plug and Play jumpers: the modem is in the PNP: lines
.\it8888ctl.exe modem-test        # must end with RESULT: PASS
```

### Its speaker and microphone jacks

`it8888ctl modem-sound` tries the sound of a voice modem. **The speaker half passed on the M93p on 2026-12-26** with the Jaton: the beep, and four notes that took 2.05 s without running dry. The microphone works in 16 bits only: in its 8-bit format the chip cuts the samples off and gives noise. So the test records in 16 bits, which passed with a wireless microphone. Plug speakers or headphones into the speaker jack, with the volume low, and a microphone into the other one. No phone line is needed: the modem stays on hook.

```powershell
.\it8888ctl.exe modem-sound       # a beep, four notes, then 5 seconds of recording, played back at two levels
```

It also saves the recording as `modem-mic.wav` in the current folder. `modem-sound 10` records 10 seconds. The modem gets its samples through the serial port (8000 Hz; unsigned 8-bit samples to the speaker, signed 16-bit ones from the microphone), so it needs no DMA channel. It has no Sound Blaster registers, so DOS games cannot use it as a sound card.

## A SCSI card

**Passed on the M93p on 2026-12-26, with a BlueSCSI v2 and a blank 100 MB disk (38 KB/s).** `it8888ctl scsi-test` is for the UMAX UDS-IS11 (chip DTCT-436) and other cards with an NCR 5380 inside. With no jumper fitted the UDS-IS11 uses ports 340h to 35Fh, which a PicoGUS in GUS mode has too (340h to 347h): see "Next to the other cards" below. It needs no interrupt and no DMA channel.

```powershell
.\it8888ctl.exe setup scsi        # in place of `setup`; "FITTED" does not list the SCSI card
.\it8888ctl.exe scsi-test         # must end with RESULT: PASS, with a drive or without
```

The UDS-IS11 answers at no port after power-on. It is woken through port 779h, which `setup scsi` opens in place of the PicoGUS control port; the other cards work as usual. In a boot that had the normal `setup`, power off first, or run `it8888ctl recover yes` with DOSBox-X closed and then `setup scsi`.

**Next to the other cards (since 2026-12-30).** The wake-up names the port, so the card does not need 340h, or a jumper. `scsi-test` takes the first of these ports that no other card has, and `scsi-test 0x280` or another one picks it:

| Port | Clashes with |
|---|---|
| 280h | nothing here (simulation only so far) |
| 340h | a GUS, or a PicoGUS in GUS mode |
| 220h | a Sound Blaster |
| 320h | the MIDI port 330h: the card answers there too. Passed on the M93p on 2026-12-30, next to a PicoGUS, an SB16, an NE2000 and a floppy controller |

For 280h `setup scsi` opens 8280h-82FFh in place of 8680h-86FFh, because this card looks at 11 address bits and not 10. So a PicoMEM, a PicoGFX or a VGA does not work in that boot. If the card goes to 340h whatever it is told, the test says so: then only a jumper moves it (J4 alone should give 320h, not tried). `regress.ps1 -Card scsi -ScsiPort 0x280` does the setup and the test. `regress.ps1 -Card scsi,midi` then plays four notes on the PicoGUS's MIDI port with the SCSI card awake. The setup leaves a Plug and Play Sound Blaster's own MIDI port off if the PicoGUS has 330h.

It switches each of 17 bus lines on and off (all but reset) and looks at all of them, which finds a solder bridge on a new header. It cannot see a pin with no contact: the drive part does that. Then it looks for drives at IDs 0 to 6, prints their name and size and reads the first 64 KB twice. Nothing is written to a drive.

`scsi-test write=1` also tests writing, on the drive with ID 1. It passed on the M93p on 2026-12-27: reading at 39 KB/s, writing at 22 KB/s, both places the same as written and zero again after it. It writes 64 KB at block 2048 and 64 KB in the last 128 blocks, reads both back, compares, and writes zeros there again. It starts only if those blocks and the first 64 KB read as zeros. That does not prove that the rest of the disk is empty, so use a blank image. If it is stopped halfway, its pattern may stay on the disk.

Since 2026-12-27 both also try the card's fast mode: the chip fills and empties a 128-byte buffer by itself, so the data takes one port access for two bytes instead of about five for each. The first try on the card (2026-12-27) read the buffer a byte at a time, moved nothing, and the chip was off the bus (FFh everywhere) after it. The buffer of this chip (DTCT-436) is 16 bits wide: Linux's developers [found that it loses data](https://lkml.iu.edu/hypermail/linux/kernel/1512.2/03787.html) with byte reads. So the test now reads 16 bits at a time, which needs the card in the ISA8888's own 16-bit slot, or on a backplane whose connector has the 16-bit part (about 400 KB/s there on 2026-12-29, with four cards fitted). **Passed on the M93p on 2026-12-27:** reading 415 KB/s and writing 377 KB/s, against 39 and 22 by hand, and 512 KB written that way came back the same. If that fails it tries three other ways, prints what the chip said at each, and wakes the chip again. `scsi-test` reads one block and then 64 KB and compares them with the bytes read by hand. `write=1` writes and reads back 512 KB more. Since the first run in DOSBox-X (2026-12-27) both also send many commands for one sector each, as DOS does (500 reads, and with `write=1` 1000 writes and 1000 reads more, about 10 s), because two faults did not show in a few big ones. At the end of a command, one look at the bus could see old and new lines mixed, so the test now looks twice there. And the BlueSCSI refused a write with 3/0C/02: its `log.txt` said "SDIO card reports write CRC error", one bad transfer to its SD card. Such a write is now sent again. The line `FAST MODE:` says what works. The card passes without it too: everything then goes by hand.

[A disk on a SCSI card](dosbox-x.md#a-disk-on-a-scsi-card) makes the disk C: in DOSBox-X.

The UDS-IS11 has holes for a 50-pin header (CON1, pin 1 is the square one). With a header there, a BlueSCSI v2 desktop board goes on a 50-wire ribbon, set to Target and TRM_ON, with a disk image on its SD card. In PowerShell, `fsutil file createnew E:\HD10_512.img 104857600` makes a blank 100 MB disk at ID 1 (`E:` is the SD card). The BlueSCSI also needs its own 5 V supply.

If `scsi-test` finds drives that "left the bus early", at IDs that change from run to run, look at `bluescsi.ini` and `log.txt` on the SD card. A line `InitiatorMode=1`, left from imaging a drive, overrides the jumpers: the BlueSCSI then looks for drives itself. In the quiet second DB0, DB7, DBP and SEL are on. Remove the line, then switch the power off and on.

## 16-bit DMA

**Passed on the M93p on 2026-12-29 with a CT2230 on the backplane, playing and recording.** `it8888ctl dma16-test` uses DMA channel 5 with a Sound Blaster 16 at 220h whose mixer register 81h takes a 16-bit channel, such as the CT2230. The card needs DRQ5 (D11) and DACK5# (D10): an open DRQ5 can freeze the PC. Close everything else that uses the card.

```powershell
.\it8888ctl.exe setup
.\it8888ctl.exe dma16-test check                # no transfer
.\it8888ctl.exe dma16-test play                 # four beeps: low (440 Hz) or high (880 Hz)?
.\it8888ctl.exe dma16-test record heard=high    # what you heard; must end with DMA16 RECORD: PASS
```

The IT8888's datasheet does not say if channels 5 to 7 count bytes or words. On channel 5 it counts words, and the address registers take the address shifted right by one, as on an AT: the beeps were high, and 4096 recorded words were at the shifted place and nowhere else. Channels 6 and 7 were not tried. To compare the pitch: `[console]::Beep(440,400)` and `[console]::Beep(880,400)` in PowerShell. The buffer has the low tone where a byte address points and the high one where the same registers, read as on an AT, point. `record` writes to the buffer, so it runs last and needs to know what you heard. At the end the card's DMA setting and the driver's channel list are put back.

## IDE on a sound card

**Passed on the M93p behind the ASM1083 on 2026-12-29** with a CT2940 and an 8 GB CompactFlash card (TS8GCF133) in a CF-to-IDE adapter, next to a PicoGUS, an NE2000 and a floppy controller: 64 KB read twice at about 420 KB/s, both the same. Not tried yet: a hard disk, a CD drive, a slave. `it8888ctl ide-test` is for the IDE header of a sound card such as the CT2940. It switches that part of the card on at 1E8h and 3EEh without an interrupt, names the drives on it, and reads the start of each one twice: a hard disk, or a CD drive with a data CD in it. It only reads.

IDE's data port moves 16 bits at a time, so the card needs all 16 data lines: put it straight into the ISA8888's own slot, or on a backplane whose [male-to-male connector](#two-cards-on-one-isa8888) has the 16-bit part. IDE needs from that at least SBHE# (C1), SD8 to SD15 (C11 to C18), IOCS16# (D2) and ground (D18).

```powershell
.\it8888ctl.exe setup             # not `setup scsi`, which closes the IDE ports
.\it8888ctl.exe ide-test          # must end with RESULT: PASS
```

With only 8 data lines the test still finds the drive, and then says that the other half of the data does not arrive. A boot set up by an `it8888ctl.exe` from before this change has the IDE ports closed: power off first.

## A multi-I/O card

**Simulation only so far (2026-12-27).** `it8888ctl io-test` checks the parts of a multi-I/O card at the addresses that all these cards share, so it does not matter which chip is on it:

| Part | ISA ports | What it does |
| --- | --- | --- |
| Serial | 3F8h, 2F8h, 3E8h, 2E8h | names the chip type, sends 264 bytes round inside the chip, checks the modem lines and the speed |
| Parallel | 378h, 278h, 3BCh | writes 256 data values and reads them back, tells whether it works both ways |
| Game port | 201h | times the axes of a joystick; without a joystick it cannot see the port |
| IDE | 1F0h, 3F6h | names each drive and reads from it, as [`ide-test`](#ide-on-a-sound-card); needs a 16-bit slot and a drive |
| Floppy controller | 3F0h | says whether it answers; `regress.ps1 -Card fdc` tests it with a drive |

1. Set the jumpers to COM1 and COM2, LPT1 (378h), IDE primary, floppy enabled. Take out any other floppy controller, and a modem that has the same serial port.
2. Power off at the wall, put the card in, boot.

```powershell
.\it8888ctl.exe setup             # not `setup scsi`, which closes the IDE ports
.\it8888ctl.exe io-test           # must end with RESULT: PASS
```

Nothing leaves the serial ports, a printer gets no strobe, and no drive is written. The test uses no interrupt.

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
- The card setup allows both DMA channels. The two are never armed at the same time.
- DOSBox-X can use both in the same boot: [both cards on one ISA8888](dosbox-x.md#both-cards-on-one-isa8888).

A third card can sit on the same backplane. On the M93p on 2026-12-23, with an NE2000 (Edimax EN-2000PXA) next to the floppy controller and the PicoGUS, each of these passed in its own boot:

- `dev_ne2k_prom.ps1`: the NE2000 answered at 300h with the same station address as in a slot of its own.
- `one_card.ps1`, with the NE2000 fitted but not used: all 720 sectors the same as known-good, 80 uploads and 1196 PicoGUS checks during floppy DMA with none bad.

**The 16-bit part (2026-12-29).** The connector on the M93p now has it too, and the NE2000 passed `dev_ne2k_prom.ps1 -Ram` through it with 16-bit transfers, 96 of 96 words. If you make one from PC-XT protoboards: such a board joins its GND fingers (B1, B10, B31) and its +5V fingers (B3, B29) to each other. In a connector where a board sits turned around, or on the 16-bit part, those fingers are signals, so cut the joins first. Here they tied SD6 to SA2 and SA0 to SA9 (empty ports read `BF`). A saw cut close to C18 can also open SD15.

Before that, with the 8-bit part only: the connector carried only the 8-bit part of the slot, so the NE2000, a 16-bit card, ran as an 8-bit one. Its chip is a Realtek RTL8019 type (page 0 registers 0Ah and 0Bh read 50h 70h), which checks the slot width at reset. The last PROM bytes read 42h 42h there and 57h 57h in a 16-bit slot. With `dev_ne2k_prom.ps1`, only the PROM read has been tested this way. The script's other tests move bytes in an 8-bit slot too, but have not run on the card that way yet. [DOSBox-X](dosbox-x.md#three-cards-on-one-isa8888) has: `-App gusflop -Net` used all three cards at once and passed on 2026-12-23.

## DMA channels without a power-off

The [card setup](#one-card-setup-per-boot) chooses the DMA channels by itself. `it8888ctl channels 1,2` changes by hand, at once, which ones a card may use. `channels_test.ps1` checks that with a floppy controller, in a few seconds. Passed on the M93p on 2026-12-23, behind the ASM1083: with channel 2 taken away both DMA attempts were refused with no card access, and after it was allowed again the sector read the same.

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
