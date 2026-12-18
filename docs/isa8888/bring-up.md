# Bringing up the card

Run once per boot, before any card test, from `software\drivers\windows\win10-kmdf\it8888vdma` in an elevated prompt. The values below are for the reference machine: an IT8893 PCIe-to-PCI bridge at bus 0 device 28 function 3, the IT8888 behind it on bus 3, and the card's I/O seen through the alias window at 8000h-8FFFh.

```bat
.\dist\Debug_x64\it8888ctl.exe init
.\dist\Debug_x64\it8888ctl.exe bridge-open
.\dist\Debug_x64\it8888ctl.exe cfgwrite 0x5C 4 0xe3008340
.\dist\Debug_x64\it8888ctl.exe cfgwrite 0x60 4 0xe2008240
```

- `init` applies the IT8888 default configuration and DDMA windows (expected values in [bring-up sequence](../dev/bringup_sequence.md)).
- `bridge-open` finds the bridges between bus 0 and the IT8888 and opens the 8000h-8FFFh I/O window on each one that needs it (the root port, and a positive-decode PCIe-to-PCI bridge such as the ASM1083; a subtractive IT8893 needs none). It writes nothing to a bridge that is already open. `it8888ctl bridge-path` shows the path read-only. On the reference machine this is the same as the older `bridge-iowin 0 28 3 0x8000 0x8fff`. For adapters with an ASMedia ASM1083 see [PCIe-to-PCI adapters](asm1083.md).
- The two `cfgwrite`s map ISA I/O ranges for the card (here a PicoGUS at 240h/340h).

`tests\restore_8888_8893_min.ps1` puts the reference machine's bridges back to their power-on state (its addresses are fixed: elsewhere, power off instead).

## Rules that keep the bus alive

The IT8888 can lock the PCI bus if DDMA is handled wrongly. The driver and the core enforce these; anything new must too. Details: [DDMA proof](../dev/DDMA_PROVEN_2026-12-01.md), [DDMA lock investigation](../dev/DDMA_LOCK_INVESTIGATION.md).

1. Never read the DDMA slave window or the bridge's config space while a channel is armed.
2. The moment a transfer completes, mask and master-clear the channel with posted writes, before anything else touches the bridge.
3. Never unmask a channel whose DREQ is not wired to a real device.

Next: [DOSBox-X](dosbox-x.md).
