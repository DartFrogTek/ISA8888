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
| `dev_sb.ps1` | PicoGUS in Sound Blaster mode | `.\dev_sb.ps1 -CardOpl` (Doom; without `-CardOpl` there is no music), `.\dev_sb.ps1 -Game duke3d` |
| `dev_sb.ps1` | the same, with a game of your own | `.\dev_sb.ps1 -Dir C:\GAMES\X -Run X.EXE`; `-Cd` adds [the CD-ROM drive](#the-cd-rom-drive) |
| `dev_sb.ps1` | Sound Blaster 16 CT2230 ([setup](testbed.md#a-sound-blaster-16-ct2230)) | `.\dev_sb.ps1 -Card sb16-ct2230 -CardOpl` |
| `dev_sb.ps1` | the same card, [16-bit sound over DMA 5](#16-bit-sound-over-dma-5) | `.\dev_sb.ps1 -Card sb16-ct2230 -Game duke3d -Stereo -Dma16` |
| `dev_sb.ps1` | Sound Blaster 16 CT4170, Plug and Play ([setup](testbed.md#a-plug-and-play-sound-blaster-16-ct4170)) | `.\dev_sb.ps1 -Card sb16-ct4170 -CardOpl` |
| `dev_ide.ps1` | a CompactFlash card or hard disk on a sound card's IDE port as C: ([more](#a-disk-on-an-ide-port)) | `.\dev_ide.ps1 -Format` |
| `dev_scsi.ps1` | the disk on a SCSI card as C: ([more](#a-disk-on-a-scsi-card)) | `.\dev_scsi.ps1 -Format` |
| `dev_pgus.ps1` | PicoGUS in its other modes ([more](#the-other-parts-of-a-picogus)) | `.\dev_pgus.ps1 adlib -Joy` |
| `dev_ne2k.ps1` | NE2000 | `.\dev_ne2k.ps1` |
| `run_test.ps1` | any card and program profile | `.\run_test.ps1 -Program doom -Card sb20-picogus` |
| `dev_floppy.ps1` | the floppy drive on a DTK PII-101 FDC | `.\dev_floppy.ps1` (live A:), `-Snapshot` (whole-disk image first) |

`dev_gus_doom.ps1` and `dev_sb.ps1` switch a PicoGUS to the mode they need when only the other one answers (since 2026-12-26; `dev_sb.ps1` passed on the M93p with a card in GUS mode, `dev_gus_doom.ps1` with a card in Sound Blaster mode only in simulation; both use [`picogus_mode.ps1`](testbed.md#picogus-gus-or-sound-blaster)). That takes about 10 s and resets every card on that ISA8888.

Each runner checks the card and driver state before it starts DOSBox-X and writes its log and trace into `software\testbed\hdd`.

The `[isa8888]` settings are documented in [`glue/isa8888.conf.example`](../../software/emulators/dosbox-x/glue/isa8888.conf.example).

## The real floppy as A:

`[isa8888] card = fdc` turns the floppy drive on the card's FDC (87F0h) into a read-only A: in DOSBox-X. There is no image file: each sector DOS asks for is read from the disk at that moment, a track at a time, over DDMA channel 2 (`software/core/cards/isa8888_floppy.c`, it8888ctl fdc-image's proven sequence). A program that reads waits for it as on a real PC, about 4 s for the first read, then about 0.3 s per new track, and sound, timer and keyboard interrupts go on meanwhile (`fdc background = false`: all of DOSBox-X waits). A sector that keeps its CRC error after the retries reaches DOS with the bytes as read, and the DOSBox-X log names it.

Once per boot, set the FDC's window: `it8888vdma\tests\dev_fdc_readid.ps1` (its card setup also allows DMA channel 2). Then `run\dev_floppy.ps1` starts DOSBox-X with `conf\fdc-live.conf`, mounts A: and lists it. In DOSBox-X, `ISAFLOP` reads a swapped disk, `ISAFLOP /U` unmounts and `ISAFLOP /S` shows the read counters.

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

- The script's card setup opens a window for each card. It also allows DMA channels 1 and 2 when both cards answer. Since 2026-12-24 the [setup](testbed.md#one-card-setup-per-boot) is the same for every card.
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

- The [card setup](testbed.md#one-card-setup-per-boot) opens the network card's ports too, whichever script runs it.
- `N:` in the guest is `software\testbed\hdd\net`: the packet driver (INT 60h) and mTCP. It needs `NE2000.COM` and `DHCP.EXE` there.
- With `-Net`, `gusflop` first gets an address by DHCP. During the second read of the disk it also pings the gateway ten times a second with 1000 bytes and compares every byte that comes back.
- Network accesses wait for the end of a PicoGUS upload, and are at least 20 us apart while a floppy track comes in.
- In a conf file: `net = true`, with `net base` (default 300) and `net irq` (default 3), next to `card = gus` and `floppy = true` (or `video = true`).

### Two sound cards in one game

A Sound Blaster with a free DMA channel and a PicoGUS in GUS mode (or a GUS) can sit on one ISA8888 and play in the same game: Doom's effects on the Sound Blaster, its music on the GUS. Passed on the M93p on 2026-12-26, on the sixth run: clean effects and good music for 79 seconds of Doom with a lot of shooting, and 1 of 7370 sound blocks late. Fit and test the cards one at a time first ([testbed](testbed.md#a-ct2230-next-to-a-picogus)).

```powershell
# in software\emulators\dosbox-x\run
.\dev_sb.ps1 -Card sb16-ct2230 -GusMusic
```

- Doom loads its instruments into the GUS first. The window stands still for about 15 seconds.
- In a conf file: `card = sb`, `gus = true`, with `gus base` (default 240), `gus irq` (default 5) and `gus dma` (default 1). The Sound Blaster needs another IRQ and DMA channel. DOSBox-X's own `[gus]` must be off.
- The Sound Blaster's DMA channel stays armed while it plays. A GUS upload in that time goes over the ports instead of DMA. Uploads before that, such as Doom's instruments, use DMA.
- The time each GUS access takes passes in DOS too, so that the game keeps up with the Sound Blaster. In the first run on the cards (2026-12-26) it did not: the music was good, but the effects became slow and garbled.
- The card plays the effects about 46 ms after the game's DMA position says (`sb lag us`, 46500 with `gus = true`; `dev_sb.ps1 -DelayMs 70` for more). E1M1's music makes some 6000 GUS accesses a second, in bursts of 20 ms and more, and Doom mixes its effects only a few ms ahead. In the second run (2026-12-26) the effects went bad now and then for that reason. The DMA position also waits for a game that looks at it late, so that the game mixes every piece. When DOSBox-X closes, the log says how often this reserve ran out.
- On a Sound Blaster 16, Doom asks the card whether an interrupt is its own. While Doom catches up, the card has often forgotten it, so the bridge answers yes until Doom has served it. Without that, Doom ignored those interrupts and never caught up (third run, 2026-12-26). `sim sb16 = true` makes the simulated card a Sound Blaster 16 for this.
- Doom also loses an interrupt that comes while it mixes. Then the bridge waited for Doom and Doom for the next interrupt, until the reserve was used up (fourth and fifth run, 2026-12-26). The bridge now asks again after a few ms.
- Doom writes the pitch of every note to the GUS in each tick, mostly the same value. Those repeats stay off the bus while the Sound Blaster's DMA runs.
- While the Sound Blaster's DMA runs, the GUS is used at least 20 us apart, and every write to it is followed by a read. A slow access on either card stops both.
- When DOSBox-X closes, the log counts the GUS uploads and the accesses during the Sound Blaster's DMA.
- Not together with the floppy, the network card or `hardware irq`.

### A real interrupt

For an ISA8888 with the small board that pulls the slot's INTA# from the ISA IRQs. It needs driver 0.7.3. Passed on the M93p on 2026-12-25 with an NE2000 (`dev_ne2k.ps1 -HwIrq -Internet`: 252 interrupts, all served, 0.43 ms on average until DOS's IRQ), and with a PicoGUS in Doom and a PicoGUS, NE2000 and floppy controller together (`gusflop`: no wrong byte, no lost ping). `card = generic` is tested in simulation only.

1. Once: `irq_try.ps1 -On` in `it8888vdma\tests`, from an administrator PowerShell. Again after a driver reinstall. After a restart of the PC the interrupt has to be asked for again: the scripts with `-HwIrq` do that by themselves, from an administrator PowerShell. With a conf file only, run `irq_try.ps1 -On` again. Otherwise the cards are polled.
2. A PicoGUS, also with `-Net` and `-FloppySlot`: `dev_gus_doom.ps1 -HwIrq`, or `hardware irq = true` with `card = gus`. After a driver reinstall, restart the PC first.
3. An NE2000 alone: `dev_ne2k.ps1 -HwIrq`, or `hardware irq = true` in a conf file with `card = ne2k` or `card = generic`. `irq` is the guest's IRQ.

- The card raises the IRQ in DOS itself. DOSBox-X does not poll it.
- With `card = ne2k` or `generic` nothing in this knows the card. The driver switches the interrupt line off when a card asks, and on again when DOS has finished its interrupt routine. If the card still asks, DOS gets another IRQ.
- All ISA IRQs share one wire. With `card = gus`, DOSBox-X reads the status of the PicoGUS and the network card once when the wire fires, and raises the IRQ of the card that asked. While the wire is quiet it reads neither, except for one check every 50 ms.
- That check finds a card that asks and gets no interrupt, for example with its jumper off. After three times it is polled as before, and the log says so.
- A floppy controller pulls the wire too, for a moment after each command. That is counted in the log as "from neither".
- `card = ne2k` and `generic` are for one card. Other cards may stay fitted if they do not hold their IRQ.
- If the driver has no interrupt, the log says why. The PicoGUS and the NE2000 are then polled as before, and a `generic` card has no IRQ.
- When DOSBox-X closes, the log counts the interrupts and how long they took to reach DOS.

### 16-bit sound over DMA 5

**Passed on the M93p on 2026-12-29 with a CT2230 on the backplane:** Duke Nukem 3D in 16-bit stereo at 11 kHz for five minutes, 13 MB over DMA 5, every sound interrupt from the card, clean sound with left and right the right way round. Changing between 8 and 16 bits in one run has only been tested in simulation. A Sound Blaster 16 can ask for its 16-bit sound on a 16-bit DMA channel, the `H5` in `SET BLASTER=A220 I5 D1 H5 T6`. With `dma16 = 5` in `[isa8888]` a game may do that:

```powershell
.\dev_sb.ps1 -Card sb16-ct2230 -Game duke3d -Stereo -Dma16
```

- The card plays it over its own DMA 5 when its mixer register 81h takes that channel. The CT2230 does, the Plug and Play cards do not. It must sit in the 16-bit slot or on a backplane with the 16-bit part connected; [`dma16-test`](testbed.md) checks that first.
- With any other card, or a second one on the same ISA8888, the game still gets its DMA 5 and the card plays the sound over its 8-bit channel. The log says so.
- The driver runs one channel at a time. When a game changes between 8 and 16 bits, the bridge finishes one channel and arms the other before the start command reaches the card. That takes some 10 ms.
- When DOSBox-X closes, the card's mixer and the driver's channels are put back. After a crash, run `it8888ctl setup` once.
- Without `dma16` nothing changes: 16-bit sound goes over DMA 1 (`H1`).

### A 16-bit NE2000 in an 8-bit slot

A Realtek RTL8019 type card checks the slot width at reset. In an 8-bit slot it moves only bytes and has 8 KB of buffer RAM instead of 16 KB. DOS packet drivers expect a 16-bit card, so the bridge shows them one: it moves each word as two bytes and keeps the receive ring inside the 8 KB. `ne2k bus = auto` (the default) finds the width from the card's PROM; `8` and `16` set it by hand. Passed on the M93p on 2026-12-23 with DHCP, the pings above and a TELNET session to telehack.com (`dev_ne2k.ps1 -Internet`).

If DHCP stops at once with only its version text, look at `software\testbed\hdd\net\MTCP.CFG`: it needs the line `PACKETINT 0x60`. The scripts write a new file when that line is missing.

## A card with memory or a BIOS

For cards with a BIOS or RAM between C8000 and EFFFF. A PicoMEM has its own setting, `card = picomem`, [below](#a-picomem). Tested in simulation only, not run on a card yet. It needs driver 0.5.

1. After a full power-off, set the card up: `software\testbed\card_memory.ps1`. The scan shows where the card's memory is.
2. Put that area in `memory`, and keep DOS out of it:

```ini
[isa8888]
enabled = true
card    = generic
ports   = 300-307
irq     = -1
dma     = -1
memory  = d0000-d3fff

[dos]
umb = false
ems = false
```

- A card BIOS inside that area runs when DOSBox-X starts, as on a PC.
- The areas are whole 4 KB pages, with commas between several. For C8000-CFFFF, also set `private area in umb = false`.
- A card BIOS is read once and then runs from a copy, as a PC does with shadow RAM. `bios copy = false` turns that off, for a BIOS with registers in its own area.
- Every other guest access is one driver call, so a program that runs from the card's RAM is slow.
- `boot card = true` starts the guest from the card's BIOS (its INT 19h) in place of DOSBox-X's own DOS.
- If the memory cannot be used, the log says why and the ports still work.
- The card's IRQ does not reach the guest with `card = generic`, unless `hardware irq = true` ([above](#a-real-interrupt)).
- A VGA card has its own setting, `card = vga`, below.

## A card that takes data at several ports

For a card such as PicoGFX, where ports next to each other all take the next byte of the same data. DOSBox-X splits a 16-bit or 32-bit write into bytes, and each byte is one trip to the card of about 5 us. With `wide ports` such a write goes to the bus as one access, and the IT8888 makes the byte cycles.

```ini
[isa8888]
enabled = true
card    = generic
ports   = 2a0-2af:86a0
wide ports = 2a8-2af
```

- It is for `card = generic`, one range inside `ports`, and writes only.
- The program has to use `REP OUTSW` or `REP OUTSD`. A 32-bit write needs a port that is a multiple of 4.
- Do not use it on a card whose ports mean different things.
- Writes in a row wait in DOSBox-X and go to the driver as one list (it8888vdma with PORT_BATCH), before any other access to the card and at the latest after 1 ms. DOSBox-X's log says at the end how many driver calls it took. Passed on the M93p on 2026-12-27 with a PicoGFX (firmware build 7): 150 KB in 0.27 s, checksums right.
- A program can ask DOSBox-X to go on while its writes are on their way (2026-12-29, simulation only). It reads the last two of the wide ports as 16 bits (2AEh here): A888h means yes, and from then on a thread sends all writes to the card in order, and a read of the card waits for them. A 32-bit write to the last four (2ACh) puts a wait in that line, for a bit of a status port: the bits to wait for, plus 256 times the bits that mean an error, plus 65536 times the port. After an error, or 3 s, the rest is dropped until the next read. A 32-bit read of 2ACh does not wait: how many writes are in the line, and bit 31 if they are being dropped. It needs `irq = -1`, `dma = -1`, no `memory` and no `trace io`. PicoGFX's GLIDE2X.OVL uses it.
- Before that list, one driver call per write passed on the M93p on 2026-12-27 with a PicoGFX: 150 KB in 0.40 s by 32-bit writes, checksums right.

## A PicoGFX as the monitor

[PicoGFX](https://github.com/SaxonRah/PicoGFX-ISA) is a graphics card made of a PicoGUS and a Pico Plus 2, with its own VGA connector. With `screen = picogfx` its monitor shows whatever the DOS program shows. The DOSBox-X window stays, for the keyboard and mouse. Passed on the M93p on 2026-12-27: Doom's whole attract mode and a level played by hand, 4,356 pictures, 27 a second. Before that DOSBox-X crashed after 15 s, three times, which looked like a frozen PC: the sender wrote past the end of a list on the stack for some picture sizes, which is fixed. The C: prompt, Doom started from it and back to the prompt passed the same day: 1,027 pictures, no errors. So did Quake at 320x200: 2,109 pictures, no errors, up to 35 a second. Its `timedemo demo1` gave 21.1 fps, so there DOSBox-X is the limit and not the card. Drawing 70 screens a second takes much of its time: with `frameskip = 1` under `[render]` and `cycles = max 105%` it is 41.3 fps. With `output = surface` under `[sdl]` too it is 84.5: without a driver for the PC's graphics chip (Microsoft Basic Display Adapter) Windows draws OpenGL with the processor. The card gets up to 35 pictures a second, about what it can take. With `frameskip = 0` it is 61.6 fps and the card always gets the newest picture, which felt better to play; it is what PicoGFX's `game.conf` has. With the Pico Plus 2's firmware v0.9 the pictures are Huffman coded, about a third fewer bytes for Doom and Quake, 0 errors on the card (`screen try = packed` sends them as before). In simulation these pass too: text, 16 and 256 colors, palette fades, damaged data.

```ini
[isa8888]
enabled = true
card    = generic
ports   = 2a0-2af:86a0
screen  = picogfx
```

- It needs PicoGUS firmware build 8, Pico Plus 2 firmware v0.8, and an it8888vdma with PORT_BATCH. Without PORT_BATCH it works, but slowly.
- In the PicoGFX repository, `demo\pgfx.ps1 dos` opens a C: prompt this way (`.\pgfx.ps1 dos C:\GAMES` with your own folder as C:, one without a space in its path), `demo\pgfx.ps1 game` starts Doom, and `.\pgfx.ps1 game C:\GAMES\KEEN KEEN4E.EXE` your own game.
- The card shows 320 by up to 240 pixels in 256 colors. A wider or taller picture loses pixels, and the brightest of each group stays. Text with 80 columns and 25 lines gets its own small letters, 3 by 7 pixels; lines and accented letters stay as they are, and 50 lines are hard to read. `mode co40` gives large letters.
- Only what changed is sent, packed. The game does not wait: when the card is still busy, a newer picture replaces the one that waits.
- The link between the card's two boards runs at 12.5 MHz (speed 8). After errors on it DOSBox-X lowers it by one step at a time. The log says so, and gives the card's reason for each picture that failed. After five failures in a row it stops sending.
- `screen file = <file>` keeps the packed pictures, and when each one was sent in `<file>.txt`, on the disk before the card gets them. `screen = record` does that without using the card.
- The DOS program does not see the card's ports. Sound is DOSBox-X's own.
- The log ends with the pictures drawn and sent, their size, and how many a second the card could take.

### A PicoGFX next to other cards

A network card (300h), a floppy controller (3F0h) and a PicoGUS as the sound card (240h/340h, control port 1D0h) can stay in the backplane, used or not. The PicoGFX answers only at 2A0h-2AFh. Passed on the M93p on 2026-12-29 with all four in: the setup found each, `pgfx.ps1 speed` had no errors up to 12.5 MHz and sent 33 pictures a second, and the slowest access took 33 us. Used with the PicoGFX fitted but idle, the other three passed the same day: `regress.ps1`, and Doom with PicoGUS sound, floppy and network card.

- **Take all IRQ and DMA jumpers off the PicoGFX's PicoGUS board.** It uses neither, but its firmware holds its IRQ and DMA request lines low. With a jumper on, that works against the card that has the same line. This is from the PicoGUS v1.2 circuit diagram; the one for 2.0 is not public. The PicoGUS that makes sound keeps its jumpers.
- The setup is the usual one, `it8888ctl setup` once after each start of the PC. `FITTED:` should say `fdc gus ne2k picogfx`. A tool from before 2026-12-29 does not name the PicoGFX, but sets it up all the same.
- On real DOS `pg8888` and PGQUAKE want the ISA8888 for themselves.

**Picture on the PicoGFX and sound from the PicoGUS in one game** (passed on the M93p on 2026-12-29 with Doom: picture, music and effects right, about 20 pictures a second, 4,296 sound uploads and no errors on either card. The same with a floppy disk read and the NE2000's packet driver loaded: 5,786 uploads, no errors, slowest access 42 us. No floppy read fell together with a sound upload there, and there was hardly any network traffic; the 3dfx games with PicoGUS sound are not tried yet):

```ini
[isa8888]
enabled   = true
card      = gus
gfx ports = 2a0-2af:86a0
screen    = picogfx
```

- `run\dev_gus_doom.ps1 -PicoGfx` does this for Doom. Add `-App duke3d`, `-App rott` or `-App secondreality` for those, and `-Net` or `-FloppySlot` for the other two cards.
- For a program that uses the PicoGFX itself, leave out `screen` and set `wide ports = 2a8-2af`. In the PicoGFX repository `demo\pgfx.ps1 screamer -Gus` does that for the 3dfx games; the game's own sound setup has to say Gravis UltraSound.
- The two share the bus. A picture goes out in pieces of up to 32 bytes, about 50 us each, and only when the sound card has been quiet for 30 us, but at the latest after 1 ms. So the sound card hardly waits.
- While a sound goes to the PicoGUS by DMA, pictures wait: about 8 ms per KB. A game that loads its sounds once, such as Doom, loses little. One that sends its whole sound output that way takes a large part of the bus: 22 kHz 8-bit mono is about a sixth of it, 16-bit stereo two thirds.
- An access of 20 ms by either card stops all of them, as always.
- It is for `card = gus`. A Sound Blaster keeps its DMA running from start to end, with a pause after every other access, and that leaves no time for pictures.

## A PicoMEM

DOS programs get the PicoMEM's own 4 MB of expanded memory (EMS), in DOSBox-X's DOS or in a DOS that boots from the card. Tested in simulation only (2026-12-24: the published PicoMEM 2 BIOS, its PMEMM driver, all 255 pages written and read back), not run on a card yet. It needs driver 0.5.

1. Take all the IRQ and DMA jumpers off the card: DOSBox-X does not need them, and with one on, the card can work against another card on the same line. Leave its emulated cards (network, sound, CD-ROM, clock) off in its setup. After a full power-off: `software\testbed\card_memory.ps1 -PicoMem`. The scan should list a 16 KB BIOS at D0000.
2. Put `PMEMM.EXE` and `PM2000.COM` from the [PicoMEM's drivers](https://github.com/FreddyVRetro/ISA-PicoMEM/tree/main/drivers) in `software\testbed\byo\picomem`.
3. From an administrator PowerShell: `software\emulators\dosbox-x\run\dev_picomem.ps1`.
4. The first time, press S when it says "Press S for Setup". On the Memory page set EMS Port to 2A8. EMS Addr then shows E000. Esc saves and goes on. The card remembers this.

DOS then starts with "Installation completed - 4080K RAM Available". `EMMSTAT` and programs that use EMS see the card's memory. DOSBox-X's own EMS is off.

- `-Net` also loads PM2000, the packet driver for the PicoMEM's WiFi network card (an NE2000 at 300h). Set the WiFi up on the card first. Not tested in any way yet.
- `-Boot` boots from the disk images on the card's MicroSD in place of DOSBox-X's own DOS (`boot card = true`). For EMS there, put `DEVICE=PMEMM.EXE /n` in that disk's `CONFIG.SYS`. The `[autoexec]` section does not run.
- `-Irq 5`: the interrupt the guest sees (3, 5, 6 or 7; 7 if left out). No jumper has to match it.
- `-Sim <bios.bin> [-Floppy <image>]` runs a simulated card with that BIOS. `card_memory.ps1` saves the BIOS of a real card to a file.
- **Speed.** Reads and writes at rising addresses go to the driver up to 1 KB at a time, so block copies are limited by the 8-bit ISA bus (at most about 1 MB/s, worked out, not measured). A single read somewhere else is one driver call.
- **The interrupt is read, not wired.** The IT8888 does not pass the card's interrupt to the PC. The PicoMEM also sets a byte in its shared memory, and DOSBox-X reads that byte once per ms and raises the interrupt in the guest.
- **DOSBox-X's own DOS starts through the card's boot code**, because the PicoMEM sets its memory up there. For that one step DOSBox-X shows the card's "PicoMEM boot" setting as off. The setting on the card does not change.
- D6000-DFFFF is the card's too, for its upper memory (PM RAM and PSRAM Extension in its setup).
- Its BIOS address can be changed in `config.txt` on the MicroSD card. Then set `memory`; the default is `d0000-effff`.
- Not supported yet: its Sound Blaster and GUS (their ports and DMA are not opened).

## A VGA card

A VGA card on the ISA8888 becomes the guest's video card: its own BIOS runs at start and the picture is on the monitor plugged into the card. The DOSBox-X window only takes the keyboard. Tested in simulation only (2026-12-24, with two free VGA BIOSes: text, 320x200 and 640x480), not run on a card yet. It needs driver 0.5.

1. Fit the VGA card alone. After a full power-off: `software\testbed\card_memory.ps1 -Vga`. It opens the VGA ports and the card's memory, saves the card's BIOS and checks that the card answers.
2. Start DOSBox-X from an administrator PowerShell: `software\emulators\dosbox-x\run\dev_vga.ps1`.

`dev_vga.ps1 -Sim <bios.bin>` runs it with a simulated card and that BIOS file, with no card and no picture.

- **The card must decode 10 address bits.** The VGA ports 3B0h-3DFh plus 8000h are where the IT8888 has its DMA registers, so they go out 400h higher, at 87B0h-87DFh, as the floppy controller's do at 87F0h. A card that decodes all 16 bits does not answer there. The setup script and DOSBox-X both check this and say so, and DOSBox-X then keeps its own video.
- **Graphics are slow.** Every byte crosses an 8-bit ISA bus. Writes at rising addresses go to the driver up to 1 KB at a time, but each read is a driver call of its own. Text and still pictures should be fine, fast games not.
- In a conf file (`conf\vga-card.conf`): `machine = cga` in `[dosbox]`, so DOSBox-X brings no video BIOS of its own, and `umb = false`, `ems = false`, `private area in umb = false` in `[dos]`. If one is missing, the log says which.
- The card's BIOS is read once and then run from a copy, as a PC does with shadow RAM.
- Its interrupt is not connected. With `card = vga`, `floppy = true` needs a second ISA8888. Next to a PicoGUS it does not ([below](#video-sound-network-and-floppy-on-one-isa8888)).

### A card type for each game

The SerdaVision HDMI can be 13 different cards, one at a time, and its DOS program SVSET changes the type at once, without a restart ([manual](https://serdaco.com/downloads/SerdaVisionHDMI/SerdaVision-HDMI-Manual.pdf)). `dev_vga.ps1` does that before a game starts. Tested in simulation only (2026-12-24): text on CGA, Hercules, MDA and Tandy, graphics on CGA, Hercules and Tandy with every byte read back, and the switch with a stand-in for SVSET. No SerdaVision tried yet, and it is not known yet whether it answers at 87B0h-87DFh.

1. Put SVSET from the SerdaVision's software in `software\testbed\byo\serdavision`.
2. Put each game in `software\emulators\dosbox-x\run\video_games.psd1`, with its card type and the DOS commands that start it.
3. `.\dev_vga.ps1 -Game doom`. Or without the list: `.\dev_vga.ps1 -Type cga -Run "cd \games\x; x"`.

- A short first DOSBox-X run does the switch, a second one starts the game with the PC set to match (`machine`). DOSBox-X closes when the game ends. The card keeps its type until the PC is switched off.
- Types: `vga`, `svga`, `vgaxt`, `ega`, `egaxt`, `cga`, `colorplus`, `pc1`, `tandy`, `hercules`, `incolor`, `mda`.
- A CGA, Hercules, MDA or Tandy card has no BIOS. DOSBox-X's BIOS drives it, as a PC's does. That also works for a real card of that type: `-NoSwitch`.
- In a conf file, `machine` says what the guest expects: `cga` for VGA, EGA and CGA types, else `hercules`, `mda` or `tandy`. The log warns when the card does not fit.
- `-Sim none -Type cga` runs a simulated card and prints its text screen at the end.

### Video, sound, network and floppy on one ISA8888

A video card can join the PicoGUS on a backplane, with or without the NE2000 and the floppy controller. Tested in simulation only (2026-12-24): DMA uploads and floppy reads while a program draws and reads back what it drew, on simulated cards, with no wrong byte. The network card has no simulation. No video card tried yet.

```powershell
# in software\emulators\dosbox-x\run, after a full power-off, as administrator
.\dev_gus_doom.ps1 -Video vga -Slot asm1083                                 # Doom, picture on the card, sound on the PicoGUS
.\dev_gus_doom.ps1 -Video vga -Net -Slot asm1083 -FloppySlot asm1083        # the network card and the floppy too
.\dev_gus_doom.ps1 -Video vga -App gusflop -Slot asm1083 -FloppySlot asm1083 # the test
.\dev_vga.ps1 -Sim none -Type cga -GusFlop                                  # that test with simulated cards, no card needed
```

- The first script after a power-off sets all the cards up. In that boot `dev_vga.ps1` and `dev_gus_doom.ps1` without `-Video` work too.
- `-Video` takes the card types above. With SVSET in `software\testbed\byo\serdavision` it switches a SerdaVision to that type first. Without it, or with `-NoSwitch`, the card is used as it is.
- The IT8888 has six port windows, and this uses five: 300h-37Fh (NE2000 and PicoGUS), 240h-24Fh (PicoGUS), 780h-7FFh (video and floppy controller), 46E8h and 102h. Since 2026-12-26 `it8888ctl setup` opens 102h only with `setup vga` ([why](testbed.md#one-card-setup-per-boot)): run that first if a VGA card stays silent.
- That setup passed on the M93p on 2026-12-24 behind the ASM1083 with the other three cards and no video card: `gusflop -Net` made 2099 DMA uploads, read all 80 track sides the same and had 533 of 533 pings answered, with no wrong byte and no slow access (slowest 32 us).
- Video accesses wait for the end of a PicoGUS upload. While a floppy track comes in they go out in pieces of 16 bytes, at least 20 us apart, so drawing is slower then.
- In a conf file: `video = true` next to `card = gus`, with the `machine` and `[dos]` settings of `conf\vga-card.conf`.

## The other parts of a PicoGUS

**Passed on the M93p on 2026-12-27:** `dev_gus_doom.ps1 -Midi -Joy`, Doom at 98% speed with effects on the GUS, music on a Roland SC-88 and a steady stick on an Xbox gamepad. Also `dev_pgus.ps1 adlib -Joy` (Doom's music, 2.1 million card accesses, none slow) and `dev_pgus.ps1 psg` (the Tandy and CMS tune). Doom's PC speaker effects passed there too. Quake with its CD music passed too (`dev_pgus.ps1 usb`), and Space Quest III with Tandy, Game Blaster and Roland sound (`-Dir`, `-Run`). The parts themselves [passed on the card](testbed.md#the-rest-of-the-picogus). Rebuild DOSBox-X first (`build.ps1`), or the joystick is not steady.

| Command | What you get |
| --- | --- |
| `.\dev_pgus.ps1 psg` | a test program: C E G C on the Tandy chip and the CMS, then the joystick's numbers |
| `.\dev_pgus.ps1 adlib` | Doom with its music on the AdLib and its effects on the PC speaker; `-Joy` to play it with the gamepad |
| `.\dev_pgus.ps1 midi` | Doom with its music on a synthesizer at the MIDI jack |
| `.\dev_pgus.ps1 psg -Dir C:\GAMES\MI -Run MONKEY` | your own game, in any of the modes. `-Machine tandy` for one with Tandy graphics, `-Speaker` for one that uses the PC speaker |
| `.\dev_pgus.ps1 usb` | [the CD-ROM drive](#the-cd-rom-drive) as D: |
| `.\dev_gus_doom.ps1 -Midi` | Doom with its effects on the GUS and its music on the synthesizer |
| `.\dev_gus_doom.ps1 -Joy` | the gamepad in a GUS game |

- Ports: Tandy C0h, 1E0h and 2C0h, CMS 220h, AdLib 388h, MIDI 330h, joystick 201h. The script switches the PicoGUS to the mode first, which takes about 15 s.
- An AdLib or a MIDI port cannot play recorded sounds, so in those modes Doom's effects are PC speaker beeps, as they were on an AdLib PC. DOSBox-X plays them on Windows' own sound output, not on the PicoGUS's jack. For AdLib music with the recorded effects, use the Sound Blaster mode: `picogus_mode.ps1 sb`, then `dev_sb.ps1 -CardOpl`.
- The gamepad goes into the PicoGUS's own USB socket. Doom asks you to centre it, then to push it into two corners, each time with button A. In Doom, A fires, B opens doors, hold X to run and Y to move sideways.
- The bridge measures the sticks in one go and answers the game in the game's own time. A game counts loops to measure a stick, and DOSBox-X runs in bursts, so on the bare port the count would jump.
- Some old Roland games use the MIDI port in its "intelligent" mode: the card keeps the time and asks for each note with an interrupt. Since 2026-12-27 the game gets it on IRQ 9, the IRQ 2 of an old PC (`midi irq` in a conf file, -1 = off). It needs no interrupt wire: the bridge sees in the port's status when the card asks. The test tune passed on the M93p on 2026-12-27; no game that needs the interrupt has been tried yet. `.\dev_pgus.ps1 midi -Test` plays C E G C, then four chords by interrupt, and says PASS or FAIL.
- Those games were written for a Roland MT-32. On another synthesizer the notes are right but the instruments may not be.
- The mouse port is not passed on, because DOSBox-X has the mouse of the PC.

### The CD-ROM drive

Added 2026-12-27. The test disc passed on the M93p that day: 4 MB at 165 KB/s, no error. So did Quake, installed from its CD and played with its CD music. In its `usb` mode the PicoGUS is a Panasonic CD-ROM drive, and its disc is an image on a USB stick: an .iso, or a .cue with its .bin, in the top folder of a FAT32 stick in the card's USB socket. The card takes the first one by name.

| Command | What you get |
| --- | --- |
| `.\dev_pgus.ps1 usb` | D: is the disc. With the test disc `PGTEST.ISO` its 4 MB file is copied to C: and compared |
| `.\dev_pgus.ps1 usb -Run SETUP` | starts a program on the disc. C: is `software\testbed\hdd\cd`, to install to |
| `.\dev_pgus.ps1 usb -Dir C:\GAMES\X -Run X` | an installed game that wants its CD: C: is that folder, D: the disc |
| `.\dev_sb.ps1 -Cd -Dir C:\GAMES\QUAKE -Run QUAKE.EXE -Cycles max` | the same, with the card as a Sound Blaster: effects and CD music. Quake passed on the M93p on 2026-12-27: both at a good level, 815,000 card accesses, none slow |

- CD music comes out of the PicoGUS's own jack. It needs an image with music tracks (.cue and .bin).
- Reading goes at about 165 KB/s, a little more than a 1x drive.
- The `usb` mode has no sound card, so a game's other sound is the PC speaker (`-Speaker`) or MIDI. The `sb` mode has the drive and a Sound Blaster: use `dev_sb.ps1 -Cd` for it. The sound goes on while the disc is read.
- After a change of discs the next look at the drive shows the new one. DOSBox-X's `DIR` prints the old label once more.
- In a conf file: `250-253` in `ports`, and `imgmount d ISA8888-CD -t iso`. No CD driver is needed in DOSBox-X's DOS.

## A disk on an IDE port

**Passed on the M93p on 2026-12-29** with a CT2940 and an 8 GB CompactFlash card, formatted there and with Doom copied to it and started: 30 MB read at 383 KB/s, 22 MB written and compared at 137 KB/s, nothing sent twice, slowest access 40 us. A hard disk and a slave have not been tried. A CompactFlash card in a CF-to-IDE adapter, or a hard disk, on the IDE header of a sound card such as the CT2940 is C: in DOSBox-X. The card needs all 16 data lines. Elevated, DOSBox-X closed, in `software\emulators\dosbox-x\run`:

| Command | What it does |
| --- | --- |
| `.\dev_ide.ps1 -Format` | a blank disk: makes one DOS partition (FAT16, at most 2 GB), then the disk is C: |
| `.\dev_ide.ps1 -Format -Erase` | the same for a disk with something on it. **All of it is lost** |
| `.\dev_ide.ps1` | C: is the disk |
| `.\dev_ide.ps1 -Dir C:\GAMES\KEEN -CopyTo KEEN` | copies that folder of this PC to `C:\KEEN` on the disk |
| `.\dev_ide.ps1 -Run KEEN\KEEN4E` | starts a program on the disk |
| `.\dev_ide.ps1 -ReadOnly` | nothing is written to the disk |

- It needs a boot with the normal `it8888ctl setup`, which it runs itself in a fresh boot. In a boot with `setup scsi` the IDE ports are closed: power off first.
- What DOS writes is on the disk within half a second. Every sector is read back and compared. A command that fails is sent again after a reset of the drive, three times.
- The disk it formats can start FreeDOS: its boot sector loads `KERNEL.SYS` from the root directory.
- In DOSBox-X, `ISAIDE /?` has the rest: a slave drive, what was read and written. One of `ISAIDE` and `ISASCSI` at a time.
- In a conf file: `1340-1347:85e8,1348:87ee` in `ports`, `ide port=1340`, `ide control=1348`, and `isaide c`. The port must be on: `it8888ctl ide-test` does that, once per boot.
- Rebuild DOSBox-X first (`build.ps1`).

## A disk on a SCSI card

Passed on the M93p on 2026-12-27 with a BlueSCSI v2: it made the partition and copied 21 MB to it, all read back and compared, reading at 317 KB/s and writing with the comparison at 113 KB/s. The BlueSCSI refused three writes (3/0C/02, a bad transfer to its own SD card) and took them when they were sent again. If yours refuses many, try another SD card. The disk on a UMAX UDS-IS11 (a BlueSCSI, or a real SCSI hard disk) becomes C: for DOS programs. Test the card first with [`scsi-test`](testbed.md#a-scsi-card).

| Command | What it does |
| --- | --- |
| `.\dev_scsi.ps1 -Format` | a blank disk: makes one DOS partition (FAT16, at most 2 GB), then the disk is C: |
| `.\dev_scsi.ps1` | C: is the disk |
| `.\dev_scsi.ps1 -Dir C:\GAMES\KEEN -CopyTo KEEN` | copies that folder of this PC to `C:\KEEN` on the disk |
| `.\dev_scsi.ps1 -Run KEEN\KEEN4E` | starts a program on the disk |
| `.\dev_scsi.ps1 -ReadOnly` | nothing is written to the disk |

- The script needs a boot with `it8888ctl setup scsi`, and runs that itself after a power-off. In a boot with the normal `setup`, power off first.
- A disk with anything in its first 64 KB is not formatted.
- What DOS writes is on the disk within half a second, and is read back and compared. Close the DOSBox-X window before you switch the disk off.
- A write that the disk refuses is sent again, up to four times. If it is still refused, nothing more is written, and the script says FAIL. A file copy that stopped there leaves the disk's file table incomplete: start again with a blank image (`fsutil file createnew`, see [the test](testbed.md#a-scsi-card)) and `-Format`.
- The card's fast mode is tried at every start, 16 bits at a time first. For that the card has to be in the ISA8888's own 16-bit slot, or on a backplane whose connector has the 16-bit part. When `scsi-test` says `FAST MODE: none`, the script leaves it out. If a byte is wrong in it, the rest goes by hand, about four times slower. Linux limits writes on this chip because some of them corrupt longer ones, so writes go out 512 bytes at a time here too. `-Slow` does all of it by hand.
- DOSBox-X waits for the card. A DOS program's interrupts get their time after every 4 KB, so its sound goes on.
- Sound is DOSBox-X's own Sound Blaster, on Windows' sound output.
- In DOSBox-X, `ISASCSI /?` has the rest: another disk on the cable, read only, what was read and written.
- The card goes to the first of the ports 280h, 340h, 220h and 320h that no other card has, so a GUS can stay in (since 2026-12-30, passed on the M93p at 320h). `-ScsiPort 0x280` picks one.
- In a conf file, for a card at 340h: `1340-134f:8340,1379:8379,1779:8779` in `ports`, `scsi port=1340`, `scsi wake=1779`, and `isascsi c`. The card must be awake: `it8888ctl scsi-test` wakes it, once per boot. With `scsi wake`, DOSBox-X wakes it again if it hangs in the fast mode.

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
