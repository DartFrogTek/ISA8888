# Compatibility

What has been run, on which board revision and software version. Unless the Notes say otherwise, the PCIe-to-PCI bridge is an ITE IT8893; for ASMedia ASM1083 adapters see [PCIe-to-PCI adapters](asm1083.md). The first rows were carried over from the research repository's results (December 2026). Add a row when you test something; open an issue with the card report template for problems.

| Card | Mode | Board | Software | Windows tools | DOSBox-X | Notes |
| --- | --- | --- | --- | --- | --- | --- |
| PicoGUS v4.1.1 | GUS | isa8888-rev0 | 0.1.0 | yes (DDMA tone, WAV stream) | yes: DOOM, Second Reality, ST3 | DDMA channel 1 |
| PicoGUS v4.1.1 | Sound Blaster 2.0 | isa8888-rev0 | 0.1.0 | yes | yes: DOOM, Duke3D, ROTT | music and SFX |
| PicoGUS v4.1.1 | Sound Blaster 16 | isa8888-rev0 | 0.1.0 | yes | yes | see `testbed/cards/sb16-picogus.psd1` |
| PicoGUS v4.1.1 | Sound Blaster Pro | isa8888-rev0 | 0.1.0 | yes | partly | see `testbed/cards/sbpro-picogus.psd1` |
| NE2000 | network | isa8888-rev0 | 0.1.0 | yes (PROM read) | yes: mTCP DHCP, ping | |
| DTK PII-101, TEAC FD-55GFR | floppy | isa8888-rev0 | 0.4.0 | yes (READ ID at 250, 300, 500 kbps) | yes: 360K disk as A:, read only | needs the 14.318 MHz oscillator on B30; channel allow mask 0E (DMA 2) |
| PicoGUS v4.1.1 | GUS | isa8888-rev0 | 0.4.0 | yes (DDMA landing, verify clean) | yes: DOOM | behind an ASM1083 (Lenovo M93, 2026-12-17); 5,377 DDMA transfers, 0 errors |
| PicoGUS v4.1.1 | Sound Blaster 2.0 | isa8888-rev0 | 0.4.0 | yes | yes: DOOM, music and SFX | behind an ASM1083; music needs `dev_sb.ps1 -CardOpl` |
| NE2000 | network | isa8888-rev0 | 0.4.0 | yes (PROM read) | yes: mTCP DHCP, ping, telnet | behind an ASM1083 |
| DTK PII-101, TEAC FD-55GFR | floppy | isa8888-rev0 | 0.4.0 | yes (READ ID at 250, 300, 500 kbps) | yes: 360K disk as A:, read only | behind an ASM1083; channel allow mask 0E (DMA 2) |
| NE2000 (Edimax EN-2000PXA, Realtek RTL8019 type) | network, 8-bit slot | isa8888-rev0 | 0.4.0 | yes (PROM read) | yes: mTCP DHCP, ping, telnet | behind an ASM1083, on a backplane with a floppy controller and a PicoGUS; see [testbed](testbed.md#two-cards-on-one-isa8888) |
| Sound Blaster 16 CT2230 (DSP 4.11) | Sound Blaster 16 | isa8888-rev0 | 0.7.3 | yes (8-bit and 16-bit tones over DMA 1) | yes: DOOM, music on its OPL3 and SFX | behind an ASM1083, 2026-12-26, with a floppy controller and an NE2000 fitted; IRQ 5 and DMA 1 come from the [card setup](testbed.md#a-sound-blaster-16-ct2230) |
| Sound Blaster 16 CT2230 next to a PicoGUS v4.1.1 in GUS mode | Sound Blaster 16, GUS | isa8888-rev0 | 0.7.3 | yes (tone over DMA 3) | yes: DOOM on each, and on both at once (effects on the CT2230, music on the PicoGUS) | behind an ASM1083, 2026-12-26; the CT2230 on IRQ 7 and DMA 3 ([testbed](testbed.md#a-ct2230-next-to-a-picogus)), both in one game too ([how](dosbox-x.md#two-sound-cards-in-one-game)) |
| PicoGUS v4.1.1 | Tandy/CMS, AdLib, USB, with joystick and mouse | isa8888-rev0 | 0.7.3 | yes (`pgus-test`: Tandy, CMS, AdLib, joystick, mouse, CD-ROM, and MIDI on a Roland SC-88) | yes: Doom with MIDI, AdLib and joystick; the Tandy/CMS test tune (`dev_gus_doom.ps1 -Midi -Joy`, `dev_pgus.ps1`) | behind an ASM1083, 2026-12-26 and 27 ([testbed](testbed.md#the-rest-of-the-picogus)) |

## Behind an ASM1083 or ASM1085

Every card that works behind the IT8893 also works behind an ASMedia ASM1083 PCIe-to-PCI adapter, with driver 0.4.0 or later. See [PCIe-to-PCI adapters](asm1083.md) for the cause of the earlier freezes. Limits:

- The driver writes the IT8888's I/O windows as slow decode only when the bridge above it has the ID 1B21:1080. Behind another bridge that needs this, write the windows as slow (`A...`) by hand.
- Connect the adapter's auxiliary power input.
- I/O ports 8000-8FFF must be free for `bridge-open`.
- No ISA IRQ reaches the host. The DOSBox-X bridge does not need one.
- The DMA channel allow mask is stored per device instance, so it goes back to the default (0A) when the card moves to another slot. Since 2026-12-26 the [card setup](testbed.md#one-card-setup-per-boot) allows the channels of the cards it finds, whatever is stored.
