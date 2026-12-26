# IT8888 DOS bring-up utility

This is a DOS-side port of the current Windows/KMDF IT8888 VDMA/DDMA bring-up code.
`it8dos` is a plain DOS test utility; `fd8888` is a small resident driver that makes the real floppy drive A:, and `gus8888` one that gives DOS games the PicoGUS.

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
- Exit code: 0 pass, 1 bad options, 2 not run, 5 a test failed, 6 card access stopped or no setup possible: power off.
- Options: `disk=1200k` (or `360k-250`, `320k`, `320k-250`), `out=<file>` for an image of the disk, `skip=fdc,gus,ne2k`.
- `it8dos setup` does only the card setup, `it8dos cards` the setup and the list. The list ends with the DMA channels of the cards that answer; `it8dos test` allows only those. A second run in the same boot writes nothing to the setup. After `gussetup` or `init` it refuses: restart the PC first.
- `it8dos cards` and `it8dos test` also switch on ISA Plug and Play cards (since 2026-12-26, simulation only) and list what each got. `setup vga` opens port 102h for a VGA card in place of the Plug and Play port.
- The setup also opens the PicoGUS's control port (since 2026-12-26, passed on the M93p the same day), so the list shows its firmware and mode. The mode is changed in Windows ([how to](../../../../docs/isa8888/testbed.md#picogus-gus-or-sound-blaster)).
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

or `regress sha=839D351F1C97` with the start of the disk's SHA-256, if you know it. It takes about six minutes and needs no key.

| Step | What it does |
|---|---|
| cards | `it8dos test`: each card alone, then uploads and NE2000 checks while a whole floppy is read |
| floppy as A: | `fd8888`, then every file in the disk's root folder is copied to `C:\FLOP` |
| real-mode GUS test | `gustest`: 100 uploads with their interrupts, parts read back, one second of timer |
| Doom, Duke Nukem 3D, Rise of the Triad | the first level with music and effects for about 45 to 55 seconds each: `gus8888` types the keys, runs forward and fires, and then quits the game. Rise of the Triad waits at its menu for up to 26 seconds first |

- If a game is still playing two minutes after it began, the keys did not reach it: quit it by hand, the run goes on.
- `the PC's clock at 100%` is the DOS clock against real time while the game ran. Below that, timer interrupts got lost and the game and its music ran slowly by about as much.
- A game passes if it came back to DOS and all its uploads finished. Whether it sounds right, only you can hear.
- A line `.... Doom: started` with nothing after it: the PC froze there. The last report is kept as `REGRESS.OLD`.
- The network card is tested without the network: address and buffer RAM only.
- The disk is only read.
- It runs once after each start of the PC.
- `CONFIG.SYS` must have `STACKS=18,512`. Without it, or with smaller stacks such as `9,256`, FreeDOS crashed in Duke Nukem 3D (invalid opcode, or a freeze). `copy_to_stick.bat` writes one if the stick has none.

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
| `fd8888` | loads it, about 64 KB of conventional memory |
| `fd8888 /s` | calls, sectors read and written, failed calls, the slowest card access |
| `fd8888 /u` | takes it out of memory (needed before `it8dos test` or `it8dos cards`) |

- 360K, 320K and 1.2 MB disks, told apart by themselves. A 1.2 MB drive is assumed.
- It writes. The first time on a new setup, read a disk first, then write to one you can lose.
- DOS does not read back what it writes. With an old disk, type `verify on` first: then DOS reports a sector that cannot be read back.
- FORMAT works as on any PC with a 1.2 MB drive: a 360K disk needs `format a: /4` (or `/f:360` in DOS 5 and later). Without it DOS formats 1.2 MB.
- The motor goes off 2 seconds after the last use. After that the disk is looked at again, so a changed disk is noticed.
- One card access of 20 ms or more turns A: off until the PC was off at the wall for 30 seconds. A message on the screen says so, and `fd8888 /s` shows the access.
- DOS must have started from another drive than A:. A stick that starts as C: is fine. No EMM386 or JEMM386.
- Programs that use the floppy controller's own ports (3F0h-3F7h), such as copy-protected games and some disk copiers, do not see the drive.

Simulation (2026-12-24): FreeDOS, MS-DOS 3.3 and MS-DOS 6.22, each started in DOSBox-X with a BIOS that has no floppy drive and a simulated card behind `fd8888`. DIR, COPY both ways, DEL, CHKDSK, a program run from A:, changing between 360K and 1.2 MB disks, no disk, a write-protected disk, a slow access and unloading all did the right thing, and FORMAT did in both MS-DOS versions. Files written to A: were the same bytes in the disk image. `build_watcom.bat sim` builds that version (`fd8888_sim.c`).

## A PicoGUS in DOS games (gus8888)

**Status, 2026-12-24:** shareware Doom passed on the M93p from a FreeDOS stick, with music and effects: 6047 uploads, every one finished, no slowdown noticed, slowest access 273 us. In simulation only: a real-mode and a DOS4GW test program each did 100 uploads with every interrupt and no wrong byte.

`gus8888` stays in memory. Games find a Gravis UltraSound at 240h, IRQ 5, DMA 1, and it passes their port accesses, uploads and interrupts to the card behind the ISA8888.

It needs two free programs by Baron von Riedesel, which are not in this repository:

