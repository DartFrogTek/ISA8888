# TLA714 from the dev PC

Start and stop captures on the TLA714 logic analyzer and get the data back, over the network. Written 2026-12-22 for TLA software 4.4 on Windows 2000. First run on the TLA passed the same day: capture started, 1000 samples read back, 4 ns apart with no gaps.

- `tla.ps1` runs on the dev PC. It listens on TCP port 8714 only while a command runs, and answers only the TLA's address.
- `tla_helper.vbs` runs on the TLA. It asks the dev PC for work and passes it to the TLA application through Tektronix's TPI. It opens no port and changes no setting on the TLA.

## First run

**Save the capture that is on the TLA now if you need it. The test replaces it.**

1. Dev PC, PowerShell as administrator, once: `.\tla.ps1 firewall`
2. TLA: open the TLA application and wait until it is fully started.
3. Dev PC, normal PowerShell: `.\tla.ps1 test`. It prints an address and waits 5 minutes.
4. TLA, in Internet Explorer: open that address and save `tla_helper.vbs`, for example on the desktop. Double-click it. Use the same Windows account that runs the TLA application.
5. The dev PC shows the modules, runs a capture and ends with PASS or FAIL. The capture is a comma-separated file in `runs\` (not in git).

Leave the helper window open. Later commands need only step 3. Ctrl+C in that window stops the helper.

## Commands

| Command | What it does |
| --- | --- |
| `info` | TLA version, modules, memory depth, channel groups. Changes nothing |
| `start`, `stop`, `status` | control a capture. `start` replaces the last one |
| `pull` | get the last capture: `-Slot`, `-First`, `-Samples` (0 = all), `-Out` |
| `test` | `info`, `start`, `stop` and `pull` in one go |
| `load <name>` | load the saved system `triggers\<name>.tla` next to the helper: names, groups and trigger. Replaces the capture. Needs helper version 2 (2027-01-01); works on the TLA714 |

With two modules fitted, `pull` and `test` read the first one. `info` shows the slot numbers; pick the other with `-Slot`.

Good to know, from the first run:

- Each module takes two slots, so `info` lists it twice: slots 1 and 2 are LA 1, slots 3 and 4 are LA 2.
- Each line of a capture is one sample. The last column is the time in picoseconds.
- The columns have no names. The TLA returns module and group names in a form VBScript can't read, so `info` shows an error there. It does no harm.

If the TLA has another address, add `-Tla <address>`, also for `firewall`.

## With a regression run

`regress.ps1 -Tla` (2026-12-31) starts a capture before the first card step and saves it in the run's folder. `regress.ps1 -TlaCollect` gets it after a freeze and a reboot. The steps are in `tla_run.ps1`; usage is in [testbed.md](../../../docs/isa8888/testbed.md#with-the-logic-analyzer).

1. TLA: load the saved system `standard` (names and triggers), set the trigger, then start `tla_helper`.
2. Dev PC: `.\regress.ps1 -Card gus -Tla`

- Run no other `tla.ps1` during it: only one can use port 8714.
- The trigger is taken to be in the middle of the capture, where the TLA puts it by default. If you moved it, use `-TlaSamples 0`.
- After Ctrl+C the TLA still waits. `-TlaCollect` stops it and saves what it has, into the newest run with `-Tla`, or into `-TlaFolder <name>`.
- Leave the TLA on and don't press Run on it after a freeze: a new capture replaces the old one.

### A trigger for a freeze

**Untested idea.** Script commands can't make a trigger, so this is set by hand, on LA 1 (ISA); saved once, `load` may bring it back. It looks for a cycle that starts and never ends. The [TLA7N4 datasheet](https://www.tek.com/en/datasheet/tla7n4-logic-analyzer-module) lists what it needs: several states, two counter/timers and timer values as events. Check in the trigger window that the older TLA7M4 offers the same.

| State | If | Then |
| --- | --- | --- |
| 1 | MEMR#, MEMW#, IOR# or IOW# is low | reset and start the timer, go to state 2 |
| 2 | all four are high | go to state 1 |
| 2 | otherwise, and the timer is over 100 us | trigger all modules |

The longest normal strobe measured so far is about 3.4 us (IOW# during GUS DMA), so 100 us leaves room for a slow card. It catches only a freeze with a stuck ISA cycle. A freeze on the PCI side with ISA quiet does not fire it.

## Check a capture

`.\tla_check.ps1 <folder>` reads `tla-isa.csv` and `tla-pci.csv` from a run's folder and says what is wrong on the bus. It needs no card and no TLA. `card_capture.ps1` uses it for [one card at a time](../../../docs/isa8888/card-captures.md).

## If it does not connect

- The TLA cannot open the address: run `.\tla.ps1 firewall` again. If Windows asked about PowerShell and the answer was Cancel, it made a block rule for PowerShell. Delete that rule in Windows Defender Firewall, Inbound Rules.
- The dev PC got a new address: download the helper again, or run `cscript //nologo tla_helper.vbs http://<dev PC>:8714` on the TLA.
- "Connect to the TLA application" fails: the TLA application is not open, not finished starting, or runs under another account.
