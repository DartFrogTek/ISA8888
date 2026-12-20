# ISA8888 software (IT8888 driver and DOSBox-X bridge): roadmap

Items for later, in no fixed order.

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
