# ISA8888 software (IT8888 driver and DOSBox-X bridge): roadmap

Items for later, in no fixed order.

## The goal: a plug and play ISA bus

Added 2026-12-20.

The software side should behave like a plug and play ISA bus. The driver finds every IT8888 and every bridge above it, then sets up all it can without user steps: windows, DMA channels, interrupts and the cards behind them. User steps that today stand in for this:

- `set_channel_mask.ps1` and a full power-off for each mask change;
- the per-card setup scripts (`dev_sb_setup`, `dev_fdc_readid`, `dev_ne2k_prom`) and their fixed window values;
- the reboot after each change of configuration.

The items below all serve this goal. Each one says what exists today and what to find out first.

## Full autoconfiguration without a reboot

**Why:** every change of card, window or channel needs a power-off today. The rules behind that are real (a second default init froze the PC; an allowed channel whose DREQ floats froze the bus, rule 3), so autoconfiguration has to keep them, not skip them.

**Ideas:**

- Dynamic masks. The DMA channel allow mask is read once at driver start (see the runtime mask item below). Find out whether the bridges can be set up once, wide enough, so that only the IT8888's windows and the driver's masks change at run time. For example, the 8000h-8FFFh alias window stays open on every bridge, and the IT8888 windows move inside it.
- Card detection with no writes to unknown ports: read-only probes first (as `pgus-check` and the floppy MSR check do today), and a card profile chosen from what answers.
- A safe way to change the IT8888's windows while the driver runs, keeping the wedge rules (read after every card write, no config access during a transfer, power off after a slow access).
- Resource arbitration inside the driver: no two cards or modules on the same ports, DMA channel or IRQ.

**To find out first:** which IT8888 settings can change with the card in use, and which only at start. The default init is the known one-per-boot step.

## Several ISA8888 cards, and motherboards with an IT8888 on board

**Why:** one PC with more than one ISA8888, or an old board whose chipset has an IT8888 soldered on, should just work.

**What exists:** the path code already copes with servers that have several root buses (DL380 Gen10, one per socket). It finds the IT8888's root bus from Plug and Play, reads that root bus's I/O ranges and picks the alias block that root bus owns (it8888ctl `bridge-path`, `alias`; core `hw/pci_path.c` `isa8888_path_pick_alias`). Multiple cards extend that work.

**To do:**

- The driver and the tools handle N devices: one alias block per card, no overlaps, each card on its own root bus range where needed.
- `it8888ctl` and DOSBox-X choose a card (by location or serial), with one as the default.
- On-board IT8888s: no PCIe-to-PCI bridge above it, so the path may be just the host bridge. The IT8888 may also be the board's subtractive decoder, or sit next to an onboard ISA bridge. Find a board to test on first.
- Up to 8 ISA slots per card: what the bus can drive electrically, and how the driver lists what is in each slot.

## Native DOS support and testing, higher in the stack

**Why:** real DOS is first-class. Fixes go in the right layer, and the core already builds as 16-bit DOS code (it8dos).

**To do:** grow it8dos from bring-up commands (`path`, `gussetup`, `gusup`) into the setup tool a DOS user runs once at boot. It should use the same core code as Windows: path, windows, DMA, card modules. Add a DOS test pass to every change that touches core, on the card and in DOSBox-X (`-sim`, `-sim:asm`).

## Hardware interrupts after the circuit change

**Why:** the NE2000 runs polled today, with no IRQ line. Before new PCBs are ordered, the current card gets a bodge: open-drain inverting logic on the interrupt lines.

**To test, after the bodge:**

- Hardware interrupts end to end, from ISA IRQ to IT8888 to PCI INTx to the driver (`irq-status`, `wait-irq`). Watch the interrupt count on the ASM1083, whose early revisions are known to lose INTx deassert messages (see `bridge-path`'s note).
- Software interrupts (the bridge's IRQ synthesis for the guest) next to the hardware ones: which cards need which, and how the two mix.
- Then drive the NE2000 and the sound cards by interrupt instead of polling.

## Core modules: one module per function

**Why:** a card can combine functions, for example NE2000 networking plus a game port. Today the logic for each card type sits in its own place (`cards/isa8888_floppy`, `cards/isa8888_gf1`, the NE2000 code in the bridge).

**Idea:** core modules that are independent of one another and all use the core services (`isa8888_backend`, `hw/`). One module per function: FDC, GF1, SB DSP, NE2000, game port, parallel port, VGA, SCSI, keyboard and mouse. A card profile lists the modules its card needs, and the driver or DOSBox-X loads those.

**New functions to support:** parallel port, VGA, SCSI, keyboard/mouse, game port.
- Each one needs its own investigation first: ports, DMA, IRQ and memory windows.
- VGA and some SCSI cards need ISA memory cycles, not only I/O. Check what the IT8888 forwards for memory and how the bridges route it.

## ISA over LPC

**Why:** LPC-to-ISA adapters (the community "dISAppointment" board on the TPM header) give ISA slots on boards with no PCI slot. Our software stack could serve them too: the card modules, DOSBox-X bridge and DOS tools, on a different bus backend.

**To find out first:**
- **DMA:** LPC DMA uses LDRQ#. Forum reports say recent Intel chipsets dropped it, and some boards no longer expose LPC at all (SPI TPM). These reports are unverified.
- **Backend:** what a backend for an LPC bridge needs, in place of the IT8888's DDMA and config space. The card modules above `isa8888_backend` should not need to change.

## Card control app: taskbar icon and volume control

Added 2026-12-14.

**Why:** a small program for users of the it8888vdma driver: a taskbar (tray) icon that manages the card. When the card behind the IT8888 is a sound card, it also gives volume sliders or boxes for the card itself.

For now everything stays stock: no mixer writes, and the games keep their shipped volumes. Line-in recordings measured the card's FM music 3 to 14 dB under its digital effects (SB_STEP_TEST_REVIEW.md (research repo) 42f-42g). But the speakers in use are poor, so it isn't clear how much of what was heard is the card and how much the speakers. Instead of fixed per-game or per-card values, users get a control.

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

## Runtime DMA channel allow mask (to investigate)

Part of the autoconfiguration goal above.

Added 2026-12-20.

**Why:** today the driver reads `ChannelAllowMask` once at start, so every mask change needs `tests\set_channel_mask.ps1` and then a full power-off. The stored value is also lost silently:
- A reinstall can reset it, and so can moving the ISA8888 to another slot or adapter (a new device instance).
- On 2026-12-20 the mask was back at 0A after a drive swap. DOSBox-X then logged "DDMA arm (ISA->RAM) refused", and `it8888ctl state` showed "channel allow mask 0A; refused: channel 1".

**Idea, not decided:**
- A driver call (`IOCTL_IT8888_SET_CHANNEL_MASK`, it8888ctl `chmask 0x0E [persist=1]`) that changes the mask with no restart.
  - Refused while a channel is armed or abandoned.
  - Channel 4 (cascade) always dropped.
  - `persist=1` also writes the registry value.
- `dev_floppy.ps1`, and DOSBox-X with `card = fdc`, enable channel 2 themselves at start, and maybe drop back afterwards.
- A default `ChannelAllowMask` in the INF (HKR AddReg), so a reinstall keeps a known value.

**To check first:**
- Whether changing the mask at runtime is safe in every state. The mask touches no card register; the rule 3 hazard (unmasking a channel whose DREQ floats) happens at DDMA_ARM. Confirm that nothing else reads the mask at an awkward moment (GET_STATE, the auto-finish path).
- Who may change it: any opener, or only when nobody else has the driver open.
- How this fits the card control app's mask page above. It may be the same feature, with the app as its front end.
