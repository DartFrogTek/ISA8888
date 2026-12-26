# ISA8888 control panel: design proposal

Added 2026-12-20. Status: proposal, nothing built. Grows the "Card control app" item in [ROADMAP.md](ROADMAP.md) into a full design.

## The idea

Not another plain hardware configuration utility: a control panel that is itself a piece of retro computing culture. Its look comes from late-1990s and early-2000s demoscene productions, cracktros and skinned media players, where the artwork *is* the window (shaped, bitmap-skinned, per-pixel alpha windows).

It follows the same architecture as the driver: **one portable C99 core with thin OS-specific layers.** It should also be small enough to run comfortably on a period-correct PC.

The artwork is original. It takes the style of that era, not any particular production's art, logos or layout.

## 1. Visual identity

- Metallic, three-dimensional ISA8888 lettering.
- An irregular silhouette with truly transparent surroundings.
- PCB traces connecting the sections of the interface.
- Recessed metal panels holding the controls.
- LEDs that show real hardware activity (see section 6 for what they may read).
- Bitmap fonts and custom graphical controls.
- Subtle animated electrical effects, optional and off when idle.

**The card as the interface.** Export the ISA8888 KiCad model to Blender and pre-render the card itself as part of the window. Clicking the IT8888 chip opens its configuration registers; clicking the ISA connector shows its assigned resources; clicking the bridge shows the PCI path.

## 2. Architecture

```
control panel app       shared logic, screens, skin engine, widgets
  |-- graphics API      framebuffer out, input in, tray, window shape
  |     `-- platform    win32 / dos / linux / sdl3 (optional)
  `-- device API        cards, path, resources, state, validated changes
        `-- the same core and driver calls it8888ctl uses
```

- **The GUI knows nothing about hardware.** It has no PCI config access, no DMA, no driver internals. It asks the device API for information and sends requests through it.
- **The device API belongs in `software/core`.** It would be a shared library also used by it8888ctl, so the panel and the command-line tool never carry two copies of the same logic. That is the rule the rest of the stack already follows. Most of it exists as it8888ctl code today:
  - `state`, `info` and `bridge-path` (core `hw/pci_path.c`);
  - the window decode (core `hw/it8888_cfg.c`);
  - the card profiles in `software/testbed/cards`.
- **Capabilities are discovered, not assumed.** The panel reads the driver features word (`GET_FEATURES`), the board revision and the fitted card, then shows only what that combination supports.

## 3. Rendering

**Recommended: our own small C99 software renderer**, compositing everything into a 32-bit RGBA framebuffer. Each platform only presents that framebuffer and forwards input. SDL3 is an optional presentation backend, never a requirement.

SDL3 does have what a shaped window needs, so it is a fair fallback for platforms we don't write by hand:
- `SDL_SetWindowShape` on a window created with `SDL_WINDOW_TRANSPARENT`, where fully transparent pixels also pass clicks through;
- `SDL_SetWindowHitTest` for drag regions;
- `SDL_CreateTray` (since 3.2.0).

**Platforms, in order.** The order follows where an ISA8888 driver exists or is planned; a panel with no driver below it has nothing to show.

| Order | Platform | Presentation | Why |
|---|---|---|---|
| 1 | Windows 10/11 | Win32 layered window (`UpdateLayeredWindow`, per-pixel alpha) | the it8888vdma driver |
| 2 | DOS | VGA/VESA framebuffer, full screen, no compositor | real DOS is first-class; it8dos and the core already build as 16-bit DOS code |
| 3 | Linux | X11 (shape/alpha) or Wayland (alpha surface, input region), or SDL3 | the planned Linux driver on `hw/service_hw.c` |
| later | Windows 95/98 | binary window regions (no per-pixel alpha) | only if a 9x driver is ever on the roadmap |
| not planned | macOS, UEFI | | no ISA8888 driver possible or planned there |

**Degrading on older systems:** Windows 98 has no per-pixel alpha, so the window uses a binary region instead. DOS has no desktop, so the panel runs full screen. The interface stays the same everywhere.

**Scaling:** pixel art at 4K is tiny. The renderer scales by whole numbers (1x, 2x, 3x) and follows the system's DPI setting.

## 4. Skin engine

The look is data, not code. A skin is a folder of images plus a layout file:

```
skins/
`-- isa8888_classic/
    |-- skin.ini        placement, hit areas, text fields, animation frames, drag regions
    |-- window.png      silhouette and background
    |-- logo.png
    |-- card_pcie.png
    |-- card_pci.png
    |-- buttons.png
    |-- switches.png
    |-- leds.png
    |-- font.png
    `-- tray_icon.png
