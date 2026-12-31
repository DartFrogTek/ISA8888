# IT8888 DOS bring-up utility

This is a DOS-side port of the current Windows/KMDF IT8888 VDMA/DDMA bring-up code.
`it8dos` is a plain DOS test utility; `fd8888` is a small resident driver that makes the real floppy drive A:, and `gus8888` one that gives DOS games the PicoGUS, as a GUS or [in its other modes](#the-picogus-in-its-other-modes-pgmode). `ne8888` is a packet driver for a network card, `hd8888` makes the disk on a SCSI card a drive letter, and `id8888` the one on a sound card's IDE port; the PC can also [start from that one](#start-the-pc-from-a-compactflash-card-ideboot). `pg8888` shows the screen on a PicoGFX.

## Test every card on real DOS (setup, cards, test)

Passed on the M93p on 2026-12-24, from a FreeDOS stick, with a floppy controller, a PicoGUS and an NE2000 behind the ASM1083: the disk the same as on Windows, 91 PicoGUS uploads with none wrong, slowest access 20 us. In a second run in the same boot the NE2000 check failed: it did not expect the chip's start bit to stay on. Fixed the same day; then two runs in one boot passed.

`it8dos test` does on real DOS what `software\testbed\regress.ps1` does on Windows, with the same core code: one card setup per boot, the list of cards that answer, then a test of each card.

1. In Windows, make a FreeDOS USB stick with Rufus (this erases the stick) and copy `dist\it8dos.exe` to it.
2. Shut down (`shutdown /s /t 0`, so no Fast Startup), switch the PC off at the wall for 30 seconds, and put the known-good disk in the floppy drive.
3. Boot the stick. The PC has to boot it the old way (BIOS or CSM, no Secure Boot). Do not load EMM386 or JEMM386.
4. Run:

```bat
it8dos test sha=839D351F1C97
```

`sha=` takes the first digits of the SHA-256 that `regress.ps1` shows for the same disk, and the test fails if the disk reads differently. Without it the SHA-256 is only shown. Bring back `IT8DOS.LOG` from the stick.

| Test | What it does |
|---|---|
| clock | the microsecond clock against the BIOS tick: without it no slow access could be seen |
| cards that answer | floppy controller, PicoGUS or Gravis Ultrasound, Sound Blaster, NE2000, PicoMEM, video card |
| floppy READ ID, floppy image | both heads, then the whole disk by DMA on channel 2 |
| PicoGUS DDMA upload | 11 DMA uploads on channel 1, every byte read back |
| floppy and GUS at once | the whole disk again with an upload after each track and PicoGUS port access during the floppy's DMA |
| all three cards at once | in place of that, if an NE2000 answers too: with NE2000 buffer RAM checks added |
| NE2000 address, NE2000 buffer RAM | the station address, and 96 words written and read back. Nothing goes on the network |
| slow accesses | none of 20 ms or more |

- It only reads the floppy.
- Every line goes to `IT8DOS.LOG` (`log=<file>`) and to the disk at once. If the PC freezes, the last line is the step that did it.
- One access of 20 ms or more stops all card access. Then power off at the wall for 30 seconds.
- Ctrl-C ends it between two steps.
- Exit code: 0 pass, 1 bad options, 2 not run, 4 not run because JEMMEX or EMM386 is loaded, 5 a test failed, 6 card access stopped or no setup possible: power off.
- Options: `disk=1200k` (or `360k-250`, `320k`, `320k-250`), `out=<file>` for an image of the disk, `skip=fdc,gus,ne2k`.
- `it8dos setup` does only the card setup, `it8dos cards` the setup and the list. The list ends with the DMA channels of the cards that answer; `it8dos test` allows only those. A second run in the same boot writes nothing to the setup. After `gussetup` or `init` it refuses: restart the PC first.
- `it8dos cards` and `it8dos test` also switch on ISA Plug and Play cards (since 2026-12-26, simulation only) and list what each got. `setup vga` opens port 102h for a VGA card in place of the Plug and Play port.
- Two ISA8888s in one PC (since 2026-12-27, simulation only): `-c 2` in front of any command means the second one, for example `it8dos -c 2 setup`. They are counted in the order of their PCI places; `it8dos path` and `it8dos -c 2 path` show which is which, and write nothing. The second one's ports are 9000h-9FFFh, unless `-a` gives another block. Both can be on one bridge or on two. `IT8ALIAS` is for the first one.
- `setup disks` (since 2026-12-30, used on the M93p the same day) opens the SCSI card's wake-up port and also the PicoGUS's and the IDE ports, for `hd8888` and `id8888` in one boot. Ports 280h-2FFh stay closed for it.
- `setup scsi` is for an ISA8888 with a [SCSI card](#a-disk-on-a-scsi-card-as-a-drive-letter-hd8888): it opens that card's wake-up port in place of the PicoGUS's control port, and since 2026-12-30 port 280h for the card alone, so a PicoMEM, a PicoGFX or a VGA is not found.
- The setup also opens the PicoGUS's control port (since 2026-12-26, passed on the M93p the same day), so the list shows its firmware and mode. The mode is changed in Windows ([how to](../../../../docs/isa8888/testbed.md#picogus-gus-or-sound-blaster)).
- `it8dos cards ortec=d000` (or `c000`, also with `test`) is for an [Ortec card](../../../../docs/isa8888/testbed.md#an-ortec-card), which cannot be found by itself (since 2026-12-29, simulation only): its ports 292h-2A2h are kept from Plug and Play cards, and it stops if another card is in its way.
- DOS has no card memory (A0000h-FFFFFh) through the card yet.

## All cards and three games in one go (regress)

**Status, 2026-12-25:** passed on the M93p with a floppy controller, a PicoGUS and an NE2000 behind the ASM1083: every step, 27,606 uploads in the three games with every one finished, slowest access 29 us. Doom ran well. Duke Nukem 3D and Rise of the Triad ran slowly, sound included; that is changed since, and the change has passed in simulation only. The second run that day, with the change: Doom passed (39 s, clock at 98%). 31 seconds into Duke Nukem 3D the driver's own clock interrupt stopped, for a reason not known yet. From then on Duke and Rise of the Triad had no proper sound effects, and the typed keys did not come. `gus8888` now starts it again and says so in the report. **2026-12-26:** the whole run passed with that and with the card's real interrupt: 14,890 uploads with every one finished, the PC's clock at 94% to 104%, 8,897 interrupts from the card's own line and none missed. The clock interrupt stopped once and was started again. The run after that, the same day, played all three games in a level and passed too: 28,450 uploads, 18,095 interrupts from the card's own line, music and effects good in all three. A third run that day, with the setup that lists the PicoGUS's mode and picks the DMA channels, passed as well: 27,337 uploads, 17,252 interrupts from the card's own line and none missed, the PC's clock at 95% to 103%, all three games sounded good.

If the screen stays black after a game starts, while its sound plays, press the monitor's Auto button. An old VGA monitor on the M93p took 30 to 90 seconds to lock on to the games' video mode by itself, also without `gus8888`.

`regress` tests every card on real DOS alone, then all at the same time, then plays three games, and writes `REGRESS.TXT`. In Windows, set up the stick once (see [gus8888](#a-picogus-in-dos-games-gus8888) for the four files it needs), here from the `dos` folder:

```powershell
.\gus8888\copy_to_stick.bat E:
```

Switch the PC off at the wall for 30 seconds, put a readable DOS disk with a few files in the floppy drive, start the PC from the stick and type:

```bat
regress
```

or `regress sha=839D351F1C97` with the start of the disk's SHA-256, if you know it. It takes about six minutes and needs no key, and up to eight more if the disk is full.

With a UMAX UDS-IS11 SCSI card next to the others, type this in its place, as the first thing after the power was off. A GUS can stay in since 2026-12-30 (simulation only so far): then the sound steps are for the GUS, and MIDI is tested with the SCSI card at 280h. Without a GUS they are for the Sound Blaster:

```bat
regress scsi
```

| Step | What it does |
|---|---|
| cards | `it8dos test`: each card alone, then uploads and NE2000 checks while a whole floppy is read |
| SCSI disk | with `regress scsi`, or on a second ISA8888: `hd8888`, then `hdtest`: 40 small files and one of 2 MB written to the disk, read twice, compared and deleted (since 2026-12-27, passed on the M93p on 2026-12-29) |
| floppy as A: | `fd8888`, then every file in the disk's root folder is copied to `C:\FLOP` |
| network card | `ne8888`, then `nettest`: an address by DHCP and 150 pings to the router, every byte checked (since 2026-12-27, passed on the M93p on 2026-12-29) |
| real-mode GUS test | `gustest`: 100 uploads with their interrupts, parts read back, one second of timer |
| GUS for 16-bit DOS extenders | `gustest2`: the same from 16-bit protected mode, through `gus16`, if `HDPMI16i.EXE` is on the stick (since 2026-12-27, simulation only) |
| MIDI and joystick | `pgtest` (real mode) and `pgtest4` (DOS4GW) with the PicoGUS still in GUS mode: the MIDI port answers ten commands and plays five chords, and the joystick port is read 20 times. Without a gamepad only the port is tested (since 2026-12-27, simulation only) |
| GUS and floppy in one program | `gusflop` (real mode) and `gusflop4` (DOS4GW) with `fd8888` next to `gus8888`: the files on A: are read in silence and again while the GUS gets about 20 uploads a second from an interrupt handler. Both times the same bytes, and every upload finished (since 2026-12-27, simulation only) |
| GUS, floppy and SCSI disk in one program | `gusflop E:` and `gusflop4 E:`: as before, and 1 MB read from the SCSI disk and a 256 KB file written to it meanwhile (since 2026-12-27, simulation only) |
| GUS, floppy and network in one program | `gusflop net` with all three drivers: the same, and about ten pings a second meanwhile (since 2026-12-27, simulation only) |
| Sound Blaster for DOS programs | when no GUS answers, in place of all GUS steps: `sbtest`, `sbtest4` and `sbtest2`. With `regress scsi` and no GUS a Sound Blaster 16 also plays over DMA 5 (since 2026-12-29) |
| Sound Blaster next to the others in one program | `sbtest4 flop D:` and `sbtest flop net D:` with every driver loaded: the floppy is read with the sound paused, the SCSI disk is written and read while the sound goes on, and pings meanwhile (passed on the M93p on 2026-12-29) |
| Doom, Duke Nukem 3D, Rise of the Triad | the first level with music and effects for about 45 to 55 seconds each: `gus8888` types the keys, runs forward and fires, and then quits the game. Rise of the Triad waits at its menu for up to 26 seconds first |

- If a game is still playing two minutes after it began, the keys did not reach it: quit it by hand, the run goes on.
- `the PC's clock at 100%` is the DOS clock against real time while the game ran. Below that, timer interrupts got lost and the game and its music ran slowly by about as much.
- A game passes if it came back to DOS and all its uploads finished. Whether it sounds right, only you can hear.
- A line `.... Doom: started` with nothing after it: the PC froze there. The last report is kept as `REGRESS.OLD`.
- The network card also gets an address by DHCP and pings the router (since 2026-12-27), so plug the cable in, or type `regress nonet`. Without a card that part is left out.
- The floppy is only read. On the SCSI disk it makes files and deletes them again. Without `scsi` or a second ISA8888 that part is left out.
- Without a GUS, Doom and Duke Nukem 3D play on the Sound Blaster, Duke in 16-bit stereo, and Rise of the Triad is left out.
- It runs once after each start of the PC.
- `CONFIG.SYS` must have `STACKS=18,512`. Without it, or with smaller stacks such as `9,256`, FreeDOS crashed in Duke Nukem 3D (invalid opcode, or a freeze). `copy_to_stick.bat` writes one if the stick has none.

### Everything that fits the cards (regress all)

**Simulation only (2026-12-30).** `regress all` looks which cards are in the PC, makes a plan of every test that fits them, and runs one part after the other. Most parts need the PC to themselves, so it restarts the PC in between and goes on by itself. Switch the PC off at the wall for 30 seconds, put a DOS disk with some files in A:, start from the stick and type:

```bat
regress all
```

| Part | When | What it runs |
|---|---|---|
| every card alone, all at once, the games | always | `regress` |
| PC started from the IDE disk, GUS sound | a disk on an IDE port, and a GUS | `regress ide`: the disk with everything else, then Doom, Duke Nukem 3D and Rise of the Triad from the disk |
| PC started from the IDE disk, Sound Blaster sound | the same, with a Sound Blaster card | the sound and the disk can be the same card (CT2940) |
| Doom from memory | a GUS, and Doom on the stick | `doomgus ram` |
| PicoGUS as AdLib, Tandy, MIDI port, Sound Blaster with CD-ROM drive | a PicoGUS | [`pgmode`](#the-picogus-in-its-other-modes-pgmode) with each. With a Sound Blaster card in the PC only the MIDI port, because the two would have the same ports |
| Sound Blaster with the GUS next to it, both in one game | both cards | `pgmode sbcard` or `sb16`, then `pgmode both` |
| SCSI disk with everything else | a SCSI card with a disk | `regress scsi` |
| PC started from the SCSI disk | the same | `regide scsi`, as with the IDE disk |
| SCSI and IDE disk at the same time | both disks | `hdtest d: e:` copies between them, then both are used while the Sound Blaster plays, a floppy is read and the network is used |

- The report is `REGALL.TXT`: first a line for each part with PASS, FAIL or SKIP, then everything they wrote. Bring `IT8DOS.LOG` too.
- `regress all nonet` is for a PC without a network cable, `regress all quick` leaves the PicoGUS's other modes and Doom from memory out, `regress all noscsi` keeps the SCSI card's port closed.
- The stick must be the first thing the PC starts from. If the PC starts something else after a part, start it from the stick by hand: it goes on.
- Before each part it counts down. Esc stops there. `regall go` goes on, also on another day, and `regall stop` ends the run.
- A part that froze the PC counts as failed. Switch the PC off at the wall for 30 seconds and start it from the stick: the run goes on with the next part.
- The first time it copies DOS, the drivers and the games of the stick to the IDE and the SCSI disk, which takes a few minutes. Games that are there already stay as they are. A SCSI disk also gets the code to start from (`hd8888 /sys`); its files stay.
- While it runs, the stick's `AUTOEXEC.BAT` has a line more at its end. It is taken out when the run is over.
- The PicoGUS changes its mode for some parts and gets its old one back at the end. Next to a GUS the SCSI card is at 320h here, so there is no MIDI in those parts; `regress scsi` tests both together.
- It uses `it8dos setup disks`, which opens the ports of the SCSI card, the IDE port and the PicoGUS in one boot. Ports 280h-2FFh are closed then, so a PicoGFX and a PicoMEM are not found.
- What only you can hear or see is not in the report: whether it sounds right.

### Started from the IDE disk (regress ide)

**Status, 2026-12-30:** passed on the M93p, every step. For a CompactFlash card or hard disk on a Sound Blaster's IDE port that [`ideboot`](#start-the-pc-from-a-compactflash-card-ideboot) can start. Switch the PC off at the wall for 30 seconds, put a DOS disk with some files in A:, start from the stick and type:

```bat
regress ide
```

or `regress ide nonet` without a network cable. It needs no key:

1. On the stick, `it8dos test` checks each card.
2. `ideboot test` copies DOS and the drivers of this stick to the disk and starts the PC from it.
3. DOS on the disk goes on with the test: `hdtest c:`, `gustest`, `gusflop C:` and `gusflop4 C:` (GUS uploads while the floppy and the disk are read), the same with pings, the RAM disk, then Doom for 50 seconds if `C:\DOOM` is on the disk.

The report is `REGIDE.TXT` on the disk, and a copy goes to the stick. The last one is kept as `REGIDE.OLD` on the stick. The PicoGUS must be in GUS mode. The test runs once: the next start of the disk is a normal one. Since then, simulation only: it also copies the games of the stick to the disk if they are not there, and plays Duke Nukem 3D and Rise of the Triad from it. `regress ide sb` takes the Sound Blaster for the sound.

## The real floppy as A: (fd8888)

**Status, 2026-12-24:** first run on the M93p from a FreeDOS stick. Reading passed: 495 sectors, no failed call, slowest access 5 us. Writing passed on a good 360K disk, freshly formatted by `it8888ctl fdc-write-image`: an 88 KB file (176 sectors with the FAT and directory), no failed call, and Windows read it back the same byte for byte. An earlier copy to an old disk had 78 sectors with CRC errors; that disk also failed in Windows, though in other places. Not tried on the card yet: FORMAT and 1.2 MB disks.

`fd8888` stays in memory and answers the BIOS disk calls (INT 13h) for drive 0, so DOS and its programs use the floppy drive on the ISA8888 as A:. Copy `dist\it8dos.exe` and `dist\fd8888.exe` to the DOS stick, then in DOS:

```bat
it8dos setup
fd8888
dir a:
```

`it8dos setup` runs once after the PC was switched on. Both lines can go at the end of `AUTOEXEC.BAT`.

| Command | What it does |
|---|---|
| `fd8888` | loads it, about 53 KB of conventional memory (64 KB before 2026-12-27) |
| `fd8888 /s` | calls, sectors read and written, failed calls, the slowest card access |
| `fd8888 /u` | takes it out of memory (needed before `it8dos test` or `it8dos cards`) |

- 360K, 320K and 1.2 MB disks, told apart by themselves. A 1.2 MB drive is assumed.
- It writes. The first time on a new setup, read a disk first, then write to one you can lose.
- DOS does not read back what it writes. With an old disk, type `verify on` first: then DOS reports a sector that cannot be read back.
- FORMAT works as on any PC with a 1.2 MB drive: a 360K disk needs `format a: /4` (or `/f:360` in DOS 5 and later). Without it DOS formats 1.2 MB.
- The motor goes off 2 seconds after the last use. After that the disk is looked at again, so a changed disk is noticed.
- One card access of 20 ms or more turns A: off until the PC was off at the wall for 30 seconds. A message on the screen says so, and `fd8888 /s` shows the access.
- DOS must have started from another drive than A:. A stick that starts as C: is fine. JEMMEX may be loaded (since 2026-12-27, simulation only); `gusload` loads it.
- A game can play on the GUS while it reads the disk: see [`gus8888` and `fd8888` together](#gus8888-and-fd8888-together).
- Programs that use the floppy controller's own ports (3F0h-3F7h), such as copy-protected games and some disk copiers, do not see the drive.

Simulation (2026-12-24): FreeDOS, MS-DOS 3.3 and MS-DOS 6.22, each started in DOSBox-X with a BIOS that has no floppy drive and a simulated card behind `fd8888`. DIR, COPY both ways, DEL, CHKDSK, a program run from A:, changing between 360K and 1.2 MB disks, no disk, a write-protected disk, a slow access and unloading all did the right thing, and FORMAT did in both MS-DOS versions. Files written to A: were the same bytes in the disk image. `build_watcom.bat sim` builds that version (`fd8888_sim.c`).

## A network card for DOS programs (ne8888)

**Status, 2026-12-27:** passed on the M93p: an address by DHCP and 150 of 150 pings of up to 1472 bytes, with the card's real interrupt, on the backplane. With `gus8888` and `fd8888` at work too: 357 of 357 pings. `ne8888` stays in memory and is a packet driver, which is what mTCP and network games use to reach a network card. It is for an NE2000 (or a card that works like one) at 300h on the ISA8888.

```bat
it8dos setup
ne8888
nettest
```

`nettest` gets an address from the router by DHCP, sends it 150 pings of 32, 1000 and 1472 bytes, checks every byte that comes back, and prints one line, PASS or FAIL.

| Command | What it does |
|---|---|
| `ne8888` | loads it at packet interrupt 60h, about 26 KB. With JEMMEX loaded, `lh ne8888` may put it in upper memory |
| `ne8888 int=61` | the same at another interrupt, 60 to 80 |
| `ne8888 /p` | does not use the card's real interrupt |
| `ne8888 /s` | packets, errors, the slowest card access |
| `ne8888 /u` | takes it out of memory |

- For mTCP, its configuration file needs `PACKETINT 0x60`.
- With the interrupt board it uses the card's real interrupt, on the IRQ the PC gives that PCI line. Without it, the clock chip looks at the card 1024 times a second. With `gus8888` loaded, that one looks at both cards.
- It can be loaded together with `gus8888` and `fd8888`, in any order ([how they share](#gus8888-and-fd8888-together)). A packet waits for the end of a sound upload. While a floppy track comes in, packets of up to 128 bytes still arrive at once and longer ones wait for the end of the track.
- A 16-bit card moves two bytes at a time. In an 8-bit slot, or on the backplane, it moves one and has half the buffer.
- One card access of 20 ms or more stops all three drivers until the PC was off at the wall for 30 seconds.

What was checked, in a simulated PC (QEMU with its own NE2000): all 150 pings right with the real interrupt, with the clock, in 8-bit mode, and next to `gus8888` in both orders of loading. With a real-mode program that read a disk, played on the GUS and pinged ten times a second, all three at once: 193 KB of the disk, all 193 uploads and all 99 pings right. In the list of all port accesses none broke a rule. The card code is also tested on a model of the network chip: 4,000 packets with every length, a full buffer, rubbish in the buffer, a lost cable, and an access that fails at every possible place.

`-dNE_QEMU=1` builds the version for QEMU (`-device ne2k_pci`).

## A PicoGUS in DOS games (gus8888)

**Status, 2026-12-24:** shareware Doom passed on the M93p from a FreeDOS stick, with music and effects: 6047 uploads, every one finished, no slowdown noticed, slowest access 273 us. In simulation only: a real-mode and a DOS4GW test program each did 100 uploads with every interrupt and no wrong byte.

`gus8888` stays in memory. Games find a Gravis UltraSound at 240h, IRQ 5, DMA 1, and it passes their port accesses, uploads and interrupts to the card behind the ISA8888.

It needs two free programs by Baron von Riedesel, which are not in this repository:

| Files | From | For |
|---|---|---|
| `HDPMI32i.EXE` (with the i) | `HXRT223.zip`, [HX](https://github.com/Baron-von-Riedesel/HX/releases) | 32-bit protected-mode games, such as Doom |
| `JEMMEX.EXE`, `JLOAD.EXE`, `QPIEMU.DLL` | `JemmB_v587.zip`, [Jemm](https://github.com/Baron-von-Riedesel/Jemm/releases) | expanded and extended memory, and real-mode games |

For games with a 16-bit DOS extender also take `HDPMI16i.EXE` from the first package ([below](#games-with-a-16-bit-dos-extender-gus16)).

Put them into `gus8888\dist`, then run `gus8888\copy_to_stick.bat E:` with the drive letter of the DOS stick. It copies them, `it8dos`, `fd8888`, `gus8888` and the testbed's Doom, Duke Nukem 3D and Rise of the Triad. Start the PC from the stick and type `doomgus`: it loads all of it, starts Doom and writes the counts to `GUS.TXT`. For another game:

```bat
gusload
cd \game
game
gus8888 /s
```

- `gusload` runs `it8dos setup`, loads the four programs in the right order and sets `ULTRASND=240,1,1,5,5`. It takes the instrument patches from `ULTRADIR`, or from `C:\DOOM\ULTRASND`, or from `C:\ULTRASND`.
- The game's own setup must say Gravis UltraSound, port 240h, IRQ 5, DMA 1. The PicoGUS must be in GUS mode: `it8dos mode gus`.
- `gus8888 /s` shows uploads, interrupts and the slowest card access.
- **The card's real interrupt** (2026-12-26, passed on the M93p with all three games): with the interrupt board on the ISA8888, `gus8888` asks the card when its interrupt comes, instead of 1024 times a second. When it loads it lets the card raise one interrupt, finds the PCI line it comes on, and on an Intel chipset moves that line to another IRQ if it is one that games use for the card (IRQ 5 on the M93p). The next start of the PC puts it back. Without the board, or if the interrupt stops coming, the clock asks the card as before. `the card's own` in `/s` counts them, and `gus8888 /p` or `gusload /p` loads it without.
- `gus8888 /k=35,44,15` before a game types keys into it after 35 seconds (scan codes, here F10 and Y), and again every 5 seconds until it ends. `gus8888 /g=5,50,44,15` plays from 5 to 50 seconds (forward, run, fire, a turn and Space now and then) and then types them; `+1C,1C` behind that types keys before playing, `-02` one in every round. `gus8888 /c=Doom` afterwards prints one line, PASS or FAIL.
- Only from plain DOS: no other memory manager (EMM386, HIMEM) and no other DPMI host first.
- `fd8888` can be loaded too, before or after it: see below.
- To take `gus8888` out of memory, restart the PC.
- Uploads of up to 256 bytes are written by the CPU, larger ones go by DMA: a DMA upload takes about 3 ms however small it is.
- While a game's sound handler runs, no other interrupt gets through, and timer interrupts can get lost. `gus8888` counts them with the timer chip and calls the game's timer handler for them afterwards, so games and music keep their speed. `/s` shows how many.
- Doom's sound library lets interrupts in while it handles one, and at the fourth inside each other the PC stops getting any: a freeze, rare but seen in simulation. `gus8888` holds the timer back when two of a game's handlers are at work, or one that it called itself. If it happens all the same, it sets the timer free within milliseconds (`timer stuck and set free` in `/s`).
- Doom's sound library sometimes leaves an interrupt of the card unanswered for seconds. It is offered again after 1 ms, then after longer and longer times up to 16 ms (`not answered by the game` in `/s`). Before 2026-12-26 that was each millisecond, and Doom stood nearly still or froze (seen in simulation only).
- `clock STOPPED and started again` in the report: the clock chip's interrupt, which everything here depends on, had stopped. Send the eight numbers behind it along: they say why. On the M93p (`00 00 00 C0 00 02 40 00`, 2026-12-26) its interrupt enable bit had been switched off in the clock chip (register B read 02h) with nothing stuck in the interrupt controllers. A later run that day read `00 00 08 C0 08 02 40 00`: the same bit, with the card's own IRQ 11 waiting at that moment. What switches it off is not known yet.
- Duke Nukem 3D's own sound effects on a GUS can sound wrong, also on Windows and on DOSBox-X's own GUS (`docs/dev/DDMA_LOCK_INVESTIGATION.md`).
- Games with a 16-bit DOS extender need one more program: see [below](#games-with-a-16-bit-dos-extender-gus16).
- It uses the clock chip's interrupt (IRQ 8) 1024 times a second, also with the card's real interrupt: the end of an upload needs it. A program that needs that for itself will not run right.
- One card access of 20 ms or more stops all card access. Then power off at the wall for 30 seconds.

`build.ps1` builds it too, or `..\gus8888\build_watcom.bat`. With `sim` it makes `gus8888s.exe` for DOSBox-X, whose own GUS at 260h is then the card.

### Doom from memory (doomgus ram)

**Status, 2026-12-30:** played well on the M93p. `doomgus ram` copies `C:\DOOM` (the program, the WADs and the GUS instruments) to a RAM disk of 24 MB and plays it from there. A disk on the ISA bus reads about 0.5 MB a second, so copying takes about half a minute, and after that no level, song or sound waits for it. When Doom ends, its settings and saved games go back to `C:\DOOM`. If the PC stops before that, they are lost. The copy stays until the restart, so the next `doomgus ram` starts at once. Plain `doomgus` plays from the disk as before.

The RAM disk is `rd8888`: `rd8888 [E:] [kb=24576]` after `gusload` (it needs JEMMEX or HIMEM), 8192 to 64512 KB, `/s`, `/set` and `/u` as with `hd8888`. It uses 14 KB below 640 KB and touches no card.

### gus8888 and fd8888 together

**Status, 2026-12-27:** passed on the M93p with `gusflop` and `gusflop4`: 232 KB read from the floppy while 620 and 566 uploads went to the card, no wrong byte, and the same with the network too. Load both, in either order, for example `gusload` and then `fd8888`. Both must come from the same build: an older one of either is refused.

The two drivers take turns on the card. The rules are those of the floppy next to a sound card in DOSBox-X:

- One DMA transfer at a time. A track takes 0.15 to 0.4 s; an upload that comes in that time waits for its end, and the game runs on. If the game cannot go on without it, the CPU writes the upload instead.
- During an upload the floppy waits, about 3 ms.
- While a track comes in, the sound card's port accesses stay 20 us apart, so notes and volumes go on.
- One access of 20 ms or more stops both drivers.
- A Sound Blaster is different: its DMA stays armed while it plays, so it is [paused for the floppy](#a-sound-blaster-in-dos-games).

`gus8888 /s` and `fd8888 /s` show how often one waited for the other. They find each other through a block of 96 bytes in DOS memory called `IT8SHARE`, which stays until the PC restarts (`it8share.h`).

What was checked, in a simulated PC (QEMU with FreeDOS, JEMMEX and HDPMI32i; its own GUS and floppy controller were the cards, with the time a real track takes): a real-mode and a DOS4GW program read 193 KB from the disk while the GUS got about 200 uploads. Every byte was right, on the disk and in the GUS. In the list of all port accesses no upload ran during a track, none fell into a floppy command, and none came less than 20 us after the one before during a track. A slow access of one driver stopped the other.

`build_watcom.bat` for the two simulated drivers: `fd8888.c` with `-dFD_QEMU=1` and `gus8888.c` with `-dGUS_SIM -dGUS_QEMU`, for `-device gus,iobase=0x260,irq=11,dma=3` and a 1.2 MB floppy image.

### Games with a 16-bit DOS extender (gus16)

**Status, 2026-12-27:** `gustest2` passed on the M93p. That is our own test program: no game with such an extender was there to try.** Many games of 1991 to 1994 run in 16-bit protected mode, with a DOS extender from Borland (`RTM.EXE`, `DPMI16BI.OVL`), Rational Systems (DOS/16M) or Phar Lap (286). `gus8888` alone does not see their port accesses. With `gus16` it does:

```bat
gusload /16
cd \game
game
```

- It needs `HDPMI16i.EXE` (with the i), from the same `HXRT223.zip` as `HDPMI32i.EXE`. Put it into `gus8888\dist` before `copy_to_stick.bat`. Without it everything else works as before.
- `/16` comes first: `gusload /16 /sb`, `gusload /16 /both`, `gusload /16 /joy`. After a `gusload` without it, restart the PC. `regress` and `pgmode` use it by themselves if the file is there.
- Real-mode games and those with a 32-bit extender, such as Doom, go on working next to it.
- `gus16` takes about 18 KB of memory below 640 KB. For a game that needs nearly all of it, leave `/16` out.
- `it8dos dma` comes after `jemmex` and before both hosts: it keeps 128 KB below 16 MB for the card's DMA. HDPMI takes 1/64 of the PC's memory from the bottom up, so with 2 GB or more nothing was left there and `gus8888` stopped with "No 128 KB of XMS memory below 16 MB". `gusload` does it, and `IT8DOS.LOG` gets the list of memory blocks. If there is none, `gus8888` takes 64 KB of the memory below 640 KB instead and says so; `gus8888 /s` shows where it is. Tried in the simulated PC with 32 MB to 8 GB (2026-12-27).
- The two hosts have an order: `hdpmi16i -r -x4` before `hdpmi32i -r -x`. The other way round, 32-bit programs find no host any more. `-x4` tells programs of at most 16 MB of memory, because many of these extenders cannot count further.
- An extender that takes the processor for itself and does not ask for a DPMI host is not caught.
- Each access takes a longer way than one from a 32-bit game. How much longer is not measured on a real PC yet.

What was checked, in a simulated PC: `gustest2` (100 uploads with every interrupt, no wrong byte), alone, with `fd8888` loaded, and after real-mode and DOS4GW tests; `sbtest2` on the PicoGUS's Sound Blaster mode, on a Sound Blaster 16 and with a GUS next to that; Doom and Rise of the Triad with `gus16` loaded.

**Real-mode programs** go through `JEMMEX` and `QPIEMU`, without `/16`. Scream Tracker 3.21 found the GUS with its 1024 KB in the simulated PC and played its own song. Second Reality found it too and loaded its samples, then the screen stayed black; it does the same in that simulated PC without our drivers, so only the real one can tell. It wants 570,000 bytes of free memory below 640 KB: put `DEVICE=C:\JEMMEX.EXE` and `DOS=HIGH,UMB` into `CONFIG.SYS` for it.

## The PicoGUS in its other modes (pgmode)

**Status, 2026-12-27:** on the M93p `it8dos mode gus` switched the card from MIDI to GUS without a power-off, and `regress` passed MIDI and the joystick port next to the GUS. The other modes are simulation only. In DOSBox-X all of it passed on the M93p ([there](../../../../docs/isa8888/dosbox-x.md#the-other-parts-of-a-picogus)).

`it8dos mode` changes the mode of the card, and `gus8888` asks the card which one it is in and gives games the ports of that mode:

| Mode | Games find |
|---|---|
| `gus` | the GUS, and MIDI at 330h |
| `adlib` | AdLib at 388h, and MIDI |
| `psg` | Tandy 3-voice at C0h, 1E0h and 2C0h, CMS / Game Blaster at 220h, and MIDI |
| `midi` | MIDI at 330h |

All of them have the joystick port 201h too, when it is asked for: `gusload /joy`. The gamepad goes into the PicoGUS's own USB socket. Its Sound Blaster mode is [below](#a-sound-blaster-in-dos-games). The CD-ROM drive is not there yet.

Straight after the start of the PC:

```bat
pgmode adlib
```

or `psg`, `midi`, `gus`. It switches the card, loads `gus8888`, tests every part (`pgtest`, `pgtest4`), plays C E G C on each, and with `adlib` and `midi` it runs Doom for 45 seconds with its music there and its effects on the PC speaker. The report is `PGMODE.TXT`; each run adds to it. Then start a game of your own. For another mode restart the PC first, because `gus8888` stays loaded.

By hand it is:

```bat
it8dos mode psg
gusload /joy
cd \game
game
```

- `it8dos mode` saves the mode in the card, resets the slot and the ISA bus so that the PicoGUS starts again, and does the card setup once more. That takes about ten seconds and restarts every card on that ISA8888.
- It does not run while `fd8888`, `ne8888`, `cd8888`, `hd8888`, `id8888` or `gus8888` is loaded, or when DOS was started from a disk on the same ISA8888.
- It resets only a slot that has the ISA8888 alone behind it, on a PCI Express port. Elsewhere, for example in a plain PCI slot, it says so: power off at the wall for 30 seconds, and the card starts in the new mode.
- Real-mode games, which most Tandy, CMS and Roland games are, need `JEMMEX` and `QPIEMU` (`gusload` loads them).
- Old Roland games that use the MIDI port's "intelligent" mode get its interrupt on IRQ 2 (9). No interrupt board is needed: the port's status says when the card asks. A game that has not taken the interrupt over does not get it.
- The sticks are measured in one go and answered in time, as in DOSBox-X, so a game that counts loops gets a steady number.
- The Tandy chip cannot be read, so for that one your ears are the whole test: `pgplay T`.

What was checked, in a simulated PC (QEMU with FreeDOS and a PicoGUS made from its firmware's source): each part from a real-mode and from a DOS4GW program, also next to the network and floppy drivers and next to a playing GUS. Every byte that `PGPLAY` sent to the Tandy chip, the CMS and the AdLib arrived in order. The Roland tune by interrupt played to its end each time.

For the simulated card: `gus8888.c` built with `-dGUS_SIM -dGUS_QEMU`, and `SET PGMODE=2` (1 = GUS, 2 = AdLib, 3 = MIDI, 4 = Tandy and CMS). `it8dos -sim mode psg` tries the switch.

## A Sound Blaster in DOS games

**Status, 2026-12-29:** passed on the M93p with a CT2230, 8 and 16 bits: `regress scsi` with Doom and Duke Nukem 3D, which sounded right. The PicoGUS in this mode, a CT4170 and a CT2940 passed in DOSBox-X on the M93p, on real DOS in simulation only.

`gus8888` gives games a Sound Blaster at 220h too, with its AdLib part at 388h: a card of its own, or the PicoGUS in Sound Blaster mode (then with MIDI at 330h). Straight after the start of the PC, with a disk that has some files in A: and the network cable in:

| Command | Card |
|---|---|
| `pgmode sb` | the PicoGUS: switches it to Sound Blaster mode |
| `pgmode sbcard` | a Sound Blaster card, also with a PicoGUS in GUS mode next to it |
| `pgmode sb16` | a Sound Blaster 16 whose 16-bit sound goes over DMA 5 (CT2230) |
| `pgmode both` | [both cards in one game](#a-sound-blaster-and-a-gus-in-one-game) |

They load `gus8888`, play tones in every way that games use (`sbtest`, `sbtest4`), `pgmode sb` also tries the [CD-ROM drive](#the-picoguss-cd-rom-drive-cd8888), then come tones again while the floppy is read and the network is used, and run Doom for 45 seconds with effects on the Sound Blaster and music on its AdLib part. The report is `PGMODE.TXT`. By hand it is:

```bat
gusload
cd \game
game
```

- `gus8888` takes the Sound Blaster if no GUS answers, or if the PicoGUS is in that mode. With both in the PC it takes the GUS, the Sound Blaster with `gusload /sb`, and both with `gusload /both`.
- `gusload` sets `BLASTER` (`gus8888 /set` prints that line). The game's setup must say the same: 220h, IRQ 5, DMA 1, or DMA 3 for a card next to a GUS. The IRQ is only between `gus8888` and the game, so it need not be the one the card has. For 7 or 10 set `BLASTER` before `gusload`, but Doom gets no sound with 7: it asks the PC's interrupt controller whether that interrupt is real.
- A Sound Blaster 16 also plays 16 bits. They go over the same 8-bit channel, so `H` in `BLASTER` is the same number as `D`.
- With `gusload /dma16` (since 2026-12-29, passed on the M93p with a CT2230 and `sbtest`) they go over the card's own DMA 5, and `H` is 5. The card needs a mixer that takes that channel (CT2230) and the 16-bit part of the slot: test it first with `it8888ctl dma16-test` in Windows. Any other card plays them over the 8-bit channel, and the game does not notice. `gus8888 /s` counts how many sounds went over DMA 5.
- **The sound stops while the floppy is read.** A Sound Blaster's DMA stays armed for as long as it plays, and only one DMA channel may be armed on the ISA8888. So `gus8888` pauses the sound within about 13 ms when the floppy needs the DMA, and it goes on from the same place afterwards. In the simulation it was silent for about 8 s while 193 KB were read. A GUS does not have this: it keeps its sounds in its own memory.
- The network does not stop it.
- `gus8888 /s` shows sounds started, how their ends were noticed, and how often and how long the floppy made it wait.
- The card's real interrupt is not used for a Sound Blaster. `gus8888` asks the card once its DMA says that a block is over.
- `sbtest` alone plays the tones, `sbtest flop` adds the floppy, `sbtest net` the network and `sbtest d:` a disk (`hd8888`). It takes IRQ and DMA from `BLASTER`.

What was checked, in a simulated PC (QEMU with FreeDOS and the core's Sound Blaster model, as DSP 2.01 and 4.11): all tones from a real-mode and a DOS4GW program, every byte that the card took compared with what the program had written, none wrong; IRQ 5, 7 and 10, DMA 1 and 3; the floppy read right with the sound paused; 1000-byte pings meanwhile, all back. Shareware Doom played 45 seconds on each of the two cards with effects and AdLib music: about 4,100 block ends, all but one told by the card, a million bytes compared, none wrong, the PC's clock at 98%.

For the simulated card: `SET PGMODE=5` (the PicoGUS) or `6` (a Sound Blaster 16 alone) with `gus8888.c` built with `-dGUS_SIM -dGUS_QEMU`.

### A Sound Blaster and a GUS in one game

**Simulation only (2026-12-27).** In DOSBox-X it passed on the M93p with Doom. For games that can play music on one card and effects on another: a Sound Blaster card and a GUS, for example a PicoGUS in GUS mode. The two need different DMA channels. The Sound Blaster is on 3 (its jumper, or the card's own setup program), the PicoGUS on 1.

```bat
gusload /both
cd \game
game
```

- The game's setup gets the Sound Blaster at 220h, IRQ 5, DMA 3 and the GUS at 240h, IRQ 3, DMA 1. `gusload` sets `ULTRASND` and `BLASTER` that way. For Doom, `pgmode both` uses `DOOMTWO.CFG`: effects on the Sound Blaster, music on the GUS.
- IRQ 3 is only between `gus8888` and the game. With 7 Doom left most of the GUS's interrupts unanswered, and 11 can be in use by a device of the PC.
- While the Sound Blaster plays it has the one DMA channel, so larger uploads to the GUS go out by the CPU, a little at each clock tick, and take longer: about 0.2 s for 1 KB in the simulation. Most games load their instruments before that, by DMA as usual.
- The GUS's real interrupt is not used with two cards. The clock asks both.
- A stop because of a slow access stops both.
- `sbtest gus` plays the tones while a timer of the GUS runs and its interrupt handler uploads.

What was checked, in the simulated PC with a Sound Blaster 16 and a GUS: `sbtest gus` and `sbtest4 gus`, also while the floppy is read, with every byte on both cards right. Shareware Doom for about a minute with effects on the one and music on the other: 297 uploads, about 3,700 block ends of the Sound Blaster and 3,100 interrupts of the GUS, 900,000 sound bytes compared and none wrong, the PC's clock at 99%.

For the simulated cards: `SET PGMODE=7`.

## A disk on a SCSI card as a drive letter (hd8888)

**Status, 2026-12-29:** `hdtest` passed on the M93p with a BlueSCSI (199 KB/s written and compared, 601 KB/s read). Next to a playing Sound Blaster it failed once, then passed with the fix, with the floppy and the network in use too. `hd8888` stays in memory and gives DOS the disk on a UMAX UDS-IS11 (or another card with a 53C400 or 53C400A) as the next free drive letter. The disk can be a BlueSCSI. Since 2026-12-29 the card can be on the same ISA8888 as the others: `hd8888` then takes turns with `gus8888`, `fd8888` and `ne8888`, in any order of loading.

```bat
it8dos setup scsi
hd8888
dir d:
```

`it8dos` runs once after the PC was switched on, before `gusload` or JEMMEX, and before any other setup: the wake-up port of the SCSI card takes the place of the PicoGUS's control port for the whole boot. Since 2026-12-30 a GUS can be next to it (simulation only so far): `hd8888` puts the card at 280h, a port that no other card here has. If 280h is closed, as after `setup disks`, it takes 340h, or 320h next to a GUS. At 320h the card answers at the MIDI port 330h too, so `gus8888` leaves MIDI out in that boot; load `hd8888` first then. `/port:280`, `/port:340` and `/port:320` choose one, and the line at loading says where the card is. With a second ISA8888 for the SCSI card, `it8dos -c 2 setup scsi` sets that one up.

| Command | What it does |
|---|---|
| `hd8888` | loads it, about 32 KB of conventional memory, and says which letter the disk has |
| `hd8888 e:` | that letter |
| `hd8888 /r` | the disk can only be read |
| `hd8888 /id:3` | the disk with SCSI ID 3. Without it: the first disk on the cable |
| `hd8888 /hand` | not through the card's fast buffer |
| `hd8888 /s` | what was read and written, how fast, commands sent again, the slowest card access |
| `hd8888 /u` | takes it out of memory. No file on the disk may be open |

- DOS uses the first FAT16 (or FAT12) partition. For a blank disk, `ISASCSI C /FORMAT` in [DOSBox-X](../../../../docs/isa8888/dosbox-x.md#a-disk-on-a-scsi-card) makes one. FAT32 does not work.
- Every sector that DOS writes is read back and compared before DOS goes on. Nothing waits in memory, so the PC can be switched off when the prompt is back.
- The card's buffer is tried when `hd8888` loads. If it does not give the same bytes as reading by hand, everything goes by hand, about ten times slower. The fast way needs a 16-bit slot.
- Programs that use a hard disk through the BIOS (FDISK, disk tools) do not see it, unless [the PC started from it](#start-the-pc-from-a-compactflash-card-ideboot).
- With `it8dos setup disks` in place of `setup scsi`, an IDE disk (`id8888`) works next to it (since 2026-12-30, `hdtest` passed on both on the M93p). Load `id8888` first.
- It needs DOS 5 or later and a free letter: `LASTDRIVE=Z` in `CONFIG.SYS`.
- One card access of 20 ms or more turns the disk off until the PC was off at the wall for 30 seconds.

`hdtest d:` tests any drive with files of its own and prints PASS or FAIL. `hdtest d: e:` uses two at the same time and copies between them.

What was checked, in a simulated PC (QEMU with FreeDOS): files of many sizes written, read and compared, also with one write in 50 refused by the disk, and the file system looked at from outside afterwards. Then with `gus8888`, `fd8888` and `ne8888` loaded too, in both orders: a program that plays on the GUS while it reads the floppy and reads and writes the SCSI disk, and pings the router, had every byte right. On one ISA8888 (2026-12-29) the same, and with a Sound Blaster 16 on DMA 1 and 5: its sound did not stop for the SCSI disk. The SCSI card there is a model of ours (`core/tests/scsi_card.h`), so the real card can still surprise. `hd8888.c` with `-dHD_QEMU=1` builds that version.

## A CompactFlash card on a sound card's IDE port (id8888)

**Status, 2026-12-29:** on the M93p `ideboot` used it to copy DOS to a CompactFlash card. `id8888` stays in memory and gives DOS a CompactFlash card (in a CF-to-IDE adapter) or a hard disk on the IDE header of a sound card such as the CT2940 as the next free drive letter. The sound card needs all 16 data lines.

```bat
it8dos setup
id8888
dir d:
```

It is `hd8888` with another disk below it, so the table and the notes above hold, except:

- The normal `it8dos setup` or `setup disks`, not `setup scsi`, which closes the IDE ports for that boot.
- `id8888` goes before `gusload`, `fd8888` and the others: it switches the IDE part of a Plug and Play card on, and the search for it resets the Sound Blaster. After that all of them take turns.
- `id8888 /slave` is for the second drive on the cable. There is no `/id` and no `/hand`.
- `ISAIDE C /FORMAT` in [DOSBox-X](../../../../docs/isa8888/dosbox-x.md#a-disk-on-an-ide-port) makes the partition.

## Start the PC from a CompactFlash card (ideboot)

**Status, 2026-12-29:** on the M93p the PC started from an 8 GB CompactFlash card on a CT2940, and `hdtest c:` passed: 510 KB/s written and compared, 730 KB/s read. Doom with GUS music played well from it (2026-12-30: 9246 uploads, 531 KB/s read, no error). `regress ide` passed with `fd8888` and `ne8888` next to the disk too (2026-12-30: 20 MB read at 558 KB/s, no failed call, slowest access 34 us). If the disk stops, a line that starts with `id8888:` says why. The BIOS cannot see a disk behind the ISA8888: after power-on the bridges are closed and the Sound Blaster's IDE port is off. So the DOS stick starts first and hands over to the disk. DOS then runs from the disk as C:, and the stick is another letter.

1. In Windows, give the card a DOS partition once: `dev_ide.ps1 -Format` ([how](../../../../docs/isa8888/dosbox-x.md#a-disk-on-an-ide-port)).
2. `gus8888\copy_to_stick.bat E:` puts `ideboot` and a folder `CFBOOT` on the FreeDOS stick.
3. Start the PC from the stick after a power-off and type `ideboot`. The first time it copies DOS and the drivers to the disk, then the PC starts from it. `ideboot new` copies them again.

To have it without typing, put the line `ideboot` at the end of the stick's `AUTOEXEC.BAT`. The disk has an `AUTOEXEC.BAT` of its own.

- `id8888 /boot` does the last step alone. It ends DOS without a reset, puts back the BIOS's own interrupts and data area, and starts the disk's first sector with INT 13h answering for it as drive 80h. The PC's own disks move up by one.
- It takes about 34 KB from the end of the memory below 640 KB. `id8888 /s` shows what the disk did.
- No memory manager and no driver that takes a hardware interrupt may be loaded on the stick (`JEMMEX`, `gus8888`, `fd8888`, a keyboard driver). It says so and does nothing then. All of them can be loaded after the start from the disk.
- `gus8888`, `fd8888` and `ne8888` find the disk when they load and take turns with it. Use all of them from the same build: older ones do not know about it.
- `it8dos setup` has run already in that boot. A restart with Ctrl+Alt+Del goes to the stick again.
- A failed access to the card (20 ms or more) stops the disk that DOS runs from. Then only the power switch helps.

[`regress ide`](#started-from-the-ide-disk-regress-ide) tests all of this in one go.

**From a SCSI disk** (since 2026-12-30, simulation only): `scsiboot` does the same with the disk on a SCSI card, and `hd8888 /boot` is its last step. First of all after a power-off. If the disk was formatted before 2026-12-29 it has no code to start from yet: `hd8888 /sys` puts it there, which `scsiboot` does each time. Files and the partition stay as they are.

**The IT8888's own EEPROM does not replace the stick.** It holds up to 51 of the chip's register values, which the chip loads at power-on. It cannot hold a program, the IT8888 has no register for a boot ROM, and neither the bridges above it nor the Sound Blaster's IDE part get set up by it. With the port windows already in the EEPROM, the setup's test for "ran in this boot" would also have to change first.

What was checked, in a simulated PC (QEMU, with FreeDOS): `ideboot` with a stick in the usual configuration, the first time and with DOS on the disk already; files written, read and compared after the start, and the file system looked at from outside; every INT 13h function on all drives; the BIOS's data area moved by DOS before; JEMMEX, `gus8888` and `fd8888` loaded after the start, 235 uploads while a floppy was read, no wrong byte. The IDE disk there is our own model (`core/tests/ide_card.h`).

## The PicoGUS's CD-ROM drive (cd8888)

**Simulation only (2026-12-27).** `cd8888` stays in memory and gives DOS the CD-ROM drive that the PicoGUS makes of a disc image (`.iso`, or `.cue` with `.bin`) on the USB stick in the card. The card has it in its Sound Blaster and USB modes. In DOSBox-X the drive passed on the M93p, with Quake and its CD music.

DOS needs a second program for the drive letter: MSCDEX (Microsoft's), or the free SHSUCDX. Neither is ours, so neither is in this repository. Put `SHSUCDX.COM` into `gus8888\dist`, and `copy_to_stick.bat` takes it along.

```bat
it8dos mode sb
cd8888
shsucdx /D:CD8888
gusload
```

| Command | What it does |
|---|---|
| `cd8888` | loads it, about 30 KB of conventional memory, and waits up to 12 seconds for a disc |
| `cd8888 /s` | what was read, how fast, requests that failed, the slowest card access |
| `cd8888 /u` | takes it out of memory. The drive letter goes first: `shsucdx /U` |

- Games play the disc's music through it: play, pause, go on, stop, and where it is. The music comes out of the card's own jack. How loud it is cannot be changed from DOS.
- It works next to `gus8888` as a Sound Blaster, `fd8888` and `ne8888`. It needs no DMA and no interrupt, so the sound does not stop while the disc is read.
- After another disc image was chosen, DOS is told once that the disc changed.
- For the USB mode: `it8dos mode usb`, then `cd8888`. `gus8888` has nothing to play in that mode.
- It needs a free letter: `LASTDRIVE=Z` in `CONFIG.SYS`.
- One card access of 20 ms or more turns the drive off until the PC was off at the wall for 30 seconds.

`cdtest dev` reads up to 16 MB of the disc twice and plays its music, without a drive letter. `cdtest` alone does that with the files on the drive letter. `pgmode sb` runs both.

What was checked, in a simulated PC (QEMU with FreeDOS and a PicoGUS made from its firmware's source): a disc with one data track and two music tracks, read twice without a difference; play, pause and the position; a disc changed in the middle; an access of 50 ms, after which nothing touches the card any more; and all of it with `gus8888` as a Sound Blaster loaded, also with `fd8888`, and with `ne8888` and its pings. **Not checked: the drive letter.** SHSUCDX and MSCDEX were not run, so their first try is on the PC. `cd8888.c` with `-dCD_QEMU=1` builds the version for the simulation (`SET CDTEST=300` changes the disc after 300 sectors).

## A PicoGFX as a second monitor (pg8888)

**Status, 2026-12-27:** first run on the M93p from a FreeDOS stick. The test passed in all 8 modes, in real mode and with DOS4GW, and Doom and Quake showed on the PicoGFX. In the run with Doom: 9090 pictures, 6,712 bytes and 22.6 ms each on average (about 44 a second), no errors, slowest access 3.9 ms. Text showed two copies half a row apart in that run; this is fixed, and a second run the same day showed it right.

`pg8888` stays in memory, and the VGA monitor on a [PicoGFX](https://github.com/SaxonRah/PicoGFX-ISA) shows what the PC's own monitor shows: the prompt, tools and games. It needs the PicoGUS firmware build 8 or later and the Pico Plus 2 firmware v0.9.

```bat
it8dos setup
pg8888
```

DOS uses one core of the CPU. `pg8888` starts a second one, which looks at the video card, packs what changed and writes it to the card. Games keep their own core, so they should not get slower.

| Command | What it does |
|---|---|
| `pg8888` | loads it: 1.3 KB of conventional memory and 1.4 MB above 1 MB |
| `pg8888 /s` | pictures, bytes and time for each, errors, the slowest card access |
| `pg8888 /off`, `/on` | no picture for a while, and again |
| `pgmodes`, `pgmodes4` | a test (real mode, DOS4GW): a moving picture in each video mode, then PASS or FAIL for what the second core disturbed. Whether the PicoGFX shows it, only you can see |

- It shows text, CGA, 16 colors, 320x200 and the like in 256 colors (also Doom's way with four planes), and VESA modes with 256 colors. VESA modes with more colors are not shown. 640 pixels become 320, so text is small.
- Load it before JEMMEX or EMM386. They can be loaded after it.
- It needs the ISA8888 for itself: `gus8888`, `fd8888` and `ne8888` cannot be loaded with it on the same one yet.
- Those cards can stay in the backplane, but take all IRQ and DMA jumpers off the PicoGFX's own PicoGUS board first ([why](../../../../docs/isa8888/dosbox-x.md#a-picogfx-next-to-other-cards)).
- To take it out of memory, restart the PC.
- It holds the program still for up to half a millisecond at a time while it reads VGA registers, in the clock chip's interrupt (IRQ 8, 1024 times a second). A program that takes that interrupt for itself still gets a picture, but the two can then disturb each other.
- One card access of 20 ms or more stops it until the PC was off at the wall for 30 seconds.

In Windows, `pg8888\build_watcom.bat` builds it and `pg8888\copy_to_stick.bat E:` puts it on the DOS stick with Doom and Quake. On the stick, `pgdos` does everything in one go and writes `PGDOS.TXT`.

What was checked, in a simulated PC (QEMU with two and four CPU cores, FreeDOS, and the PicoGFX's own firmware code as the card): all modes from a real-mode and a DOS4GW program, with and without JEMMEX and HDPMI32i. No register and no byte of video memory was disturbed, and the 256-color picture on the card was the same in every pixel. Damaged data between the card's two boards, no card, a PC with one core and programs that fill all memory did the right thing. `pg8888.c` with `-dPG_QEMU` builds that version.

## What was ported

From the Windows source, this DOS version keeps the parts that matter under DOS:

- raw PCI config access through `0xCF8/0xCFC`
- IT8888 vendor/device scan for `1283:8888`
- PCI command enable: I/O, memory, bus master
- IT8888 default DDMA config writes:
  - `cfg40 = 0x83918381`
  - `cfg44 = 0x83B183A1`
  - `cfg48 = 0x83D30000`
  - `cfg4C = 0x83F383E3`
  - `cfg50 = 0x01FFF023`
  - `cfg54 = 0x8C003F3F`
- DDMA base refresh from config `0x40/0x44/0x48/0x4C`
- direct port I/O read/write
- DDMA arm/start/poll/clear/probe
- virtual 8237 state capture helpers from the Win10 `vdma8237.c`
- PCI-to-PCI bridge I/O window programming helper, equivalent to the Windows `IOCTL_IT8888_BRIDGE_IOWIN` path

## What was removed

The Windows-only pieces are gone:

- KMDF/WDM device creation
- IOCTL queue
- WDF common buffers
- interrupt object / wait queue
- Windows resource mapping and bus interface
- kernel trace ring

In DOS, the process can directly touch PCI config space and I/O ports, and the DMA buffer can be conventional memory, so the design is much flatter.

## Build

after running `Build Environment.lnk` and inside the watcom build env:

original sequence:
```
build_watcom.bat
copy_to_dosfiles.bat
run_dosbox_it8dos.bat
```

rapid testing:
```
build_and_copy.bat
run_dosbox_it8dos.bat
```

or simply:
```
build_copy_run.bat
```

after dosbox is up and running execute 
`it8dos info`

Recommended compiler: Open Watcom C/C++.

---

```bat
build_watcom.bat
```

Equivalent command:

```bat
wcl -ml -3 -bt=dos -k8192 -fe=it8dos.exe dosmain.c dos_pci.c dos_io.c dos_dma.c dos_ddma.c dos_vdma.c dos_svc.c dos_cards.c dos_sim.c
```

Use real DOS or DOS 7/Win9x DOS mode first. DOSBox will not work for real hardware unless you are running on a DOSBox fork with real PCI/port passthrough.

## Basic test sequence

Find the bridge:

```bat
it8dos info
```

Apply the known working IT8888 default init:

```bat
it8dos init
```

Probe DDMA channel 1 register window:

```bat
it8dos ddmaprobe 1
```

Do a basic DDMA arm without starting hardware-side card activity:

```bat
it8dos ddmaarm 1 2 4096
```

Start/unmask after arming:

```bat
it8dos ddmastart 1 2 4096
```

Direction values:

- `1` = ISA device writes to RAM, 8237 write/device-to-memory-ish
- `2` = RAM writes to ISA device, 8237 read/memory-to-device-ish

Default flags for `ddmaarm/ddmastart` are:

```c
IT8888_DDMA_FLAG_MASTER_CLEAR | IT8888_DDMA_FLAG_UNMASK
```

## Bridge I/O window helper

If your PCIe-to-PCI bridge is not forwarding the high alias range, use:

```bat
it8dos bridge <bus> <dev> <fn> 8000 8fff
```

Example shape only:

```bat
it8dos bridge 00 1c 00 8000 8fff
```

Use the actual upstream PCI-to-PCI bridge BDF, not necessarily the IT8888 BDF.

## Build from PowerShell

```powershell
cd C:\Users\<you>\Documents\GitHub\ISA8888\software\drivers\dos\it8dos
.\build.ps1
```

The first run asks for the Open Watcom folder and keeps the answer in `build\watcom-path.txt`. Press Enter for `tools\watcom` in the repository (ignored by git). If the folder has no Open Watcom, the script offers to download the Open Watcom 2.0 snapshot (about 150 MB) and unpack it there. `-Watcom <folder>` picks another folder, `-Clean` rebuilds from scratch. The output is `dist\it8dos.exe` and `dist\fd8888.exe`. Works in Windows PowerShell 5.1 and PowerShell 7.

## GUS upload on the portable service (gussetup, gusup)

`gusup` is the first user of `software/core/hw/service_hw.c` on hardware: the same backend the DOSBox-X bridge uses on Windows, here straight on the IT8888 with no driver. It runs the sequence of `it8888ctl gus-ddma-tone-test` and the bridge's GUS upload: buffer filled, DRAM test, arm + start channel 1, GF1 kick (42h, 41h = 01h), off the bus for the expected time, poll 41h bit 6, finish at once, then a PIO read-back of every byte. Not yet run on the card. It also runs after `it8dos setup`, whose windows are larger.

Boot real DOS (not DOSBox, not a Windows DOS box) with the PicoGUS in GUS mode, then:

```bat
it8dos clock
it8dos path
it8dos gussetup
it8dos gusup
```

- `clock` checks the microsecond clock (PIT) against the BIOS tick: it should print about 219700 us.
- `path` finds the IT8888, the PCI bridge above it and the root port above that, and prints their I/O windows and the IT8888 decode windows. It writes nothing.
- `gussetup` does, once per boot, what Windows does before a GUS run: the IT8888 default init, I/O window 8000h-8FFFh on the root port and then the bridge, bus master on both, and the decode windows cfg5C = E3008340 (GF1 at 8340h) and cfg60 = E4008240 (240h at 8240h). If the boot is set up already it writes nothing: never set up twice in one boot (on Windows a second init with a bridge window froze the PC).
- `gusup [bytes] [dram_addr]` uploads 8192 bytes to DRAM 100h by default (at most 32768, address 16-byte aligned) and checks every byte. It refuses before arming anything if the path is not set up or the GUS DRAM does not answer (an unmasked channel with no card on it froze the PC). It prints the TC time, what the finish saw (cfg04, retries, cfg54) and the slowest bus access. Exit code 0 = verified.

If `gusup` says the IT8888 does not answer after the finish, power off before the next run.

## Without a card: -sim and DOSBox-X

`-sim` runs a command on a simulated machine (`dos_sim.c`) in place of the real ports, so `path`, `gussetup` and `gusup` can be run in DOSBox or DOSBox-X to catch crashes and wrong output before a real DOS boot. Only the PIT and the interrupt controller are real; every PCI config and card port goes to the simulation: root port 00:1C.3, the IT8893 bridge at 03:00.0, the IT8888 at 04:08.0, its DDMA and port windows, a GF1 with 64 KiB of DRAM whose DMA copies from the real DOS buffer and reports terminal count after the time 110 KB/s takes, a floppy controller with a 360K disk, an NE2000, and a PicoGUS's own port with its saved mode. Resets of the slot and the PCI bus work too (`it8dos -sim mode psg`).

The simulated machine lasts one it8dos run, so join commands with ` + ` (each runs only if the one before succeeded):

```bat
it8dos -sim path + gussetup + gussetup + gusup + gusup 32768 0x8000
it8dos -sim:notc gussetup + gusup
it8dos -sim:nocard gussetup + gusup
it8dos -sim:gone gussetup + gusup
it8dos -sim:slow gussetup + gusup 4096
it8dos -sim:asm test sha=63D87868011E
it8dos -sim:stall test
```

| Mode | The simulation | What `gusup` should print |
|---|---|---|
| `ok` (default) | everything answers | `verify ...: 0 mismatches -> OK`, exit 0 |
| `notc` | the GF1 never reports terminal count | `no TC` after 3000 ms, channel finished, exit 7 |
| `nocard` | nothing at the GUS ports | `read FF/FF, want 55/AA ... Nothing armed.`, exit 4 |
| `gone` | the IT8888 stops answering config reads after the finish | 20 retries, `IT8888 NOT ANSWERING`, exit 6 |
| `slow` | each 41h read takes 25 ms | `no TC (a 41h poll was slow)`, exit 7 |
| `asm` | the bridge is an ASM1083 | as `ok`; `test` passes |
| `stall` | as `asm`, and one floppy access takes 50 ms | `test` stops at sector 297 with no further access, exit 6 |

From PowerShell, with the DOSBox-X that `software\emulators\dosbox-x\build.ps1` built (any DOSBox works, since `-sim` touches no card port):

```powershell
cd C:\Users\<you>\Documents\GitHub\ISA8888\software\drivers\dos\it8dos
& "..\..\..\emulators\dosbox-x\upstream\bin\x64\Release SDL2\dosbox-x.exe" -c "mount c dist" -c "c:" -c "it8dos -sim path + gussetup + gusup"
```

The simulation found one real bug before any hardware run: in DOSBox the PIT counter can reload before the timer interrupt shows up, so a clock read came out 55 ms early. `service_hw` took the step back as a 32-bit wrap (71 minutes ahead) and `gusup` reported a slow poll. The DOS clock and `service_hw` now hold the time on a step back.

## Important limitation

The command-line `ddmaarm/ddmastart` commands allocate a DOS buffer, arm/start, print status, then exit. That is useful for low-level register testing, but a real card transfer needs the ISA device programmed while the buffer still exists. For GUS/PicoGUS, the next step is adding a specific command that:

1. allocates the DOS DMA buffer,
2. fills it with sample data,
3. programs the GUS/PicoGUS GF1 registers,
4. arms IT8888 DDMA,
5. triggers the card-side DMA request,
6. polls/completes,
7. optionally verifies RAM/card contents.

This source is structured so that command can be added in `dosmain.c` without touching the low-level library.

---

- The PCI bus scan loop now uses `unsigned int` loop counters. The old `u8 bus; bus < 256` loop never terminated because an 8-bit value can never become 256. In DOSBox this made `it8dos init` appear to do nothing.
- The build uses `-3` because PCI config access uses 32-bit port I/O through `0xCF8/0xCFC`, so a 386+ real-mode target is the correct baseline.
- `dos_dma.c` includes `<malloc.h>` for `_fmalloc/_ffree`.
