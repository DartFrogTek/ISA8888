# One card at a time, with a capture of every operation

Each ISA card alone in the TLA714 ISA probe card. For every bus operation the card can show, `card_capture.ps1` sets a trigger, runs a test, saves the ISA and the PCI side, and checks both against each other and against the IT8888G data sheet. Written 2027-01-01 to check the cards, the IT8888 and the driver core one by one.

**Status (2027-01-02):** works on the M93p with the TLA714, triggers loaded by script. Passed on the board with the crystal: PicoMEM (ports, memory), PicoGUS (ports, DMA to the card, TC, interrupt), NE2000 (8-bit and 16-bit ports, interrupt) and a floppy controller (ports, DMA from the card, TC). The PicoMEM run's `config` capture had a wrong trigger; it passed with the next two cards. Not run yet: the floppy controller's interrupt, 16-bit DMA, `-Reset` and the other cards.

## The setup

- PC slot, PCI probe card (LA 2), ISA8888, ISA probe card (LA 1), one ISA card. **No backplane and no male-to-male adapter**: a fault there looks like a fault of the card.
- Change cards only with the power off at the wall for 30 s.
- `-Board` is your name for the ISA8888 in the PC, such as `a` and `b`. The capture shows whether the board has the 14.318 MHz crystal, and the script writes that down. The floppy controller needs the crystal.
- On the board with the interrupt circuit, put on only the jumper for the IRQ of the card under test. See [INTA#](#what-the-old-captures-show).

## Once: save the triggers on the TLA

13 saved systems, in a folder `triggers` next to `tla_helper.vbs` on the TLA. The first card needs only five: `pci-config`, `isa-ior`, `isa-iow`, `isa-memr`, `isa-memw`.

1. Dev PC: `.\tla\tla.ps1 info`. On the TLA, stop the old helper, download the new one from the address it prints, and start it. `load` needs helper version 2.
2. TLA: load the saved system `standard`.
3. Leave both modules on. In the trigger window of LA 2, EasyTrigger, **Trigger on group value**: `PCI_Arb` = `XX0X`, binary (RST# low). That does not happen in a test, so LA 2 waits for LA 1, which triggers it too. Never leave it on the default, "If Anything": that fires at once.
4. In the trigger window of LA 1, the same kind of trigger with the event from the table. Press Tab after the value. Leave the trigger position at 50%.
5. File, Save System As, in `triggers`, under the name in the table, **without the captured data**, which would make every load slow. One file holds one trigger.
6. Change the value in LA 1 and save under the next name, and so on. LA 2 stays as it is.
   In the PowerTrigger tab, double-click the "If" box to see what a trigger really does: the module with the event needs **Trigger All Modules**. **Wait for System Trigger** is right only for the other module; on the one with the event it never fires (2027-01-02, `pci-config`).
7. `pci-config` is the other way round: LA 2 has the event from the table, and LA 1 gets `ISA_Ctl` = `XXXX00XXXXXXXXXXX` (IOR# and IOW# low at once), which never happens.
8. Dev PC: `.\tla\tla.ps1 load isa-ior`. It must say `Loaded isa-ior.`

`ISA_Ctl` is binary, 17 bits, in the order of the group: SMEMR# SMEMW# MEMR# MEMW# IOR# IOW# IOCHRDY BALE AEN SBHE# REFRESH# 0WS# MEMCS16# IOCS16# MASTER# IOCHCK# RESETDRV.

| Name | Module | Event |
| --- | --- | --- |
| `isa-ior` | LA 1 | `ISA_Ctl` = `XXXX0XXX0XXXXXXXX` (IOR# low, AEN low) |
| `isa-iow` | LA 1 | `ISA_Ctl` = `XXXXX0XX0XXXXXXXX` (IOW# low, AEN low) |
| `isa-memr` | LA 1 | `ISA_Ctl` = `XX0XXXXX0X1XXXXXX` (MEMR# low, no DMA, no refresh) |
| `isa-memw` | LA 1 | `ISA_Ctl` = `XXX0XXXX0X1XXXXXX` (MEMW# low, the same) |
| `isa-ior16` | LA 1 | `ISA_Ctl` = `XXXX0XXX0XXXX0XXX` (IOR# and IOCS16# low) |
| `isa-iow16` | LA 1 | `ISA_Ctl` = `XXXXX0XX0XXXX0XXX` (IOW# and IOCS16# low) |
| `isa-dack` | LA 1 | `ISA_DACK` is not `7F` (hex) |
| `isa-tc` | LA 1 | `ISA_DRQ` = `XXXXXXX1` (binary, the last bit is TC) |
| `isa-irq3` | LA 1 | `ISA_IRQ` = `XXXXXXXXXX1`, binary |
| `isa-irq5` | LA 1 | `ISA_IRQ` = `XXXXXXXX1XX` |
| `isa-irq6` | LA 1 | `ISA_IRQ` = `XXXXXXX1XXX` |
| `isa-reset` | LA 1 | `ISA_Ctl` = `XXXXXXXXXXXXXXXX1` (RESETDRV high) |
| `pci-config` | LA 2 | `PCI_Ctl` = `0XXXXXXXX` (FRAME# low, binary). It is the first thing in a boot, so the first PCI cycle is the configuration read |

The card has to hold its IRQ line low when it is idle: the PicoGUS (IRQ 5) and the NE2000 (IRQ 3) do, seen on 2027-01-02. A line that no card drives is high all the time, and then the trigger fires at once. The floppy controller (IRQ 6) is not checked yet: look at IRQ 6 in its `ior` capture first.

## A run

Elevated PowerShell in `software\testbed`, DOSBox-X closed, `tla_helper` running on the TLA, on a fresh boot:

```powershell
.\card_capture.ps1 -Card picomem -Board a -DryRun    # print the steps, touch nothing
.\card_capture.ps1 -Card picomem -Board a            # the whole card
.\card_capture.ps1 -Card picomem -Board a -Ops memr  # one operation again; add -NoRegress in the same boot
```

1. A PCI configuration read. Only as the first thing in a boot: after a card access it can freeze the PC behind the ASM1083.
2. `regress.ps1 -Card <card>`, without a capture. If that fails there is nothing worth capturing yet.
3. The operations, about a minute and a half each (estimate), most of it reading the captures.
4. With `-Reset`: RESETDRV, by `recover.ps1 -Test`. It resets the slot three times.

If a test fails, its capture is still saved and nothing else runs. After a freeze leave the TLA on, power the PC off at the wall for 30 s, boot, and run `.\card_capture.ps1 -Collect`.

Other options: `-Accept` saves the measured times as known-good, and later runs point out what moved by more than one PCI clock. `-Check <folder>` checks a saved run again. `-Report` makes a table of what every card has shown. `-Manual` if you want to load the triggers yourself.

Each operation has a folder in `regress\captures\<time>-<card>-<board>\` (not in git): `tla-isa.csv`, `tla-pci.csv`, `check.txt`, `result.json`.

## Which card shows what

What each one runs is in `software\testbed\card_captures.psd1`. This order starts with the cards that have passed before, and brings the operations in one by one:

| | Card | Needs | New here |
| --- | --- | --- | --- |
| 1 | `picomem` | all its jumpers off | port read and write, one 16-bit read split in two, memory below 1 MB with SMEMR# and SMEMW# |
| 2 | `gus` | GUS mode, IRQ 5, DMA 1 | DMA to the card, TC, interrupt |
| 3 | `ne2k` | port 300h, IRQ 3 | 16-bit ports with IOCS16# |
| 4 | `fdc` | crystal, drive, a readable disk | DMA from the card, channel 2. `-WriteTest -Disk <name>` adds DMA to it and **destroys a track** |
| 5 | `sb` | IRQ 5, DMA 1 | 16-bit DMA both ways, if the card has channel 5 (CT2230) |
| 6 | `ide` | the same card with a drive | 16-bit port reads |
| 7 | `scsi` | its drive, a boot of its own | another 16-bit card |
| 8 | `modem`, `io` | | `io` is for the serial/parallel card. Ports only |
| 9 | `video` | | memory above 1 MB: MEMR# alone, so an 8-bit card reads FFh there |
| 10 | `picogfx` | | ports only |

**The IT8888 can do more than these cards show.** Not covered: a card that takes the bus (MASTER#), IOCHCK# to SERR#, serialized IRQ, PC/PCI DMA, subtractive decode, CLKRUN#, the ROM chip select, DMA channels 0, 6 and 7, and type F DMA timing. They need other cards, other wiring or other driver settings.

## What is checked

A capture **fails** if:

- the operation is not in it, or the trigger never fired
- the address changes while a strobe is low
- a byte on ISA is not the one on PCI, or has no PCI cycle
- SMEMR# or SMEMW# is missing below 1 MB, or SMEMR# in the refresh
- a strobe is shorter than the data sheet's minimum, or has a glitch under 20 ns
- two DACK# are low at once, or a read and a write strobe
- PCI parity is wrong, or PERR# or SERR# is low
- BCLK or the PCI clock does not run: then the cables or the setup are wrong

It gets a **note**, and passes, for a strobe length that is not the data sheet's, IOCHRDY low for over 15 us, a refresh that is not every 15.4 us, INTA# to INTD# low all the time, and a time that differs from known-good. 16-bit DMA also only gets a note if the two sides differ, because no PCI capture of it exists yet to prove the check. DMA from a card was compared for the first time on 2027-01-02 (floppy controller): the IT8888 writes each byte to PCI by itself, at the first try, within about 0.1 us.

`.\tla\tla_check.ps1 <folder>` does all this for any folder with `tla-isa.csv` and `tla-pci.csv`, such as one from `regress.ps1 -Tla`.

## What the old captures show

| Capture | Checker |
| --- | --- |
| 20261231-114519-gus | nothing wrong. 2 port writes and 11 DMA bytes the same on both sides |
| 20261231-123124-picomem | nothing wrong on the bus: 18 of 18 reads the same on both sides. The PicoMEM did not answer in that run |
| 20261231-135616-picomem | SMEMR# (B12) never goes low |
| 20261231-150812-picomem | the same, on the board without the crystal |
| 20270101-091219-picomem | the address changes in 19 of 19 reads (the wire on A12), and no SMEMR# |
| 20270101-091833-picomem | nothing wrong. 22 of 22 reads the same on both sides, data 104 to 128 ns after MEMR# |

**INTA# is low in every sample of the five captures with the crystal board**, and never in the one with the other board. In the same captures IRQ 4, 9, 10, 11, 12, 14 and 15 are high, as lines are that no card drives. The cause is an IRQ jumper on the interrupt circuit for a line without a card. With all jumpers off INTA# is high (2027-01-01 and later). On 2027-01-02 the PicoGUS's `irq` operation ran four times. With all jumpers on, with only IRQ 6 and with only IRQ 7, INTA# was low the whole time. The driver's test passed all the same, with over 1200 calls that were not for the card, and in two of the runs the card's own line was not even connected. With only IRQ 5, INTA# goes low 72 ns after IRQ 5 goes high, 20 of 20 arrive, and no call is for anything else. A line with a jumper and no card is low in the capture, so the check names the jumper. So the `irq` operations of the PicoGUS and the NE2000 now fail unless INTA# is high first and goes low with the IRQ, and `it8888ctl irq test` looks for a held line first (from 2027-01-02, compiled and not run yet).