```

A window is built in layers:

1. Window artwork: defines the visible silhouette.
2. Interactive elements: switches, buttons, sliders, tabs.
3. Dynamic elements: activity LEDs, animations, live values.
4. Information: hardware status and configuration values.

The community can make skins without touching or rebuilding the code, as with Winamp skins.

**Image format:**
- PNG through a single-header public-domain decoder (stb_image), so there's no library dependency.
- DOS may want a pre-converted format, such as BMP, TGA or our own, to save memory and load time.

**A plain built-in skin** with standard controls and keyboard navigation. It's for accessibility, for screens where the art doesn't fit, and for when the skin folder is missing.

## 5. Screens

| Section | What it holds |
|---|---|
| Overview | cards found, board revision, driver status |
| Bridge | the PCI path, each bridge, decode windows (`bridge-path` as a picture) |
| ISA resources | I/O ranges, memory ranges, DMA channels, IRQs |
| Card profiles | saved setups: PicoGUS, PicoMEM, floppy controller, NE2000, ... |
| Interrupts | hardware and software interrupt setup (after the interrupt circuit change) |
| DMA | channel allow mask, activity, transfer statistics |
| Diagnostics | register viewer, logs, safe tests, slot power check (can this PC cut the slot's power; [roadmap](ROADMAP.md#slot-power-a-check-in-the-control-panel-and-a-power-switch-board)) |
| Settings | startup, skins, notifications, profiles |
| Sound card | volume page (the original card control app item in the roadmap) |

**ASPM default (decided 2026-12-23):** automatic mode, with `busy` and `idle` times the user can change ([aspm.md](../isa8888/aspm.md)). Until the panel exists it stays off in the driver and is turned on with `it8888ctl aspm auto`. Behind an ASM1083/1085 there is no ASPM, so the option is greyed out.

## 6. Safety rules

These come from the card's freezes and override any visual idea above.

- **One opener at a time.** While DOSBox-X or a tool has the card, the panel shows state but does not open the card. Status comes only from the driver's hardware-free calls, the ones that don't claim ownership: `GET_STATE`, `GET_FEATURES`, `GET_SAFETY`. A live change goes through the owner (the bridge queues it between guest accesses), as the card control app item already says.
- **No config access during a transfer.** The register viewer reads the driver's copy, never live config space while a channel is armed. On the ASM1083 the config lock keeps a copy for exactly this case.
- **Changes are requests, and the driver decides.** Every change goes through driver-side checks before it is applied, especially:
  - the DMA allow mask (an allowed channel whose DREQ floats froze the bus);
  - IRQ routing;
  - bridge and IT8888 windows.
  The panel shows the driver's reason when a change is refused.
- **LEDs show what the driver already counts.** Accesses, DDMA arms, IRQs, slow accesses and refusals, read from `GET_STATE`/`GET_SAFETY` at a low rate. Never poll the card to light an LED.
- **No "test" button does anything the wedge rules forbid**, such as a second default init in one boot, or an arm with no requester.

## 7. Tray

The tray icon's colour follows states the driver already reports:

| Colour | Meaning |
|---|---|
| green | driver loaded, card found, no warnings |
| amber | warning: allow mask does not fit the card profile, slow accesses recorded, a reinstall since power-on |
| red | the driver has stopped card access (slow access stop), an abandoned arm, or the IT8888 is not answering |
| grey | no ISA8888 found, or driver not loaded |

Menu: open the control panel, card information, active profile, diagnostics, exit.

With the window closed the app stays resident, renders nothing, and only reads hardware-free state at a low rate. On DOS the same program runs as a standalone full-screen utility, with no tray.

## 8. Where it lives

```
software/
|-- core/            hardware core; add the device API here (core/device or similar)
|-- drivers/
|-- emulators/
|-- testbed/
|-- tools/
`-- panel/
    |-- app/         screens and app logic
    |-- gui/
    |   |-- render/  software renderer
    |   |-- widgets/
    |   |-- anim/
    |   `-- skin/
    |-- platform/
    |   |-- win32/
    |   |-- dos/
    |   |-- linux/
    |   `-- sdl3/
    |-- assets/
    `-- skins/
```

The app's own logic goes in `app/`, not `core/`, so it isn't confused with `software/core`. Only `platform/` changes much for a new OS.

## 9. First steps

1. **Device API in core:** the calls it8888ctl's `state`/`info`/`bridge-path` already make, as a library. it8888ctl moves onto it first, with no change in output.
2. **Renderer and skin engine,** with the plain skin, on Win32 layered windows.
3. **Overview, Bridge and DMA screens:** read only.
4. **Tray** with the colours above.
5. **First real skin,** including the pre-rendered card from KiCad and Blender.
6. **Changes** (allow mask, profiles), once the runtime-mask driver call from the roadmap exists.
7. **DOS port.**

## Decisions open

- The skin layout format: INI, or something with nesting.
- Whether animations ship on by default.
- Which device API calls need the runtime-mask and autoconfiguration work from the roadmap first.
- A name for the app.
