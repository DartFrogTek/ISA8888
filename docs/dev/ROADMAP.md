# ISA8888 software (IT8888 driver and DOSBox-X bridge): roadmap

Items for later. The order to do them in comes first, then the details of each.

## Order: first to last

Agreed 2026-12-22, by what unblocks what. The sections below are in the same order.

Plug and play comes before native DOS on purpose. It goes in core, so DOS gets it too.

**Do first: small jobs that make everything after them safer**

1. [Hardware regression runs](#hardware-regression-runs): catches breakage from every item below.
2. [TLA714 captures from the dev PC](#tla714-captures-from-the-dev-pc): shows the real bus cycles around a failure, so every item below is easier to debug.
3. [Hardware interrupts after the circuit change](#hardware-interrupts-after-the-circuit-change): works since 2026-12-25 on DOS, in Windows and in DOSBox-X. The circuit is on the new PCBs. Left: their other three interrupt lines, and a few smaller points.
4. [Several ISA8888 cards](#several-isa8888-cards): moved up on 2026-12-23, while the interrupt parts are late. First run with two cards passed the same day. Both cards in one DOSBox-X passed the same day.
5. [Runtime DMA channel allow mask](#runtime-dma-channel-allow-mask): ends the power-off after each mask change. Written with the item above. The two-card run used a separate mask for each card (04 and 0A); changing it at runtime still needs its own check.
6. [Sleep, hibernate and Fast Startup](#sleep-hibernate-and-fast-startup): start with the resume check that refuses card access; setting up again can wait.

**Next: the plug and play goal**

7. [Recovery without a power-off](#recovery-without-a-power-off): what it shows about resets and repeat setup feeds autoconfiguration. Also here: [slot power](#slot-power-a-check-in-the-control-panel-and-a-power-switch-board), a check in the control panel and a power switch board, to clear a wedge without sleep.
8. [Full autoconfiguration without a reboot](#full-autoconfiguration-without-a-reboot): needs the runtime mask, and is safer with recovery.
9. [Core modules: one module per function](#core-modules-one-module-per-function): autoconfiguration and new card types plug into these. New functions come one at a time.
10. [ISA Plug and Play cards](#isa-plug-and-play-cards): probably the most common cards users will try.
11. [Card control app: taskbar icon and volume control](#card-control-app-taskbar-icon-and-volume-control): shows and sets what the items above provide. Also here: [ISA I/O recovery time](#isa-io-recovery-time-a-setting-for-each-card-setup), for sound cards that are picky about timing.
12. [Reference board: everything connected, everything optional](#reference-board-everything-connected-everything-optional): added 2026-12-28. The next board revision, before any production run.
13. [Release for end users](#release-for-end-users): once setup needs no scripts. Start the driver signing paperwork earlier.

**Then: real DOS and more platforms**

14. [Native DOS support and testing, higher in the stack](#native-dos-support-and-testing-higher-in-the-stack): the resident DOS driver is the base for the throttler. Since 2026-12-27 with a plan for [everything DOSBox-X can do and DOS cannot yet](#the-dosbox-x-to-dos-pass).
15. [More operating systems: Windows XP to 11, and Linux](#more-operating-systems-windows-xp-to-11-and-linux): added 2026-12-28, with the Linux driver moved up into it. The core already compiles for 32-bit Windows XP; the driver and the tools need work.
16. [CPU throttler for real DOS (DOSBox-X style cycles)](#cpu-throttler-for-real-dos-dosbox-x-style-cycles): the no-card prototype can start any time; the full version needs the DOS driver.
17. [Other emulators](#other-emulators): 86Box also covers Windows 3.1, 95 and 98 guests.

**Last: bigger or narrower jobs**

18. [16-bit cards and ISA bus masters](#16-bit-cards-and-isa-bus-masters): SCSI and VGA depend on it.
19. [Card BIOS ROMs](#card-bios-roms): needs the ISA memory cycles from the 16-bit item.
20. [Motherboards with an IT8888 on board](#motherboards-with-an-it8888-on-board): needs a board to test on.
21. [ISA over LPC](#isa-over-lpc): a different bus backend, with open questions about DMA on new boards.
22. [Direct DMA and IRQs on ICH5 boards](#direct-dma-and-irqs-on-ich5-boards-low-priority-to-investigate): helps only a few old boards.
23. [Windows interrupt straight from boot](#windows-interrupt-straight-from-boot-low-priority): a convenience, the scripts already ask for it again after a restart.
24. [What switches the DOS timer off](#what-switches-the-dos-timer-off-low-priority): `gus8888` starts it again by itself.
25. [An online game on FreeDOS, all on ISA cards](#an-online-game-on-freedos-all-on-isa-cards-future-task): a showcase that puts the DOS drivers above together. Its parts can be done one at a time.

## Left to test on hardware

Added 2026-12-27. Everything here is written and has passed in simulation. Take a line out when it has passed on a real card.

**Can be done now**

| What | How | Needs |
| --- | --- | --- |
| Everything on real DOS that fits the cards, in one go (2026-12-30): the PC started from the SCSI disk, SCSI and IDE disk together, sound and disk on the same CT2940, Duke Nukem 3D and Rise of the Triad from the IDE disk, the PicoGUS's other modes and its CD-ROM drive, two sound cards in one game | [`regress all`](../../software/drivers/dos/it8dos/README_DOS.md#everything-that-fits-the-cards-regress-all), once with each set of cards | the DOS stick, a floppy with some files |
| An old Roland game that needs the MIDI port's interrupt (the test tune passed) | [`dev_pgus.ps1 midi -Dir -Run`](../isa8888/dosbox-x.md#the-other-parts-of-a-picogus) | such a game, e.g. from [this list](https://dosdays.co.uk/topics/mt32_game_compat.php) |
| 16-bit sound on the CT4170 and CT2940 | `sb-step-test 7 mode=autoinit session=1 sb16=2` | those cards |
| Plug and Play cards on real DOS | `it8dos setup` | the same cards |
| The floppy as A: on real DOS: FORMAT, 1.2 MB disks | [`fd8888`](../../software/drivers/dos/it8dos/README_DOS.md) | the floppy controller with a drive or the Gotek |

**Waiting for parts**

| What | How | Waits for |
| --- | --- | --- |
| Serial and parallel ports | [`io-test`](../isa8888/testbed.md#a-multi-io-card) | the GM16C452 card (ordered) |
| Game port, IDE and floppy of a multi-I/O card | `io-test` | a Prime 2 or Winbond card |
| Card memory, video | [`mem-open`, `card = vga`](#16-bit-cards-and-isa-bus-masters) | the SerdaVision or the TVGA8900 (ordered) |
| PicoMEM: BIOS, EMS, disks, network | `card = picomem` | the PicoMEM 2 (ordered) |
| Four interrupt lines | [driver 0.7.4](#hardware-interrupts-after-the-circuit-change) | a board with the new PCB |

**Not written yet:** the PicoMEM 2's sound cards, USB mouse, joystick and clock; 16-bit DMA for games other than Sound Blaster 16 sound on channel 5 (that is `dma16 = 5` in DOSBox-X, passed on the M93p on 2026-12-29 with a CT2230 and Duke Nukem 3D; `dma16-test` passed on channel 5 the same day: the IT8888 counts words there, and `ddma.c` still writes a byte address and count, so the DOSBox-X backend passes a shifted buffer offset), 16-bit memory and bus mastering; network cards that are not NE2000 (3Com 3C509); sound cards with a mode of their own (Windows Sound System, Pro Audio Spectrum 16).

## The goal: a plug and play ISA bus

Added 2026-12-20.

The software side should behave like a plug and play ISA bus. The driver finds every IT8888 and every bridge above it, then sets up all it can without user steps: windows, DMA channels, interrupts and the cards behind them. User steps that today stand in for this:

- `set_channel_mask.ps1` and a full power-off for each mask change;
- the per-card setup scripts (`dev_sb_setup`, `dev_fdc_readid`, `dev_ne2k_prom`) and their fixed window values;
- the reboot after each change of configuration.

Most of the items below serve this goal. Each one says what exists today and what to find out first.

## Hardware regression runs

Added 2026-12-20.

**Status, 2026-12-22:** first version written, `software/testbed/regress.ps1` ([testbed.md](../isa8888/testbed.md)). It covers floppy, GUS and NE2000. Since 2026-12-24 one run tests every fitted card in one boot, and the floppy and the PicoGUS at the same time; passed four times, and once more with the write test, on the M93p with all three cards. Floppy passed on the card: 360K disk, two full reads with the same SHA-256, 0 retries. GUS passed on 2026-12-23 behind the IT8893: two runs, each one 8 KB and ten 512-byte DDMA uploads, 0 mismatches. On 2026-12-23 the first run of a new boot also matched the saved ASM1083 bridge path.

**Why:** each core change on 2026-12-20 was checked on the card by hand: floppy READ ID, a write test, a full image, and a `bridge-path` diff against the old log.

**To do:** one testkit script on the card machine that runs a fixed set and compares against known-good results:
- floppy READ ID, write test and image hash;
- GUS DDMA upload and verify;
- NE2000 PROM read;
- `bridge-path` and `state` diffs.

It reports pass or fail, and every core change gets a run. Cards that aren't fitted are skipped, not failed.

## TLA714 captures from the dev PC

Added 2026-12-22.

**Why:** when a test freezes the PC, the Windows log stops and we guess at the last bus cycle. The TLA714 logic analyzer sees the real PCI and ISA cycles. If the dev PC controls it, each test run can save the Windows log and the bus capture together.

**How: over the network, not GPIB.** Tektronix's remote control for the TLA600/TLA700 is the [TLA Programmatic Interface](https://download.tek.com/manual/077039700RevA.pdf) (TPI). It is a COM interface, used on the TLA itself or from another PC over TCP/IP (DCOM). The parts of the manual read so far don't mention GPIB. Calls we need:

- `LoadSystem` and `LoadTrigger`: load a saved setup or trigger.
- `Run`, `Stop` and `GetRunStatus`: control a capture.
- `ExportData` and `GetData`: get the samples out. File paths without a machine name are on the TLA's own drives.

**How it connects:** a small helper script on the TLA calls TPI locally, asks the dev PC for work over HTTP and sends the data back. Windows 2000 can run it as it is, with no install and no DCOM setup. Direct DCOM from Windows 10 stays the fallback: it needs `dcomcnfg` changes on both sides, and is untested between such different Windows versions.

**Status, 2026-12-22:** the first test passed on the TLA, `software/testbed/tla` ([README](../../software/testbed/tla/README.md)). The dev PC started a capture and read 1000 samples back from LA 1. The probe cards are not here yet, so no bus signal has been captured.

**The TLA714:** Windows 2000 Pro, TLA software 4.4.075, on the dev PC's network. Modules: TLA7M4 and TLA7N4, the 7M4 being the older of the two. The [TLA7N4](https://www.tek.com/en/datasheet/tla7n4-logic-analyzer-module) has 136 channels. Before the first test, LA 1 (slots 1-2) held 32,768 samples and LA 2 (slots 3-4) held 524,306, with the settings the TLA had then. LA 1 is the TLA7M4 and LA 2 the TLA7N4.

**Status, 2026-12-31:** the probe cards are in use, ISA on LA 1 and PCI on LA 2. The standard setup, with named signals, is saved on the TLA as the system `standard`. One capture holds both buses on one time base: a memory read and GUS DMA were followed from PCI to ISA. `regress.ps1 -Tla` passed its first run with a PicoGUS and saved both buses at its first DMA byte.

**Steps:**

1. Done 2026-12-22: the dev PC starts a capture and gets the data back. `stop` during a capture works too (2026-12-31).
2. Done 2026-12-31, both in one capture. Save one TLA setup each for PCI and ISA, with named signals, once the probe cards are here. Decided 2026-12-22: the TLA7N4 takes PCI and the TLA7M4 takes ISA. Find out if both can run in the same capture, on one time base.
3. Triggers for our failures, such as a bus that stops in the middle of a cycle. The TLA keeps the cycles from before the trigger. An [untested idea](../../software/testbed/tla/README.md#a-trigger-for-a-freeze) is written down: an ISA strobe that stays low for over 100 us.
4. Done 2026-12-31, passed with a PicoGUS: [`regress.ps1 -Tla`](../isa8888/testbed.md#with-the-logic-analyzer) arms the TLA before a run and puts the capture in the run's folder. `-TlaCollect` gets it after a freeze; it works, but has not been needed after one yet.

**It has to survive a freeze.** The TLA must trigger and keep the capture with no command from the PC under test. If that PC is also the one controlling the TLA, it collects the capture after its reboot. With an ordinary trigger that works only if the trigger fires on the freeze: while it waits, the TLA overwrites its oldest samples.

**To find out first:**

- How to line up the two logs in time. A marker cycle on the bus would do it, but it must follow the wedge rules.
- Measured 2026-12-31: a pull runs at about 1,700 samples a second, so 32K takes 20 s and 1M about 10 minutes. At one sample per 33 MHz PCI clock, 32K samples is about 1 ms and 512K about 16 ms.

**Network safety:** the TLA runs an old Windows. Keep it on a direct cable or a local network with no internet access, and let the helper accept only the dev PC.

## Hardware interrupts after the circuit change

**Status (2026-12-25):** works on the M93p behind the ASM1083, with a small transistor board on the rev 0 card that pulls the slot's INTA# from the ISA IRQs. The IT8888 itself has no PCI interrupt pin.

- DOS: `irqtest` passed with an NE2000 and a PicoGUS, 1000 of 1000 each.
- Windows: it8888vdma 0.7.3, the same cards, 1000 of 1000 each.
- DOSBox-X: an NE2000 alone, a PicoGUS in Doom, and a PicoGUS, NE2000 and floppy controller together, with DMA running and no polling ([how to](../isa8888/dosbox-x.md#a-real-interrupt)).

**Still to do:**

- The circuit is on all three new boards (PCI, PCIe, PCI with the male ISA edge; checked in the board files on 2026-12-26): two MM74HCT05 (U5, U6) behind the jumpers J8 and J9. No new board has been tested yet.
- The new boards use four PCI interrupt lines, the bodge board only INTA#: IRQ 3, 4 and 5 on INTA#, IRQ 6, 7 and 9 on INTB#, IRQ 10, 11 and 12 on INTC#, IRQ 14 and 15 on INTD#. The Windows driver looks up INTA# only (`driver/irq.c`), so a card on IRQ 7, for example, gets no real interrupt there yet. Until that is done, use IRQ 3, 4 or 5.
- `gus8888` on real DOS uses the card's real interrupt since 2026-12-26. Passed on the M93p the same day with Doom, Duke Nukem 3D and Rise of the Triad in one `regress` run: 8,897 interrupts from the card's own line on IRQ 11, none missed.
- DOSBox-X: a PicoGUS in Sound Blaster mode is still polled.
- The other slot (IT8893) and a second ISA8888: not tried with interrupts.
- Low priority: [the interrupt straight from boot](#windows-interrupt-straight-from-boot-low-priority), and [what switches the DOS timer off](#what-switches-the-dos-timer-off-low-priority).

## Several ISA8888 cards

**Status (2026-12-23):** works on the M93p with a PicoGUS behind the IT8893 and a floppy controller behind the ASM1083. Each passed its own `regress.ps1` run, then both ran at once: a whole 360K disk with 0 retries during 40 verified PicoGUS uploads, no slow access (`two_cards.ps1`, [how to](../isa8888/testbed.md#two-isa8888-cards-in-one-pc)). One run so far. Then both in one DOSBox-X: Doom on the PicoGUS (5657 DMA uploads, no fallback) with the real floppy as A: (108 sectors, no error), no slow access ([how to](../isa8888/dosbox-x.md#a-sound-card-and-the-real-floppy-together)).

**What it does:** the driver keeps separate state, a separate name and a separate 4 KB port block for each card. it8888ctl, the scripts and the DOSBox-X backend pick a card by number, root port or adapter.

**Still to do:**

- Doom sound effects on the PicoGUS came slightly late at times, because DOSBox-X waited about 4 ms for each DMA upload, about 83 times a second. Since 2026-12-23 the game runs on during an upload (`gus upload background`): DOSBox-X is typically 6 ms behind in Doom instead of 20 ms, and at worst 90 ms instead of 110 ms ([numbers](../isa8888/dosbox-x.md#picogus-uploads-while-the-game-runs)). Left: what causes the remaining delays, for example the card reads that still wait for an upload's end.
- Two cards on one ISA8888, through a backplane. On 2026-12-23 a floppy controller and a PicoGUS each passed with the other one on the bus, and then both in one run ([how to](../isa8888/testbed.md#two-cards-on-one-isa8888)). DOSBox-X with both on the same ISA8888 passed the same day: Doom, Scream Tracker during floppy reads, and DMA uploads through a whole disk read. An upload that comes during a floppy track now waits by itself while the game runs on: 96% of real time in the three-card test, against 72% before ([how to](../isa8888/dosbox-x.md#both-cards-on-one-isa8888)).
- Two cards with guest ports in one DOSBox-X, on two ISA8888s or in Sound Blaster mode. Today only a PicoGUS in GUS mode and an NE2000 on the same ISA8888 can do it (`net = true`, passed on the M93p on 2026-12-23).
- Two cards behind one bridge or root port: that bridge needs one I/O window that covers both port blocks.
- Two cards behind one root port with automatic ASPM: each would switch the same port.
- `driver_safety_check.ps1` for a card other than the first.

## Runtime DMA channel allow mask

Part of the autoconfiguration goal above.

Added 2026-12-20. **Status (2026-12-23):** the driver call (`it8888ctl channels 1,2,3 [save]`) passed on the M93p with `channels_test.ps1` ([how to](../isa8888/testbed.md#dma-channels-without-a-power-off)), and a saved setting was still there after a power-off. Since 2026-12-26 the card setup allows the channels of the cards it finds, so a wrong saved value or the default no longer matters after it (see [below](#full-autoconfiguration-without-a-reboot)).

**Why:** today the driver reads `ChannelAllowMask` once at start, so every mask change needs `tests\set_channel_mask.ps1` and then a full power-off. The stored value is also lost silently:
- A reinstall can reset it (the install script puts it back since 2026-12-23), and so can moving the ISA8888 to another slot or adapter (a new device instance).
- On 2026-12-20 the mask was back at 0A after a drive swap. DOSBox-X then logged "DDMA arm (ISA->RAM) refused", and `it8888ctl state` showed "channel allow mask 0A; refused: channel 1".

**Done:** `IOCTL_IT8888_SET_CHANNELS`. Refused while a channel is armed or abandoned, and for channel 4. `save` also writes the registry value.

**To check on the card:**
- Whether changing the mask at runtime is safe in every state. The mask touches no card register; the rule 3 hazard (unmasking a channel whose DREQ floats) happens at DDMA_ARM. Confirm that nothing else reads the mask at an awkward moment (GET_STATE, the auto-finish path).
- Who may change it: any opener, or only when nobody else has the driver open.
- How this fits the card control app's mask page below. It may be the same feature, with the app as its front end.

## Sleep, hibernate and Fast Startup

Added 2026-12-20.

**Status, 2026-12-24:** the resume check (driver 0.6) worked on the M93p for one sleep, `recover.ps1` brought all three cards back, and a full regression run passed after it. Fast Startup has not been tried. When the driver goes back to work after sleep, hibernation or a Fast Startup it refuses every card access with error 1167 and `it8888ctl state` says POWER LOST. After any of the three, `software/testbed/recover.ps1` sets the card up again, and the other scripts then work. Fast Startup off is the recommended setting ([windows-driver.md](../isa8888/windows-driver.md#sleep-and-fast-startup)).

**Why:** after a resume, the IT8888 and the bridges may have lost their setup, or kept it, and neither the driver nor the tools know which.

**To do:**
- The driver detects a resume.
- It checks the IT8888 and the path read-only.
- It then either sets up again (if one init per boot still holds) or refuses card access with a clear message.
- Document the recommended setting: Fast Startup off.

## Recovery without a power-off

Added 2026-12-20.

**Status, 2026-12-24:** passed on healthy cards on the M93p (three times in a row, a regression run after them, and once after sleep). It does not work directly after a timed-out access: `recover.ps1 -Test -Part 2` froze the PC in the reset, so `it8888ctl recover` refuses then. With only the link reset, then sleep, then the recovery it worked, twice, and `recover.ps1` now goes that way after a time-out ([asm1083.md](../isa8888/asm1083.md)). The first run reset nothing and still said PASS, because Windows drops a driver's `HalSetBusData` writes to a PCI bridge ([Microsoft KB 197529](https://ftp.zx.net.nz/pub/archive/ftp.microsoft.com/MISC/KB/en-us/197/529.HTM)); the resets are raw writes now and are checked. Core `hw/recover.c`, driver 0.6 (`IOCTL_IT8888_RECOVER`), `it8888ctl recover yes` and `software/testbed/recover.ps1`. It resets the PCIe link, puts the bridge's registers back, resets the PCI and ISA bus and reads the IT8888 once, up to three times with longer resets. On 2026-12-17 a hand-made version of this did not bring the IT8888 back after a time-out either.

**Then:** the driver could start the recovery by itself after sleep. For the time-out, the open question is what stays stuck behind the ASM1083: a logic analyzer capture of the PCI bus there would show it.

**Why:** today a wedge or a slow access ends in "power off before the next run". On the ASM1083, a hot reset from the root port (0:28.1 3Eh bit 6) brought the bridge back with default registers. After it, writing 18h and running `bridge-open` restored it (asm1083.md).

**To do:** the driver, when it detects a wedge, resets the path, puts the bridges and the IT8888 back, and runs setup again without a reboot.

**To check first:**
- Whether the IT8888 and the ISA card come back cleanly after a secondary reset.
- Whether the default init then counts as the second init in one boot that froze the PC.
- What Windows does when a device under a bridge disappears and comes back.

### Slot power: a check in the control panel, and a power switch board

Added 2026-12-26, idea only, nothing built.

**Why:** after a time-out only the loss of power clears what is stuck (sleep does it, a bus reset does not). To do the same in a running PC, something must cut the card's power.

**1. Check in the control panel: can this PC switch the slot's power?**
- Read-only, on the PCIe port above the card: the slot is implemented (PCIe Capabilities bit 8) and has a power controller (Slot Capabilities, PCIe capability + 14h, bit 1). Hot-plug support alone is not enough. `it8888ctl pci-cfgread` reads both today.
- Second way to look for: ACPI power resources of the port (`_PR3`), which some PCs use to turn a device off.
- The panel says yes or no with the reason, and never tries it by itself.
- If yes: a "Power-cycle the slot" button, off until the user allows it. It uses Slot Control bit 10 (1 = off). On a port where Windows runs hot-plug itself, Windows owns that register, so this has to be settled first.
- A "yes" from the registers is not proof: the first use on a PC must check that the card really lost its settings.
- The M93p has no power controller: 54h on 0:28.1 reads 000CB200h (2026-12-26), no hot-plug either. `_PR3` was not looked at there.

**2. Power switch hardware**

Common to all versions: MOSFET switches with a slow start (the boards have large capacitor banks), not a relay, driven from outside the stuck path, for example by a small USB microcontroller. The order: link reset and bus numbers 0 as `recover.ps1` does today, power off, wait, power on, recovery, setup.

| Version | What it takes |
|---|---|
| On the PCIe board | The simplest. The ASM1083 is on the board and loses power together with the IT8888, so no live PCI bus feeds an unpowered chip. By the schematic all rails come from the slot's +12V and +3.3V (5V, -12V, -5V and 1.2V are made on the board), so two switches do it, placed after the 12V source links. A third one on +5V when 5V comes from the SATA or Molex plug. |
| Daughter board, PCIe x1 | Sits between the slot and the card, and switches +12V and +3.3V. Works for the PCIe board and for the PCI board on an ASM1083 adapter, if the adapter takes all its power from the slot. The same board is the first test (the bodge): it needs no change to a card. |
| Daughter board, PCI | For the PCI board directly in a PCI slot. Harder: the slot's bus stays live, and would feed the unpowered IT8888 through its signal pins. A PCI-to-PCI bridge chip on the daughter board separates the two (suggested 2026-12-26): the bridge stays powered, and only the card behind it loses its four rails (+5V, +3.3V, +12V, -12V). The other way is bus switches on all PCI signals, as in PCI hot-plug slots: no extra bridge to set up, but no separation while the power is on. |

**Order:** the PCIe x1 daughter board first, on the M93p. If it clears a wedge, the two switches go on the next PCIe board. The PCI daughter board last.

**Open:**
- What Windows and the root port do when the link drops while the PC runs. The M93p's port has no hot-plug.
- Signals that still reach the unpowered board on PCIe: the reference clock and PERST#. PERST# should be held low while the power is off.
- With a PCI-to-PCI bridge: while the card is off, nothing on the bridge's card side may drive or pull a pin high. The bus has to be held in reset, the card's clock stopped, and the pull-ups moved to the switched supply. To check in the datasheet of the chip.
- With a PCI-to-PCI bridge: whether it stays usable after a time-out. Behind the ASM1083 a bus reset after a time-out froze the PC, and PCI has no link reset to do first, so the power may have to go off before the reset.
- A frozen PC cannot ask for the power cut. A watchdog on the board that cuts it by itself might release the CPU, because the link then goes down; that is a guess.

### Testing finished cards before shipment: a hot-swap interposer

Added 2026-12-26, idea only.

**Why:** testing a batch of ISA8888 cards today means a power-off and a boot for each card. An interposer that stays in the test PC's slot and cuts the power and the signals lets the next card go in while the PC runs.

**What:** the power switch hardware above, made for the test bench: a PCIe x1 version and a PCI version (with a PCI-to-PCI bridge or 74CBT bus switches).
- Before power: check each supply rail of the new card for a short.
- At power-on: limit the current and measure it on each rail, so a bad card is found before it can harm the PC.
- A light that shows when the card can be taken out.
- The slow start and the current limit come from a hot-swap controller chip on the interposer, not on every ISA8888: the card is only plugged in with the power off, so no staggered pins are needed. PERST# goes high only when the rails are stable.
- The PCIe board has the usual short presence pads (A1 and B17, joined), and WAKE#, SMBus and 3.3VAUX are not connected, so nothing on them needs isolating.
- Controlled over USB, so that one script does it all: power on, recovery and setup, `regress.ps1` with known good ISA cards, power off, pass or fail with a log for each card.

**Open:**
- Setting up a second card in the same boot. Today the setup runs once per boot, and `recover.ps1` was made for the same card coming back, not another one.
- Whether Windows finds the new card and starts the driver without a restart. The M93p's port has no hot-plug, so Windows gets no signal there: the script has to disable the device, cut the power, switch on, scan for hardware changes and set up. A PC whose port has hot-plug, with firmware that hands it to Windows ([Microsoft](https://learn.microsoft.com/en-us/windows-hardware/drivers/pci/enabling-pci-express-native-control)), could do it by itself.
- The driver when the card is gone without warning. It has no surprise-removal code of its own. It reads an absent card as all ones in its config accesses, and never writes that back. Never tried. To add: stop port and memory accesses at once, and fail what waits.
- The ISA slot is on the card under test, so the ISA test cards have to move from card to card, or be plugged in with a fixture. Only with the power off.

## Full autoconfiguration without a reboot

**Status, 2026-12-24:** first step done, passed on the M93p with a floppy controller, a PicoGUS and an NE2000 behind the ASM1083: one setup per boot for every card. `it8888ctl setup` (core `hw/setup.c` and `cards/isa8888_find.c`) opens the ports of every card type at the start, so nothing has to change later, and then lists the cards that answer. All card scripts use it, in any order. The DOS tool uses the same two files since 2026-12-24.

**Second step, 2026-12-26:** the setup allows the DMA channels of the cards that answer (core `isa8888_found_channels`, on Windows and DOS): 2 for a floppy controller, 1 for a sound card. A Sound Blaster 16 says its channel itself; a GUS cannot, so channel 3 for one is still chosen by hand (`it8888ctl channels 3 save`). Passed on the M93p in Windows the same day, with channels 1 and 3 saved on purpose: the setup changed them to 1 and 2, and a full `regress.ps1` run passed. It passed on DOS too, in a full `regress` run (channels 1 and 2). Next: profiles, and the IRQ of each card.

**Third step, 2026-12-26 (passed on the M93p in Windows, both ways):** the setup opens the PicoGUS's control port too, in the IT8888's sixth port window (58h), so the mode can be changed in any boot, and no window changes later. The new mode needs the card to start again: a power-off, or sleep and `recover.ps1` (passed the same day). `picogus_mode.ps1` does it while the PC runs, with the ISA reset of a recovery (passed the same day, both ways, about 10 s each). The PicoGUS also has a reboot command of its own (E2h), which would leave the other cards alone, but it restarts the card in the middle of the write that asks for it, so it is not used.

**Why:** every change of card, window or channel needs a power-off today. The rules behind that are real (a second default init froze the PC; an allowed channel whose DREQ floats froze the bus, rule 3), so autoconfiguration has to keep them, not skip them.

**Ideas:**

- Dynamic masks. The DMA channel allow mask is read once at driver start (see the runtime mask item above). Find out whether the bridges can be set up once, wide enough, so that only the IT8888's windows and the driver's masks change at run time. For example, the 8000h-8FFFh alias window stays open on every bridge, and the IT8888 windows move inside it.
- Card detection with no writes to unknown ports: read-only probes first (as `pgus-check` and the floppy MSR check do today), and a card profile chosen from what answers.
- A safe way to change the IT8888's windows while the driver runs, keeping the wedge rules (read after every card write, no config access during a transfer, power off after a slow access).
- Resource arbitration inside the driver: no two cards or modules on the same ports, DMA channel or IRQ.

**To find out first:** which IT8888 settings can change with the card in use, and which only at start. The default init is the known one-per-boot step.

## Core modules: one module per function

**Why:** a card can combine functions, for example NE2000 networking plus a game port. Today the logic for each card type sits in its own place (`cards/isa8888_floppy`, `cards/isa8888_gf1`, the NE2000 code in the bridge).

**Idea:** core modules that are independent of one another and all use the core services (`isa8888_backend`, `hw/`). One module per function: FDC, GF1, SB DSP, NE2000, game port, parallel port, VGA, SCSI, keyboard and mouse. A card profile lists the modules its card needs, and the driver or DOSBox-X loads those.

**New functions to support:** parallel port, VGA, SCSI, keyboard/mouse, game port.

**Multi-I/O cards (2026-12-27):** `it8888ctl io-test` ([how to](../isa8888/testbed.md#a-multi-io-card), simulation only) checks serial, parallel, game port, IDE and floppy controller at their standard ports with the same code for every chip. Cards to look for: Goldstar Prime 2 and Winbond W83757F (jumpers), Winbond W83787IF (16550 serial, EPP/ECP, partly set by software). Later: these parts in DOSBox-X, EPP and ECP, and cards that are set by software alone.
- Each one needs its own investigation first: ports, DMA, IRQ and memory windows.
- VGA and some SCSI cards need ISA memory cycles, not only I/O. Check what the IT8888 forwards for memory and how the bridges route it.

## ISA Plug and Play cards

Added 2026-12-20. Part of the plug and play goal.

**Why:** SB16 PnP, AWE32/64 and many later network cards stay silent until software runs the ISA PnP isolation protocol. The protocol uses the ADDRESS port 279h, WRITE_DATA A79h and a READ_DATA port that software picks. Without it they never answer at all, and they are probably the most common card a user will plug in.

**Status, 2026-12-26:** passed on the M93p with a CT4170 (220h, IRQ 7, DMA 3 next to a PicoGUS; DSP 4.16) and a CT2940 (the same, DSP 4.13): a tone, and Doom with effects and music. The NE2000 there turned out to be Plug and Play too (EDI0119). It answered at 300h by itself next to the CT4170 and was silent next to the CT2940, so since then the setup switches it on at 300h, IRQ 3 when it is off (passed there the same day: it answers again). Core `cards/isa8888_pnp.c` does the isolation, reads each card's description and gives its parts free ports, an IRQ and an 8-bit DMA channel. `it8888ctl setup` and `it8dos cards` use it, so DOSBox-X finds the card ready ([how to](../isa8888/testbed.md#a-plug-and-play-sound-blaster-16-ct4170)). A cold start with three Plug and Play cards together (a Jaton modem, the CT2940 and the NE2000) next to a PicoGUS and a floppy controller passed too: all three got their ports. Open: the CT2940's game port (CTL7001) does not take its port 8200h (it reads back 0000h), so it stays off. Not done: cards that need memory, and a way to choose ports, IRQ and DMA by hand.

**Ports:** 279h goes out as 8279h and values come back at 273h (8273h), both in windows that were open already. Cards look at 12 address bits for A79h, so it must go out as 8A79h, and all six IT8888 windows were in use. It has the window of the VGA's 102h now; `setup vga` gives that back for a boot. A card that looks at all 16 address bits gets the bridge's port (8220h for 220h) in its registers.

**Cards here to test with (2026-12-26):**

| Card | Plug and Play | What it is good for |
|---|---|---|
| Sound Blaster 16 CT2230 (1994) | no: [jumpers for the port, IRQ and DMA set by software](https://www.dosdays.co.uk/topics/sb16.php) | first real Sound Blaster. Real OPL3 (CT1747). From a photo all jumpers are closed, as from the factory: 220h, MIDI at 330h. The card setup gives it IRQ 5 and DMA 1 since 2026-12-26. Passed that day: 8-bit and 16-bit tones over DMA 1, and Doom with its own OPL3 ([how to](../isa8888/testbed.md#a-sound-blaster-16-ct2230)) |
| Sound Blaster 16 CT4170 | [yes](https://retronn.de/imports/hwgal/hw_ct4170.html), Vibra16XV | first Plug and Play test, passed 2026-12-26. [Reported to work with 8-bit DMA alone, in an 8-bit slot](https://www.vogons.org/viewtopic.php?p=858264). FM is Creative's own copy of the OPL3 |
| Sound Blaster 16 CT2940 | [yes](https://www.dosdays.co.uk/topics/sb16.php) | second Plug and Play test, passed 2026-12-26 |
| UMAX UDS-IS11 (970160-07, 1996), SCSI for scanners | not this revision, from a photo: chip DTCT-436, port set by J2-J4 and IRQ by J5-J9, all empty pads. CON1, also empty, is the usual 50-pin connector for a ribbon (its grounds and pin 26 are where the standard has them); the card has terminators for its end of the cable. No jumper = 340h-35Fh by the table on the board. [The later 970160-16 has Plug and Play](https://lkml.rescloud.iu.edu/9901.0/0121.html) | `it8888ctl scsi-test` (2026-12-26): the chip, its bus lines, and reading from a drive, without DMA or interrupt, about 5 port accesses a byte. On the M93p (2026-12-26) the card did not answer at 340h with a normal setup. Now the test sends the wake-up of [g_NCR5380.c](https://github.com/torvalds/linux/blob/master/drivers/scsi/g_NCR5380.c) through 779h, which `setup scsi` opens in place of the PicoGUS control port: **with that the chip and all its bus lines passed.** **A drive passed too:** a BlueSCSI v2 with a blank 100 MB disk at ID 1, 64 KB read twice at 38 KB/s, both readings the same. Writing passed on 2026-12-27 (22 KB/s). The card has address lines A0 to A10 only (photo), so it cannot be used at 280h-2DFh here. **In DOSBox-X** the disk is a drive letter with `dev_scsi.ps1`, through the chip's 128-byte buffer ([passed on the M93p on 2026-12-27](../isa8888/dosbox-x.md#a-disk-on-a-scsi-card)). 340h clashes with the PicoGUS in GUS mode (340h-34Fh); a jumper on J4 alone should give 320h-33Fh |
| Jaton Communicator V.90 modem (1999) | [by jumpers](https://www.manualsdir.com/manuals/131713/jaton-communicator-v90.html?page=15): COM1-4 or Plug and Play (all of 9 to 27 fitted). On the photo it looks set to COM2, IRQ 3 | Plug and Play test with a card that is not a sound card, passed 2026-12-26: it calls itself CIR3000, gets COM1 and IRQ 4, and answers `ATI3` with CL-MD56xx. The chip has no loopback, and the first `AT` after the start gets no answer. Ambient MD4450C and MD5650D with their own flash and RAM, so it looks like a real modem and not a software one. COM1 and COM2 are reached at 87F8h and 86F8h, inside today's windows. It has speaker and microphone jacks: in voice mode it plays and records 8-bit samples at up to 11025 Hz through the serial port, with AT commands and no DMA ([CL-MD56XX Programmer's Guide v0.7](https://www.arxvaldex.com/pb/files/manuals/modem/CirrusLogic-CL-MD56-Modem.PDF), chapter 6). It is no Sound Blaster, so DOS games cannot use it. `it8888ctl modem-sound` tries both jacks. **2026-12-26:** the beep and 8-bit samples at 8000 Hz came out of the speaker jack, without a gap. Recording works in 16 bits (signed, low byte first; half a second in a quiet room at three gains: -456 to 344 at gain 128, less at 124 and 121). In 8 bits the chip cuts the same samples off at 127 and -128, so that format is of no use for recording, and `modem-sound` now records in 16 bits. A 5-second recording with a DJI Mic Mini that way is clean (loudest 24651 of 32767, and it sounds good on the PC's speakers). From the modem's speaker jack it was distorted with peaks at 100 of 127, and just as badly at 50. Those were signed samples, as the guide says. Unsigned 8-bit samples sounded best, and the 16-bit format plays as 8-bit too (4.1 s for 2 s of notes, and they sounded wrong). So `modem-sound` now plays unsigned 8-bit samples. **Passed the same day:** the notes and a voice sound clean at half and at full level |

A Sound Blaster at 220h and the PicoGUS in Sound Blaster mode clash: keep the PicoGUS in GUS mode or take it out.

## Card control app: taskbar icon and volume control

Added 2026-12-14.

Grown into a full design on 2026-12-20: [CONTROL_PANEL.md](CONTROL_PANEL.md) (skinned, portable, the same core-and-thin-layers architecture as the driver).

**Why:** a small program for users of the it8888vdma driver: a taskbar (tray) icon that manages the card. When the card behind the IT8888 is a sound card, it also gives volume sliders or boxes for the card itself.

For now everything stays stock: no mixer writes, and the games keep their shipped volumes. Line-in recordings measured the card's FM music 3 to 14 dB under its digital effects (SB_STEP_TEST_REVIEW.md (research repo) 42f-42g). But the speakers in use are poor, so it isn't clear how much of what was heard is the card and how much the speakers. Instead of fixed per-game or per-card values, users get a control.

Heard again on 2026-12-26 with `dev_sb.ps1 -CardOpl` (Doom, music and effects both at 8): loud effects, low music. To investigate soon. A real Sound Blaster 16 (CT2230) with the same Doom volumes, the same day: "maybe a bit" loud, but more level than the PicoGUS. The bridge writes no levels in either case, so most of it is probably the PicoGUS's own mix of its effects and FM music: start there. **Later that day:** a CT4170 and a CT2940 have the same loud effects and low music, with the FM level at its maximum. So the PicoGUS is probably not the cause. What all these runs share is Doom's own volumes and the bridge: check those two first. **Found the same evening: it is Doom's own mix.** On DOSBox-X's emulated Sound Blaster 16, without the bridge, its music at 8 is about 18 dB below its effects at 8 (RMS over the first 54 s of the demos, each recorded alone). Music at 15 gains 10 dB, effects at 4 lose 6 dB, so `-MusicVol 15 -SfxVol 4` should leave about 2 dB. Not heard on a card yet.

**Scope, first cut:**

- **Status in the tray:**
  - the card found (IT8888 link, windows, which card profile);
  - the driver loaded or not;
  - whether DOSBox-X or a tool has the driver open.
- **DMA channel allow mask** (added 2026-12-17): show the driver's `ChannelAllowMask`, set it, and warn when it does not fit the card.
  - Today it is `tests\set_channel_mask.ps1`: 0A (channels 1 and 3, PicoGUS) by default, 0E with the floppy controller (DMA 2). It is read once at driver start, so a change needs a full power-off.
  - Warn when the mask allows a channel the fitted card profile does not drive: an allowed channel whose DREQ floats froze the bus (rule 3). The usual case is 0E left set after the floppy controller is swapped for the PicoGUS.
  - Warn the other way too: the card profile needs a channel the mask refuses (the floppy controller with 0A gives "DDMA arm refused" in DOSBox-X).
  - The value is stored per device instance (`Enum\<instance>\Device Parameters`), so it goes back to the default when the ISA8888 moves to another slot or adapter. Seen on 2026-12-17 on the move from the IT8893 slot to the ASM1083 adapter. The app should say so when it finds a new instance.
- **Slot power** (added 2026-12-26): show whether this PC can switch the slot's power, and offer it if so ([slot power](#slot-power-a-check-in-the-control-panel-and-a-power-switch-board)).
- **For Sound Blaster cards** (sb20-picogus): sliders for FM (mixer 26h), voice (04h) and master (22h, if the card build honours it). Each control steps 3 dB per nibble, from the PicoGUS v4.1.1 table, with a "card default" button that puts back the power-on values (04h EEh, 26h EEh, 22h FFh).
- **Where the values live:** saved to the card profile's `Levels` (testkit\cards\<card>.psd1), or the app's own settings. The bridge writes them once at start with the card idle, the path proven 2026-12-13. An empty `Levels` means nothing written, which is today's default.
- **Later:** a GUS (gus-picogus) page with the matching controls.

**Safety rules to settle before building:**

- Only one opener of the driver at a time. While DOSBox-X has it, the app must not open the card. A live change would go through the bridge itself, queued between guest accesses:
  - save and restore the game's 224h index (the bridge tracks it as `sb_mix_idx`);
  - a read after each write (no back-to-back card writes).
- Until a tool stage proves a mixer write in the middle of a transfer on the card, "live" means: applied at the next start, or with the card idle.
- Games that write the mixer themselves (SB Pro and later; none in the current SB 2.0 set) are logged by the bridge as "SB mixer write by the game". The app's levels would apply on top of these as a scale, decided once such a game is tested.

**Tools already there for it:**

- it8888ctl `sb-step-test 2 mixdump=1 [mixset=RR:VV,...]` reads or sets the mixer with the card idle.
- dev_sb.ps1 `-MixerFm`/`-MixerVoice`.
- tools\audiocap (record and levels.ps1) to measure with line-in.

### ISA I/O recovery time: a setting for each card setup

Added 2027-01-01, after a question on VOGONS.

**Why:** some cards need a pause between one port access and the next. The poster's experience: an InterWave gets playback hiccups with too little or too much of it, OPL3 cards are affected to a different degree, and an Ad Lib Gold is picky about timing too. None of this is measured here yet. Doom's music on a CT2230, which has a real OPL3, passed at today's 420 ns (2026-12-26).

**What the IT8888 has** (data sheet 6.9 and config 51h), at the normal 8.33 MHz bus clock. The clock itself is always a quarter of the PCI clock.

| Config 50h bits | 00 | 01 | 10 | 11 |
| --- | --- | --- | --- | --- |
| 9-8, 8-bit I/O | 3.5 BCLK, 420 ns | 5.5, 660 ns | 7.5, 900 ns | 11.5, 1380 ns |
| 11-10, 16-bit I/O | 3.5 BCLK, 420 ns | 4.5, 540 ns | 5.5, 660 ns | 7.5, 900 ns |

**Today:** the default setup writes 50h = 01FFF023h, so both are 00, the shortest, which is also the chip's default. Nothing offers another value.

**Limit:** the setting works between two PCI accesses. When the chip splits one wide access into several ISA cycles, the gaps inside it stay at 1.5 BCLK (180 ns). A card that needs more must not get wide accesses.

**To do:**

- A value for 8-bit and one for 16-bit I/O in the card setup, with today's values as the default. Write it with the rest of 50h in the default setup, before any card is used, and change only bits 11-8.
- Show the values in `it8888ctl` and the control panel in ns.
- Measure the gap between two port writes with the TLA714 at each setting, and check that the bits do what the data sheet says.
- Run `regress.ps1` at the longest setting: longer gaps slow down cards that move data through ports.
- Compare the settings on the CT2230's real OPL3, also in games with badly timed OPL code, and on an InterWave or Ad Lib Gold if one turns up.

## Reference board: everything connected, everything optional

Added 2026-12-28.

**Why:** the board should work like a chip maker's development board. Every signal that the IT8888, PCI and ISA offer is brought out, and every helper circuit can be left off or swapped with a jumper, a 0 ohm link or an empty pad. People then take away what they do not need. Someone else has already built their own version and had to add some of this by hand. It belongs in the board before any production run.

**Rule:** with the jumpers as delivered, the board behaves exactly as today's.

**What is open today** (read from the board files on 2026-12-28; the PCI board with the male ISA edge is the same as the PCI board):

| Signal | PCI board | PCIe board | For the next revision |
| --- | --- | --- | --- |
| NOGO/CLKRUN#, IT8888 pin 133, the chip's only open pin | open | open | pads for a pull-up, a pull-down and a wire; on PCIe also a link to the ASM1083's CLKRUN# |
| PRSNT1#, PRSNT2# | PRSNT1# to ground, PRSNT2# open | PCIe has its own, connected | a link on each, since together they tell the PC how much power the card takes |
| TDI, TDO | open | open | a link from TDI to TDO, which PCI asks of cards without JTAG |
| PME#, 3.3VAUX | open | WAKE# and 3.3VAUX open | pads only: the IT8888 has no wake-up pin |
| SMBus (A40, A41; on PCIe SMCLK, SMDAT) | open | open | pads. Not joined to the IT8888's EEPROM bus, which allows no second master |
| VIO, the other reserved pins, REQ64#, ACK64# | open | not on PCIe | VIO as a test point. The rest stay open on a 32-bit card |
| SERIRQ, IT8888 pin 134 | only its pull-up R17 | the same | a header pin, with ground next to it |
| ASM1083: GPIO1 to 7, second clock output, GNT1#, GNT2#, CLKREQ#, WAKE# | not there | open | test pads |

All ISA signals are connected already.

**Pin 133 needs care.** The [datasheet](https://dtsheet.com/doc/1257323/it8888f-pci-to-isa-bridge-chip--code-name) says that register 54h bit 20 chooses its function, not a resistor, and that it is NOGO after power-on. NOGO is an input that switches subtractive decode off. Our setup leaves the bit at 0, so today the pin is an open input. That has not shown up as a problem, and our setup opens its address windows with positive decode. The text we have does not say which level switches it off, so measure that before choosing the pull that is fitted by default.

**What is optional today, and what is missing:**

| Circuit | Today | Missing |
| --- | --- | --- |
| -5V | MAX660, with the 0 ohm link R29; empty place for an LM7905 | a warning on the board: never both |
| -12V, +12V | PCI: from the slot only. PCIe: +12V by links from the slot, SATA or Molex; -12V made on the board | PCI: a power plug with the same links. PCIe: a link after the -12V converter |
| +5V | PCI: from the slot only. PCIe: links for the converter, SATA or Molex | PCI: the power plug |
| +3.3V | PCI: from the slot only | a place for a regulator from +5V, for old PCs whose slots give no 3.3V |
| 14.318 MHz for ISA (Y1) | J4 switches it on or off | a series link and a pad to feed in another clock |
| PCI clock | PCI: from the slot. PCIe: from the ASM1083, with an empty place for a 33 MHz oscillator | nothing |
| PC/PCI DMA | J5 to J7: from the PCI slot or by wire from the motherboard | a proper header with ground, together with SERIRQ |
| Start-up straps (BALE, AEN, TC) | J3 with R3 to R5 | their meaning printed on the board |
| IT8888 settings from the EEPROM (U2) | fitted, address and write protect fixed to ground | a link for write protect |
| Hardware interrupts | J8, J9 and two 74HCT05 | links to choose INTA# to INTD# |
| Memory of 8-bit cards in the high window | nothing: such a card sees no strobe there | two Schottky diodes and two jumpers, open as delivered ([below](#8-bit-memory-cards-in-the-high-window-two-diodes-and-two-jumpers)) |
| PCI device number | PCIe: fixed by R103 to AD16 | not needed with one IT8888 behind the bridge |

**To do:**
1. Agree on the list above.
2. PCI board first, as a new revision. Then the male ISA edge version and the PCIe board from the same schematic parts.
3. Print the default position of every jumper on the board, and add one table of all jumpers to the hardware README.
4. A power-on test with the default jumpers against today's board, then each option alone.

**Watch out for:**
- PCI bus signals and clocks must stay short. Links on those go in line as 0 ohm parts, not as jumpers on a side branch.
- Two supplies must never feed the same rail. Use one three-way link in place of two separate ones where possible.
- An open strap or a floating input is a setting too. Every option needs a defined state with nothing fitted.
- The [power switch](#slot-power-a-check-in-the-control-panel-and-a-power-switch-board) wants its place in the same revision.

**Also to correct:** `docs/reference/PinMapping.md` gives pin 136 for NOGO/CLKRUN#. It is 133; 136 is ground.

### 8-bit memory cards in the high window: two diodes and two jumpers

Added 2026-12-31, for the same revision. Planned: the diodes are not tested on any board.

**Why:** measured with the TLA714 on 2026-12-31, with a PicoMEM at ISA D4001h ([details](../isa8888/testbed.md#8-bit-cards-with-memory)):

| Window | MEMR#, MEMW# | SMEMR#, SMEMW# | The card |
| --- | --- | --- | --- |
| below 1 MB (PCI 000D4001h) | pulse | pulse | answers |
| high (PCI F00D4001h) | pulse | stay high | reads give FFh |

The IT8888 decides by the full PCI address, and an 8-bit card has only the SMEM pair. The owner of an 8-bit Ortec card found the same on his own PC and proposed the diodes. Below 1 MB the PC often has option ROMs in the way.

**Circuit,** for each pair: SMEM# line, jumper, Schottky anode; its cathode to the matching MEM# line. SMEMR# (B12) to MEMR# (C9), SMEMW# (B11) to MEMW# (C10).
- Low-drop small-signal parts of the BAT54 class, not 1N4148. Never a direct link: below 1 MB the chip drives both lines.
- **Both jumpers open as delivered.** Then the board behaves as today's. Printed on the board, for example "8-bit high mem".
- Pull-ups: today each SMEM# line has 4.7k (RN2). Above 1 MB only the pull-up raises the line, which may be too slow for writes: the captured write data stayed about 110 ns after the strobe. So plan a stronger one that is connected only with the jumper. RN2 has unused 4.7k elements on pads 8 to 11; two more for each line make about 1.6k. On the diode side of the jumper they load MEM# a little through the diode when the jumper is open: check that.

**Limits:** the card then sees every memory cycle, also above 1 MB, by its low 20 address bits. Leave the jumpers open with bus master cards, which drive MEMR# and MEMW# themselves. Open only the one window.

**DMA should not reach the card (measured 2026-12-31 on the M93p, high window, no diodes):** MEMR#, MEMW#, SMEMR# and SMEMW# all stayed high while DACK# was low. Only IOW# or IOR# pulsed. The address lines carried the low 20 bits of the buffer (F0000h and up). Seen on 11 bytes to a PicoGUS (DMA 1) and 3 bytes from a floppy (DMA 2). Captures: `isa-dma-gus-1`, `isa-dma-fdc-1` and, as proof that the MEMW# probe works, `isa-memw-check-1`, in `software\testbed\tla\runs`. Not measured: DMA with the diodes fitted, 16-bit DMA, bus masters.

**Without any parts:** `setup low`. It opens D4000h-DFFFFh only (on the M93p), so it does not reach a BIOS at C0000h such as the SerdaVision's.

**To do, before the layout:**
1. Do the [mod by hand](../isa8888/mod-8bit-memory.md) on one board.
2. Capture `mem-write 0xD4001` in the high window. SMEMW# and SMEMR# must follow, with a low level under 0.8 V (oscilloscope), SMEMW# must be high again while the data is still valid, and the byte must read back.
3. The same with the low window.
4. Then DMA again with the diodes fitted: a sound card and the floppy controller, and 16-bit DMA. An address gate in place of the diodes is needed only if a memory strobe shows up there.
5. Then draw it: PCI board first, then the male ISA edge version and the PCIe board.

## Release for end users

Added 2026-12-20.

**Why:** today installing means test-signing mode and a self-made certificate (`install_rebuild_it8888vdma_signed.ps1`).

**To do:**
- A properly signed driver package (attestation signing).
- An installer that sets the DMA channel allow mask default.
- The card control app (above).
- A short user guide for each supported card.
- A test of every card before it ships ([hot-swap interposer](#testing-finished-cards-before-shipment-a-hot-swap-interposer)).

## Native DOS support and testing, higher in the stack

**Why:** real DOS is first-class. Fixes go in the right layer, and the core already builds as 16-bit DOS code (it8dos).

**Status (2026-12-24):** `it8dos test` does the card setup, lists the cards and tests the floppy, the PicoGUS and the NE2000 with the core code Windows uses ([how to](../../software/drivers/dos/it8dos/README_DOS.md#test-every-card-on-real-dos-setup-cards-test)). Passed on the M93p from a FreeDOS stick, with the three cards behind the ASM1083. Two runs in one boot pass since the NE2000 check was fixed. `fd8888` reads and writes a real 360K disk as A:. Next: sound cards.

**To do:** grow it8dos from bring-up commands (`path`, `gussetup`, `gusup`) into the setup tool a DOS user runs once at boot. It should use the same core code as Windows: path, windows, DMA, card modules. Add a DOS test pass to every change that touches core, on the card and in DOSBox-X (`-sim`, `-sim:asm`).

**The floppy as A: on real DOS** (added 2026-12-23, asked for after DOSBox-X kept its music going during floppy reads). **Status (2026-12-24):** written, `fd8888` ([how to](../../software/drivers/dos/it8dos/README_DOS.md#the-real-floppy-as-a-fd8888)); reading, writing, FORMAT and changed disks passed in simulation, with a real FreeDOS, DOS 3.3 and DOS 6.22. On the M93p, reading passed the same day. Writing passed too, on a good 360K disk formatted in Windows: an 88 KB file with `verify on`, no failed call, and Windows read it back the same byte for byte. An earlier copy to an old, partly bad disk had CRC errors. FORMAT and 1.2 MB disks are not tried on the card yet.

- A resident driver answers the BIOS disk calls (INT 13h) for A: with the floppy core (`cards/isa8888_floppy.c`) on `service_hw`. It waits with interrupts on, as a BIOS does, so music played from interrupts goes on. No multitasking is needed.
- It does not need the port trapping that sound cards need, so it can come first.
- It takes about 53 KB of conventional memory (64 KB until 2026-12-27). To check on the card: speed, and music from interrupts during a read.
- Sound cards on real DOS are the larger part: games use ports such as 240h and the PC's own DMA controller, so both have to be trapped and passed to the card (see the throttler item).

**PicoGUS sound in games on real DOS** (started 2026-12-24). **Status:** written, `gus8888` ([how to](../../software/drivers/dos/it8dos/README_DOS.md#a-picogus-in-dos-games-gus8888)). Shareware Doom passed on the M93p the same day, from a FreeDOS stick, with music and effects: about 80 seconds, 6047 uploads, every one finished, slowest access 273 us, longest time with interrupts off 33 ms.

- *Catching the accesses:* [Jemm](https://github.com/Baron-von-Riedesel/Jemm) with its QPIEMU module for real-mode programs, HDPMI32i from [HX](https://github.com/Baron-von-Riedesel/HX) for 32-bit protected-mode games such as Doom. [VSBHDA](https://github.com/Baron-von-Riedesel/VSBHDA) uses the same two. It is GPL: read its documentation, take no code from it.
- *Our part:* a resident 32-bit program. Card ports go to the bridge core DOSBox-X uses (`isa8888_bridge.c`), 8237 ports to a shadow 8237, and the card's interrupt is a call of the game's handler. The last two are core `cards/isa8888_dosfront.c`.
- *Interrupts:* the real-time clock (IRQ 8), which few games need, runs about 1,000 times a second. With the interrupt board the card's own interrupt says when to ask the card, else each of these ticks does.
- *Limits of the first version:* no games with a 16-bit DOS extender, and not together with `fd8888`, because both would drive the ISA8888. Both are gone since 2026-12-27, simulation only (the DOSBox-X to DOS pass, below).
- *More games:* Duke Nukem 3D and Rise of the Triad play in simulation (2026-12-24), with `STACKS=18,512` in `CONFIG.SYS`, and `regress` runs them on the card ([how to](../../software/drivers/dos/it8dos/README_DOS.md#all-cards-and-three-games-in-one-go-regress)).
- *Result (2026-12-25):* the whole `regress` run passed on the card. Doom ran well; Duke Nukem 3D and Rise of the Triad ran slowly. Two causes: a DMA upload takes 3 ms however small (Duke sends about 200 a second), and timer interrupts were lost while the games' sound handlers ran. Simulated with the card's measured access times, Duke's clock ran at 60% of real time. Now small uploads go without DMA and lost timer interrupts are made up: 101% and 100% in simulation, not run on the card yet. On the way a rare freeze of Doom was found and fixed (its sound library bears three interrupts inside each other): 51 stress runs in simulation without one.
- *Second run (2026-12-25):* Doom passed. In Duke Nukem 3D the clock interrupt (IRQ 8) stopped after 31 seconds and stayed dead; cause unknown. `gus8888` now notices, writes down what the interrupt controllers and the clock chip say, and starts it again (simulated four ways of stopping it).
- *Third run (2026-12-26):* with the card's real interrupt, everything passed: 14,890 uploads, every one finished, the PC's clock at 99% (Doom), 94% (Duke Nukem 3D) and 104% (Rise of the Triad). The clock interrupt stopped once and was started again: its interrupt enable bit had been switched off in the clock chip (register B read 02h) with nothing stuck in the interrupt controllers. What switches it off is not known yet, nor in which game it was.
- *Doom's freeze (2026-12-26):* it came back in simulation under load, also with the version of the third run. Cause: a card interrupt that Doom leaves unanswered was given again at every tick. Fixed.
- *Fourth run (2026-12-26):* with that fix, and with all three games played in a level, everything passed: 28,450 uploads, every one finished, 18,095 interrupts from the card's own line and none missed, the PC's clock at 95% to 102%, music and effects good in all three. The clock interrupt stopped once again, with the same eight numbers, and was started again.
- *Fifth run (2026-12-26):* with the newer card setup, everything passed: 27,337 uploads, every one finished, 17,252 interrupts from the card's own line and none missed, the PC's clock at 95% to 103%, all three games sounded good. The clock interrupt stopped once and was started again.
- *Black screen (2026-12-26):* on the M93p the picture stays black for about 28 seconds after a game starts, while its sound plays. It is not `gus8888`: `doom -nosound` right after the start of the PC, without it, stays black for about 90 seconds. It was the monitor, an old Acer on VGA that is slow to lock on to the games' video mode: its Auto button brings the picture at once.
- *Next:* is it only Duke whose effects sound wrong? Then Sound Blaster mode for the DOS driver; the 50 us wait after each voice register write; real-mode games (only a test program in simulation so far); shorter waits with interrupts off (up to 80 ms in the simulation when the game waits for its own upload).

### The DOSBox-X to DOS pass

Added 2026-12-27. Goal: what the cards do in DOSBox-X, they do on real DOS. Started the same day: everything is tried in a simulated PC first, then on the cards in one go.

Already on real DOS: the card setup, `it8dos test`, the floppy as A: (`fd8888`), and the PicoGUS in GUS mode with its real interrupt (`gus8888`: Doom, Duke Nukem 3D, Rise of the Triad).

In this order:

| | What | In DOSBox-X | On real DOS today | What it takes |
| --- | --- | --- | --- | --- |
| 1 | Several cards at the same time | passed: PicoGUS, NE2000 and floppy in one run | `it8dos test` does it as a test. `gus8888`, `fd8888` and `ne8888` load together and take turns, passed on the M93p (2026-12-27, [how](../../software/drivers/dos/it8dos/README_DOS.md#gus8888-and-fd8888-together)) | done for these three. The next drivers use the same turns (`it8share.h`) |
| 2 | Network card | passed: DHCP, ping, telnet | a packet driver of our own, `ne8888`, passed on the M93p (2026-12-27, [how](../../software/drivers/dos/it8dos/README_DOS.md#a-network-card-for-dos-programs-ne8888)): DHCP and pings, also while the PicoGUS plays and a floppy is read | mTCP, then a game |
| 3 | Disk on a SCSI card | passed: C:, reading at 317 KB/s | a resident driver, `hd8888`, passed on the M93p on 2026-12-29 ([how](../../software/drivers/dos/it8dos/README_DOS.md#a-disk-on-a-scsi-card-as-a-drive-letter-hd8888)): FAT16, every write compared, also while the other three drivers work | done, on the same ISA8888 as the others. On a second one in simulation only |
| 4 | PicoGUS: AdLib, MIDI, Tandy, CMS, joystick | passed | `gus8888` in every mode but Sound Blaster and USB, and `it8dos mode` to switch. The switch, MIDI and the joystick port passed on the M93p, the rest in simulation only (2026-12-27, [how](../../software/drivers/dos/it8dos/README_DOS.md#the-picogus-in-its-other-modes-pgmode)) | on the card: `pgmode adlib`, `psg` and `midi`, one start of the PC each. `regress` has a step for MIDI and the joystick |
| 5 | Sound Blaster: the PicoGUS in that mode, CT2230, CT4170, CT2940 | passed with Doom | `gus8888` plays it, also next to the floppy and the network, with a CT2230 passed on the M93p on 2026-12-29, the others in simulation only ([how](../../software/drivers/dos/it8dos/README_DOS.md#a-sound-blaster-in-dos-games)) | on the cards: `pgmode sb` for the PicoGUS, `pgmode sbcard` for the CT4170 and the CT2940. The sound pauses while a floppy is read, because one DMA channel is armed at a time. Whether two at once work on the card is a question for later |
| 6 | CD-ROM drive of the PicoGUS | passed: Quake with its CD music | a CD driver of our own, `cd8888`, simulation only (2026-12-27, [how](../../software/drivers/dos/it8dos/README_DOS.md#the-picoguss-cd-rom-drive-cd8888)): reading and CD music, also next to the Sound Blaster and the floppy | on the card: `pgmode sb` has a step for it. The drive letter comes from SHSUCDX or MSCDEX, not tried yet |
| 7 | Sound Blaster and GUS in one game | passed with Doom | `gusload /both`, simulation only (2026-12-27, [how](../../software/drivers/dos/it8dos/README_DOS.md#a-sound-blaster-and-a-gus-in-one-game)): Doom with effects on the one and music on the other | on the cards: `pgmode both`. The Sound Blaster has to be on DMA 3 |
| 8 | More games: 16-bit DOS extenders, real-mode games | work, DOSBox-X does it | `gusload /16` with a new `gus16` for 16-bit extenders, simulation only (2026-12-27, [how](../../software/drivers/dos/it8dos/README_DOS.md#games-with-a-16-bit-dos-extender-gus16)): our own tests on the GUS and the Sound Blaster. Real mode: Scream Tracker 3 plays | on the cards: `regress` has a step for it. Then a real game with such an extender, and Second Reality. Speed is the [throttler](#cpu-throttler-for-real-dos-dosbox-x-style-cycles) |
| 8b | 16-bit sound over DMA 5 (CT2230) | passed with Duke Nukem 3D (2026-12-29) | `gusload /dma16`, passed on the M93p on 2026-12-29 ([how](../../software/drivers/dos/it8dos/README_DOS.md#a-sound-blaster-in-dos-games)) | done: `regress scsi` |
| 9 | Picture on the PicoGFX | shows Doom, but the PC froze | nothing | the freeze first, then a driver of its own |
| 10 | Cards with memory: PicoMEM, VGA cards, card BIOSes | simulation only, cards ordered | no card memory at all | on the real cards in DOSBox-X first. On DOS the memory manager may be able to show the card's memory window at its usual address by itself. If so, it could be faster than in DOSBox-X. To find out |

**First: one owner of the ISA8888.** (Built on 2026-12-27, but without an owner: the drivers share a small block of memory that says whose turn it is, and never call each other.) The first goal is small: `gus8888` and `fd8888` loaded together, with music playing while a floppy is read. It needs no new card, both drivers exist, and the rules are known from DOSBox-X:

- One DMA channel is armed at a time. An upload that comes during a floppy track waits for the end of the track, and the game goes on.
- Port accesses during a floppy track are at least 20 us apart.
- A slow access on any card stops all of them.
- All cards share one interrupt wire. Whoever owns the ISA8888 asks each card and calls the driver of the one that asked.

Idea: `gus8888` becomes the owner, and the other drivers ask it for a turn when it is loaded. Without it they work alone, as `fd8888` does today. To find out first: `fd8888` is 16-bit code and `gus8888` 32-bit, so how they call each other from inside an interrupt; and `fd8888` was made for plain DOS, without the JEMMEX that `gus8888` needs.

**For every step:** first in simulation in DOSBox-X, then on the card, then a line in `regress`, so that it stays working.

**To check on the way:** two ISA8888s in one PC. DOSBox-X can use both. The DOS tools have only been run with one.

## More operating systems: Windows XP to 11, and Linux

Added 2026-12-28.

**Why:** someone else has built their own version of the board and has it in a PC with PCI slots only, which looks like Windows XP in their photo. Old PCs like that are natural homes for the card. Today the driver is for 64-bit Windows 10 only.

**What was checked (2026-12-28):** every file of `core/hw`, `core/fdc` and `core/cards`, and the Windows backend, compiles for 32-bit Windows with the Windows version set to XP (Open Watcom, no errors). Nothing was linked or run on XP. The structures between the driver and the programs are packed and hold no pointers, so 32-bit and 64-bit agree on them.

**What each part needs for XP:**

| Part | Today | For XP |
| --- | --- | --- |
| Core | compiles for XP | a build check that keeps it so |
| Driver `it8888vdma` | KMDF 1.15, x64, the INF lists only `NTamd64` | KMDF 1.9 from the Windows 7 WDK, [the last one that runs on XP](https://learn.microsoft.com/en-us/windows-hardware/drivers/wdf/kmdf-version-history), with its co-installer; a 32-bit build; an x86 section in the INF |
| Driver calls that XP lacks | `MmMapIoSpaceEx` (Windows 10), `NonPagedPoolNx` (Windows 8), `KeQueryActiveProcessorCountEx` (Windows 7), `KeIpiGenericCall` (Server 2003) | older calls in their place. The last two are only in the interrupt code |
| Hardware interrupt | `IoConnectInterruptEx`, fully specified | the same call works through [`Iointex.lib`](https://learn.microsoft.com/en-us/windows-hardware/drivers/kernel/using-ioconnectinterruptex-prior-to-windows-vista). How the driver finds and gets its IRQ is not tried on XP, so start without it |
| `it8888ctl` | uses `GetTickCount64` and `CM_Get_DevNode_PropertyW`, both newer than XP, so it would not start | look them up at run time with a fallback, and build with [Visual Studio 2017 and `v141_xp`](https://learn.microsoft.com/en-us/cpp/build/configuring-programs-for-windows-xp?view=msvc-170) |
| Setup and test scripts | PowerShell 5.1 | XP stops at PowerShell 2.0: a batch file, or the steps inside `it8888ctl` |
| DOSBox-X | our build is for Windows 10 | DOSBox-X has [XP builds](https://github.com/joncampbell123/dosbox-x/blob/master/INSTALL.md); ours would be one of those with the bridge in it |
| Floppy driver `dftfdc` | KMDF, x64 | the same changes as `it8888vdma`, after it |

**To do, in this order:**
1. An XP compile check of the core in the core tests. Small, and can be done at any time.
2. One driver source with two builds: KMDF 1.15 for Windows 10 and 11, and KMDF 1.9 for XP to 8.1, 32-bit and 64-bit. First only port I/O, card memory and DMA, without the interrupt.
3. `it8888ctl` for XP. With step 2 this is enough to read the bridge's settings and to test a card.
4. The hardware interrupt, then DOSBox-X, then `dftfdc`.
5. Signing: 32-bit XP loads an unsigned driver after a warning. 64-bit Windows Vista and later need a signature or test mode, see [Release for end users](#release-for-end-users).

**Test machine:** a PC with a PCI slot and XP, with no PCIe in the way. The first outside case is an Ortec ADC card: 8-bit, 64 KB of memory at C0000h or D0000h and ports 292h-2A2h. It is the first real card with ISA memory behind the bridge: it works on its owner's Windows XP PC (2026-12-29) with only the bridge set up, because its own software talks to the card directly. The core knows it since then ([how](../isa8888/testbed.md#an-ortec-card)), in simulation only.

**Not looked at:** Windows 95, 98 and 2000. KMDF does not run on 95 and 98, so they would need a driver of their own; [native DOS](#native-dos-support-and-testing-higher-in-the-stack) or 86Box is closer.

### Linux driver

Added 2026-12-20.

**Why:** `hw/service_hw.c` was built so that DOS and later Linux need no IPC: a platform fills in `isa8888_platform` (port I/O, config space, clock, DMA buffer) and gets the same bus cycles as Windows.

**To do:**
- A Linux kernel module, or a user-space tool with `ioperm`/`iopl` and a DMA buffer, on that contract.
- The card modules and the DOSBox-X bridge on Linux, on the same core.

## CPU throttler for real DOS (DOSBox-X style cycles)

Added 2026-12-22.

**Why:** on real DOS on a modern PC, old games run far too fast. DOSBox-X already solves this with `cycles`, so the bridge needs nothing new there. This item is for games that run natively, with the card behind it8dos.

**Goal:** `cycles=30000` on real DOS means the same as in DOSBox-X: about 30,000 guest instructions per millisecond. The cycles values in our program profiles then carry over as starting points.

**What exists (read about, not tested here):**

- [CPUSPD](https://www.vogons.org/viewtopic.php?p=863187): DOS tool, public domain source. Cache off, CPU multiplier, and chipset or CPU clock throttling. It has 8 or 16 throttle steps, not a cycles number. The listed Intel support ends at Core i Gen 4.
- [SLOWDOWN](https://people.fjfi.cvut.cz/prochiva/12zmd/GPAD/SLOWDOWN.TXT) (Bret Johnson): a TSR that burns time in the timer interrupt. Free.
- No existing tool found that takes an instruction budget.

**Idea, not proven:** give the game an instruction budget per time slice.

- A small ring 0 monitor sets a CPU performance counter to count the game's instructions only (ring 3), and to interrupt when the budget is used up.
- The monitor then holds the game until the next slice, and tops up the budget.
- During the hold it services the card (DMA ring, IRQ synthesis). The CPU, PCI bus and card stay at full speed. Clock throttling and cache-off slow our own code too.
- It shares its base with the DOS port trapping for the card: a JEMM386 loadable module for real-mode games, and a DPMI host such as HDPMI for protected-mode games.

**Steps:**

1. Try CPUSPD on the card machine with one speed-sensitive game. This gives a baseline, and may be enough for some games.
2. Prototype the counter with no card: a fixed loop in V86 mode, checked against the PIT for 3000, 10000 and 30000 cycles.
3. Real-mode games, then protected-mode games.
4. Run it with the card: GUS or SB playback with the throttle on, compared with DOSBox-X at the same cycles.

**To find out first:**

- **Burstiness:** a modern CPU runs a 1 ms budget in a few microseconds, then waits. Delay loops and port polling inside a slice still see a fast CPU. Find how short a slice can be before interrupt overhead and counter overshoot spoil it.
- **Protected-mode games:** an extender that switches through VCPI leaves V86 mode, and the monitor loses control. JEMM's `NOVCPI` plus a DPMI host may avoid it. A thin VT-x/AMD-V hypervisor would cover every game, but is a much larger job.
- **Interrupts off:** a game that runs with interrupts disabled delays the counter interrupt. Delivering it as an NMI gets through, but is harder to handle safely.
- **Counting differences:** DOSBox-X charges a cycle for each step of a REP string instruction and extra cycles for port I/O. The CPU counter probably counts a whole REP as one instruction. Expect a correction factor per game.
- **CPU support:** which counters Intel and AMD CPUs offer, and whether the BIOS leaves the local APIC usable in DOS.

**Fallback:** if the counter interrupt doesn't work out, a fast timer interrupt that holds the game for a set share of each slice. Coarser, and tuned per CPU.

## Other emulators

Added 2026-12-20.

**Why:** the DOSBox-X glue is thin over the core bridge (`cards/isa8888_bridge.c`).

**To do:** a second front end, for 86Box or PCem, on the same bridge and backends. It also tests that the core has no DOSBox-X assumptions left in it.

## 16-bit cards and ISA bus masters

Added 2026-12-20.

**Why:** the SCSI and VGA modules need more than 8-bit I/O and 8-bit DMA:
- 16-bit DMA channels 5-7;
- 16-bit I/O (IOCS16#) and memory (MEMCS16#) cycles;
- ISA bus mastering, as on AHA-1542-style SCSI cards.

**To find out first:** what the IT8888 supports for each, from the data sheet and then on the card, before promising those modules.

**IDE on a Sound Blaster (written 2026-12-26, passed on the M93p on 2026-12-29 with a CT2940 and a CompactFlash card in a CF-to-IDE adapter, next to a PicoGUS, an NE2000 and a floppy controller: 420 KB/s, two readings the same: [how to](../isa8888/testbed.md#ide-on-a-sound-card)):** the CT2940 has an IDE header. `setup` leaves that part off (CTL2011, "no free port, IRQ or DMA channel"). It needs no DMA, and `it8888ctl ide-test` polls instead of using its IRQ. IDE's data port moves 16 bits at a time. As C: in DOSBox-X since 2026-12-29, passed on the M93p the same day ([how](../isa8888/dosbox-x.md#a-disk-on-an-ide-port)). On real DOS the whole PC starts from the card, with a DOS stick as the starter, on the M93p too ([how](../../software/drivers/dos/it8dos/README_DOS.md#start-the-pc-from-a-compactflash-card-ideboot)). Next on the M93p: the drive letter alone (`id8888`); `regress ide` passed with every other driver next to it (2026-12-30).
- The IT8888's EEPROM (U2) cannot start the PC (looked into on 2026-12-29): it loads up to 51 register values at power-on, holds no program, and there is no register for a boot ROM. The ASM1083, the root port and the card's Plug and Play stay as they are. It could open the port windows before any software runs; `isa8888_setup_state` takes open windows for "the setup ran in this boot", so that test has to change first. Writing it needs an outside programmer: the IT8888 only reads it.
- With only 8 data lines, as on the backplane before its connector got the 16-bit part, a CompactFlash card can be told to send bytes (ATA "set features 01h"), so one may work after a small change to `ide-test`. Ordinary hard disks and CD drives do not.
- For those, the card goes straight into the ISA8888's own 16-bit slot, or the male-to-male connector needs its 16-bit part. The driver has 16-bit port reads and writes.

**8-bit memory cycles (2026-12-23, written; no card with memory tried yet):** VGA cards and the PicoMEM need these, and they come before 16-bit cycles.
- The IT8888 has four memory windows, config 70h, 74h, 78h and 7Ch, from 16 KB to 2 MB each. A window can sit anywhere below 4 GB, and address bits 31-24 are not used on the ISA side. So a window at xx0A0000h reaches ISA 0A0000h and stays clear of the PC's own VGA at A0000h.
- On the PCI board (`ISA8888.kicad_pcb`), the memory strobes and address lines go to the ISA connectors.
- Written: `it8888ctl mem-open` opens a free 1 MB PCI range at a multiple of 16 MB in every bridge above the IT8888, driver calls move the bytes, and DOSBox-X can show C8000h-EFFFFh of a card to the guest ([how to](../isa8888/testbed.md#card-memory-and-bioses)).
- On the M93p, behind the ASM1083, the window opened at F0000000h and a scan of the whole area read FFh with no slow access. No fitted card had memory, so this does not show yet that the reads reach the ISA bus.
- Next: run it on the first card that arrives.
- VGA ports: 3B0h-3DFh lands on 83B0h-83DFh in the alias block, where the DMA registers are (8380h-83FFh). So DOSBox-X uses 87B0h-87DFh, which works only with a card that decodes 10 address bits. `card = vga` is written and passed in simulation (2026-12-24), with no VGA card tried yet.
- Open: a VGA card that decodes all 16 bits. It needs real 3B0h-3DFh cycles, which collide with the PC's own graphics.
- Port 46E8h goes out as 86E8h. A card that decodes all 16 bits of that one port stays switched off if it powers up that way.
- PicoMEM: `card = picomem` runs its BIOS from a copy, reads its interrupt from its shared memory, gives DOS programs its 4 MB of EMS and can boot from its disks. Passed in simulation (2026-12-24) with its published BIOSes and PMEMM driver, no PicoMEM tried yet. Its NE2000 ports are open but not tested. Open: its Sound Blaster and GUS.
- Goal: DOSBox-X picks the SerdaVision's card type for each game, with PicoGUS music by DMA and a network game at the same time.
  - Written, simulation only (2026-12-24): `dev_vga.ps1 -Game` switches the card with SVSET and starts DOSBox-X to match, and `card = vga` also drives the types with no BIOS (CGA, Hercules, MDA, Tandy).
  - Open: whether the SerdaVision decodes 10 address bits, and whether SVSET finds it through DOSBox-X. Its manual says neither.
  - Written, simulation only (2026-12-24): the video card next to the PicoGUS, the network card and the floppy, `dev_gus_doom.ps1 -Video` ([how to](../isa8888/dosbox-x.md#video-sound-network-and-floppy-on-one-isa8888)). Two wide windows (300h-37Fh, 780h-7FFh) leave one of the six free. That port setup passed on the M93p with the PicoGUS, the NE2000 and the floppy controller; no video card yet.
  - Open: speed. Writes at rising addresses go out together, but a game that draws in columns, as Doom does, costs one driver call (about 6 us) per byte. A driver call that takes many scattered writes would remove most of that.
- No card here has memory to test with yet. A SerdaVision HDMI, a TVGA8900 and a PicoMEM 2 are on the way.

## Card BIOS ROMs

Added 2026-12-20.

**Why:** SCSI, VGA and some network cards carry an option ROM. Behind a PCI bridge it never runs at POST.

**Ideas:**
- DOSBox-X maps the card's ROM into the guest and runs it at guest boot.
- On real DOS, a loader copies the ROM into upper memory and calls its init.

Both need ISA memory cycles (see 16-bit cards above).

## Motherboards with an IT8888 on board

**Why:** an old board whose chipset has an IT8888 soldered on should just work.

**What exists:** the path code already copes with servers that have several root buses (DL380 Gen10, one per socket). It finds the IT8888's root bus from Plug and Play, reads that root bus's I/O ranges and picks the alias block that root bus owns (it8888ctl `bridge-path`, `alias`; core `hw/pci_path.c`).

**To do:**

- On-board IT8888s: no PCIe-to-PCI bridge above it, so the path may be just the host bridge. The IT8888 may also be the board's subtractive decoder, or sit next to an onboard ISA bridge. Find a board to test on first.
- Up to 8 ISA slots per card: what the bus can drive electrically, and how the driver lists what is in each slot.

## ISA over LPC

**Why:** LPC-to-ISA adapters (the community "dISAppointment" board on the TPM header) give ISA slots on boards with no PCI slot. Our software stack could serve them too: the card modules, DOSBox-X bridge and DOS tools, on a different bus backend.

**To find out first:**
- **DMA:** LPC DMA uses LDRQ#. Forum reports say recent Intel chipsets dropped it, and some boards no longer expose LPC at all (SPI TPM). These reports are unverified.
- **Backend:** what a backend for an LPC bridge needs, in place of the IT8888's DDMA and config space. The card modules above `isa8888_backend` should not need to change.

## Direct DMA and IRQs on ICH5 boards (low priority, to investigate)

Added 2026-12-22.

**Why:** on some older chipsets the card's DMA and interrupts might reach the PC directly, with no DDMA translation and no polling. DOS games could then program the chipset's own DMA controller as they do on a real ISA PC.

**What exists:**

- The DOS test machine: a PCI-only Nixsys board with an ICH5 (82801EB) and a Celeron. The board model is unknown.
- The [ICH5 datasheet](https://www.recomb-omsk.ru/published/SC/html/scripts/doc/82801eb-82801er-io-controller-hub-5.pdf) lists PC/PCI DMA with two request/grant pairs, and serial interrupts.
- The IT8888 has the matching pins. On the rev 0 card, PPDGNT# is on J6 and PPDREQ# on J7. SERIRQ goes only to its pull-up, R17.
- PC/PCI DMA is off in the IT8888 setup today (cfg48).

**To find out first:**

- Whether the board brings these signals out: an SB-LINK or PC/PCI header for DMA, a TPM or LPC header for SERIRQ. The second PC/PCI pair shares its pins with REQ5#/GNT5#, so the board may use it for a PCI slot.
- Pinout and signal voltages, before any wire goes on.
- Whether the BIOS sets up PC/PCI DMA and serial interrupts, or it8dos has to.
- Whether SERIRQ timing works from a PCI slot, since it follows the PCI clock.
- Whether game ports such as 220h reach the PCI slot under DOS.

## Windows interrupt straight from boot (low priority)

Added 2026-12-25.

**Why:** after a restart of the PC, the driver has no interrupt until something asks for it again. The scripts with `-HwIrq` do that by themselves, from an administrator PowerShell. With only a conf file, `irq_try.ps1 -On` has to run once after each restart, or the cards are polled.

**What is known** (two restarts on the M93p, driver 0.7.3): the driver adds the interrupt to what `ROOT\IT8888IRQ` needs, and that device then does not finish starting. Windows reports no problem code for it. A restart of only that device (`it8888ctl irq on`) works every time.

**To find out first:**

- Why Windows leaves the device waiting. A guess: early in the boot it puts off devices that need an interrupt, and does not come back to this one.
- Whether the driver can get it started later by itself, for example by not asking during boot and asking once the PC is up.

Each try needs a driver reinstall and a restart of the PC.

## What switches the DOS timer off (low priority)

Added 2026-12-26.

**Why:** `gus8888` lives on the clock chip's interrupt (IRQ 8). On the M93p something switches it off, once in each of the last three `regress` runs. `gus8888` notices within about 50 ms and starts it again, and all three runs passed with good sound, so nothing is broken today.

**What is known:** the eight numbers were the same the first two times, `00 00 00 C0 00 02 40 00`, and `00 00 08 C0 08 02 40 00` the third time, when the card's own IRQ 11 happened to be waiting. The enable bit for the periodic interrupt was off in the clock chip (register B read 02h), and nothing was stuck in the interrupt controllers. It has not been seen in simulation.

**To find out first:**

- When it happens: which game, and whether at its start, in the middle or at its end. `gus8888` could write down the time and the video mode.
- Who does it. A guess: the PC's BIOS or the game.

## An online game on FreeDOS, all on ISA cards (future task)

Added 2026-12-27. An idea for later, nothing of it is started.

**Goal:** the PC starts FreeDOS from a USB stick, with no Windows and no DOSBox-X. A game starts from a disk on the ISA SCSI card and is played online through the ISA Ethernet card, with sound and music from a PicoGUS and the picture on a PicoGFX. First Doom deathmatch, later a real-time strategy game.

| Part | Works today | Missing |
| --- | --- | --- |
| FreeDOS from USB | yes, on the M93p | nothing |
| Sound and music: PicoGUS | yes, `gus8888`: Doom, Duke Nukem 3D and Rise of the Triad on the M93p | sharing the ISA8888 with the other drivers (below) |
| Game disk: SCSI card (UMAX UDS-IS11) | C: in DOSBox-X on the M93p with a BlueSCSI: 21 MB copied and compared, reading at 317 KB/s | a resident DOS driver that makes the disk a drive letter, like `fd8888` for the floppy. The core code (`cards/isa8888_scsi.c`) is written to build for DOS |
| Network: NE2000 | `it8dos test` checks its address and buffer RAM on real DOS. DHCP, ping and telnet in DOSBox-X | a packet driver that works on real DOS behind the ISA8888, then the online part (below) |
| Picture: PicoGFX | Doom showed in DOSBox-X on Windows, but the PC froze after some seconds | the cause of that freeze first, then a DOS driver of its own |

**What has to be solved:**

- **One owner for the ISA8888.** `gus8888` and `fd8888` cannot be loaded together today, because both would drive the ISA8888. Here sound, disk, network and picture need it at the same time. Either one resident program with a module for each card, or a small shared part that hands out turns. DOSBox-X already does this for the PicoGUS, the NE2000 and the floppy. This comes first: every other part builds on it. It is step 1 of [the DOSBox-X to DOS pass](#the-dosbox-x-to-dos-pass).
- **Picture.** `screen = picogfx` gets finished pictures from DOSBox-X, and real DOS has nothing like it.
  - Simplest idea: the game draws on the PC's own graphics as always, and a resident part copies the picture from there, packs it and sends it to the card.
  - Doom's video mode keeps its pixels in four planes. Reading them back changes the graphics chip's registers while the game draws, so that has to be kept apart.
  - Time: on the M93p 1,224 recorded Doom pictures took 39 s to send, and 25 s of that were port accesses. In DOSBox-X another thread does that. On DOS it comes out of the game's own time, next to sound and network, so expect fewer pictures a second.
- **Two PicoGUS boards.** A PicoGFX is itself a PicoGUS with a Pico Plus 2, and has no GUS sound today. So the sound comes from a second PicoGUS, and there is one (2026-12-27). They do not answer at the same ports, the PicoGUS control port included (from both firmwares' source, 2026-12-29), but the PicoGFX needs its IRQ and DMA jumpers off. With both in, the setup found each and the PicoGFX's speed test passed on the M93p (2026-12-29); DOSBox-X can use both in one game since then (`dev_gus_doom.ps1 -PicoGfx`), passed on the M93p with Doom (2026-12-29). On real DOS not yet.
- **Ports.** The SCSI card's 340h clashes with the PicoGUS in GUS mode (340h-34Fh). A jumper on J4 should move it to 320h-33Fh, not tried. Its wake-up port 779h is opened in place of the PicoGUS control port, or since 2026-12-30 with `it8dos setup disks` in place of 280h-2FFh. Then check that the windows for all the cards fit in the IT8888's six.
- **Slots.** The SCSI card's fast mode was tried 16 bits at a time, which needs all of the slot's 16-bit part. With that part added to the backplane's connector it reads about 400 KB/s there too, next to three other cards (2026-12-29). A second ISA8888 for the SCSI card would still avoid the port clash.
- **Packet driver.** The usual `NE2000.COM` expects the card at 300h, a 16-bit slot and an ISA interrupt. Here the card is at 8300h, may sit in an 8-bit slot, and interrupts on a PCI line that the PicoGUS uses too.
  - Written on 2026-12-27, a packet driver of our own on the core code: `ne8888`, simulation only.
- **Online.** Doom and most DOS games of its time play over a local network (IPX), not over the internet.
  - [Dali](https://github.com/fragglet/dali) lets a real DOS PC join a DOSBox network server through a packet driver, so the other players can use DOSBox. Its page calls it very alpha.
  - [udpsetup](https://github.com/fragglet/vanilla-utilities) is a network driver for DOS Doom alone. Not looked into yet.
  - [ipxbox](https://github.com/fragglet/ipxbox) is such a server to run ourselves.
  - Not tried here with any of them. Check the licenses before anything is copied to a stick by our scripts.
- **Memory.** Count what is left for the game with all the drivers loaded. Since 2026-12-27 `fd8888` takes about 53 KB of conventional memory, `hd8888` 30 KB and `ne8888` 26 KB.

**Steps, each one useful by itself:**

1. The shared owner: `gus8888` and `fd8888` loaded together, music playing during a floppy read.
2. The packet driver on real DOS: DHCP and ping, then ping while Doom plays.
3. The SCSI disk as a drive letter: start Doom from it, with PicoGUS sound.
4. Doom deathmatch against a second PC on the local network, then over the internet.
5. The picture on the PicoGFX, once Doom runs on it in Windows without a freeze.
6. A strategy game, for example Warcraft II or Command & Conquer. New for `gus8888`: test its sound alone first. If it runs too fast, it needs the [throttler](#cpu-throttler-for-real-dos-dosbox-x-style-cycles).