| Files | From | For |
|---|---|---|
| `HDPMI32i.EXE` (with the i) | `HXRT223.zip`, [HX](https://github.com/Baron-von-Riedesel/HX/releases) | 32-bit protected-mode games, such as Doom |
| `JEMMEX.EXE`, `JLOAD.EXE`, `QPIEMU.DLL` | `JemmB_v587.zip`, [Jemm](https://github.com/Baron-von-Riedesel/Jemm/releases) | expanded and extended memory, and real-mode games |

Put those four into `gus8888\dist`, then run `gus8888\copy_to_stick.bat E:` with the drive letter of the DOS stick. It copies them, `it8dos`, `fd8888`, `gus8888` and the testbed's Doom, Duke Nukem 3D and Rise of the Triad. Start the PC from the stick and type `doomgus`: it loads all of it, starts Doom and writes the counts to `GUS.TXT`. For another game:

```bat
gusload
cd \game
game
gus8888 /s
```

- `gusload` runs `it8dos setup`, loads the four programs in the right order and sets `ULTRASND=240,1,1,5,5`. It takes the instrument patches from `ULTRADIR`, or from `C:\DOOM\ULTRASND`, or from `C:\ULTRASND`.
- The game's own setup must say Gravis UltraSound, port 240h, IRQ 5, DMA 1. The PicoGUS must be in GUS mode.
- `gus8888 /s` shows uploads, interrupts and the slowest card access.
- **The card's real interrupt** (2026-12-26, passed on the M93p with all three games): with the interrupt board on the ISA8888, `gus8888` asks the card when its interrupt comes, instead of 1024 times a second. When it loads it lets the card raise one interrupt, finds the PCI line it comes on, and on an Intel chipset moves that line to another IRQ if it is one that games use for the card (IRQ 5 on the M93p). The next start of the PC puts it back. Without the board, or if the interrupt stops coming, the clock asks the card as before. `the card's own` in `/s` counts them, and `gus8888 /p` or `gusload /p` loads it without.
- `gus8888 /k=35,44,15` before a game types keys into it after 35 seconds (scan codes, here F10 and Y), and again every 5 seconds until it ends. `gus8888 /g=5,50,44,15` plays from 5 to 50 seconds (forward, run, fire, a turn and Space now and then) and then types them; `+1C,1C` behind that types keys before playing, `-02` one in every round. `gus8888 /c=Doom` afterwards prints one line, PASS or FAIL.
- Only from plain DOS: no other memory manager (EMM386, HIMEM) and no other DPMI host first.
- Not together with `fd8888`: take that out first (`fd8888 /u`).
- To take `gus8888` out of memory, restart the PC.
- Uploads of up to 256 bytes are written by the CPU, larger ones go by DMA: a DMA upload takes about 3 ms however small it is.
- While a game's sound handler runs, no other interrupt gets through, and timer interrupts can get lost. `gus8888` counts them with the timer chip and calls the game's timer handler for them afterwards, so games and music keep their speed. `/s` shows how many.
- Doom's sound library lets interrupts in while it handles one, and at the fourth inside each other the PC stops getting any: a freeze, rare but seen in simulation. `gus8888` holds the timer back when two of a game's handlers are at work, or one that it called itself. If it happens all the same, it sets the timer free within milliseconds (`timer stuck and set free` in `/s`).
- Doom's sound library sometimes leaves an interrupt of the card unanswered for seconds. It is offered again after 1 ms, then after longer and longer times up to 16 ms (`not answered by the game` in `/s`). Before 2026-12-26 that was each millisecond, and Doom stood nearly still or froze (seen in simulation only).
- `clock STOPPED and started again` in the report: the clock chip's interrupt, which everything here depends on, had stopped. Send the eight numbers behind it along: they say why. On the M93p (`00 00 00 C0 00 02 40 00`, 2026-12-26) its interrupt enable bit had been switched off in the clock chip (register B read 02h) with nothing stuck in the interrupt controllers. A later run that day read `00 00 08 C0 08 02 40 00`: the same bit, with the card's own IRQ 11 waiting at that moment. What switches it off is not known yet.
- Duke Nukem 3D's own sound effects on a GUS can sound wrong, also on Windows and on DOSBox-X's own GUS (`docs/dev/DDMA_LOCK_INVESTIGATION.md`).
- Games with a 16-bit DOS extender do not work.
- It uses the clock chip's interrupt (IRQ 8) 1024 times a second, also with the card's real interrupt: the end of an upload needs it. A program that needs that for itself will not run right.
- One card access of 20 ms or more stops all card access. Then power off at the wall for 30 seconds.

`build.ps1` builds it too, or `..\gus8888\build_watcom.bat`. With `sim` it makes `gus8888s.exe` for DOSBox-X, whose own GUS at 260h is then the card.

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

`-sim` runs a command on a simulated machine (`dos_sim.c`) in place of the real ports, so `path`, `gussetup` and `gusup` can be run in DOSBox or DOSBox-X to catch crashes and wrong output before a real DOS boot. Only the PIT and the interrupt controller are real; every PCI config and card port goes to the simulation: root port 00:1C.3, the IT8893 bridge at 03:00.0, the IT8888 at 04:08.0, its DDMA and port windows, a GF1 with 64 KiB of DRAM whose DMA copies from the real DOS buffer and reports terminal count after the time 110 KB/s takes, a floppy controller with a 360K disk, and an NE2000.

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
