# Mod: 8-bit memory cards above 1 MB

Two diodes that let an 8-bit ISA card with memory answer when its PCI window is above 1 MB, for example at F00D0000h in place of 000D0000h. Written 2026-12-31. **Not built or tested yet.** The problem it solves is measured, the fix is not.

## Who needs it

An 8-bit card with memory or a BIOS, when its normal address below 1 MB is taken by the PC (USB, RAID or network option ROMs, or the PC's own BIOS copies). If the normal address is free, use that: it works with no mod.

16-bit cards that use MEMR# and MEMW# do not need it. Ports are not affected.

## The problem

The IT8888 has two pairs of memory strobes and chooses by the full PCI address:

| PCI address | MEMR#, MEMW# (C9, C10) | SMEMR#, SMEMW# (B12, B11) |
| --- | --- | --- |
| below 1 MB | driven | driven |
| above 1 MB | driven | not driven, the pull-ups hold them high |

An 8-bit card has contacts for the second pair only, so above 1 MB it never sees the access. Measured with a logic analyzer and a PicoMEM 2 at ISA D4001h: [testbed.md](testbed.md#8-bit-cards-with-memory).

## The circuit

```
 SMEMR# (B12) ---->|---- MEMR# (C9)       ---->|----  Schottky diode:
                                          anode    cathode (the end with the stripe)
 SMEMW# (B11) ---->|---- MEMW# (C10)

 4.7k from each of the four lines to +5V: already on our boards (RN2)
```

When MEMR# goes low it pulls SMEMR# low through the diode. In the other direction the diode blocks.

**Parts:** two small Schottky diodes, for example BAT85. Not 1N4148: it drops about 0.7 V, which leaves too little margin for a TTL low.

**Do not use a wire in place of the diode.** Below 1 MB the chip drives both lines of a pair. They do not switch at exactly the same moment (4 ns apart in our capture), so a wire makes two outputs work against each other. Any insulated wire, such as solid Kynar, is fine for connecting the diodes.

## On the original board (PCIe-PCI-ISA, `ISA8888_KiCAD`, Rev 00)

RN2 is a through-hole resistor strip with 11 pins in one row, set at 45 degrees. All four signals are next to each other on it. Pin 1 is the **square** pad.

| RN2 pin | Signal |
| --- | --- |
| 1 (square) | +5V |
| 2 | IOR# |
| 3 | IOW# |
| **4** | **SMEMR#** |
| **5** | **SMEMW#** |
| **6** | **MEMR#** |
| **7** | **MEMW#** |
| 8 to 11 | not used |

```
 RN2 pin:   1    2    3    4    5    6    7    8 ...
           +5V            SMR  SMW  MR   MW
                           |----->|--|          D1: pin 4 to pin 6, stripe at 6
                                |----->|--|     D2: pin 5 to pin 7, stripe at 7
```

1. Switch the PC off, unplug it and take the board out.
2. On the solder side, find RN2 by its row of 11 pads and pin 1 by the square pad. Count from there: seen from below, the row runs the other way.
3. D1: plain end to pin 4, striped end to pin 6.
4. D2: plain end to pin 5, striped end to pin 7.
5. The two diodes cross over each other's pins. Put sleeving on the leads, and keep them off R3, whose ground pad is 4 mm from pin 7.

Use RN2 and not the ISA slot's own pins: contact B9, two away from B11, is +12 V.

**On the newer boards** (`hardware/` in this repository) RN2 is a 16-pin surface-mount part with other pin numbers: SMEMR# is pin 3, SMEMW# pin 4, MEMR# pin 5, MEMW# pin 6 and +5V pin 16. The schematic numbers these pads differently, so go by the position on the part.

**On another board** find the four lines at the ISA slot (B12, B11, C9, C10) and check for a pull-up on SMEMR# and SMEMW#. Without one, add 4.7k from each to +5V.

## Check before power

Board out of the PC, with a multimeter on ohms, on RN2:

- pins 4, 5, 6 and 7 to pin 1: about 4.7k each, or somewhat less. Not near 0
- 4 to 5, 5 to 6, 6 to 7, 4 to 6 and 5 to 7: not near 0
- each of 4 to 7 to ground: not near 0

On the diode range, red on 4 and black on 6 reads about 0.2 to 0.3 V. The same for red on 5 and black on 7. Swapped, it must not read that low.

## Test

With our driver and a PicoMEM as the only card, as the first setup after a restart:

1. `it8888ctl setup` (not `setup low`)
2. `it8888ctl mem-write 0xD4001 0xA5`

Without the mod this prints `reads FF`. With it, it should print `reads A5`. Then restart and do the same with `setup low`, which must still work.

With a logic analyzer: trigger on MEMR# low with AEN low. SMEMR# must now go low with it.

On Windows XP with the Ortec card: set the window (config 70h) and the program's memory address to the high address again, C2F00D00h and F00D0000h for example. The high block must be free in that PC.

## Limits

- **Aliases.** The card sees only SA0 to SA19. With the mod it answers in every megabyte, not only the first. Open only the one window it needs.
- **No bus master cards.** They drive MEMR# and MEMW# themselves, so the mod passes their accesses above 1 MB on to the 8-bit card. Not measured.
- **DMA of other cards looks fine,** but has not been tested with the diodes fitted. Without them, none of the four memory strobes moved during DMA to a PicoGUS (DMA 1) and from a floppy (DMA 2), so the diodes have nothing to pass on. 16-bit DMA is not measured. [Details](../dev/ROADMAP.md#8-bit-memory-cards-in-the-high-window-two-diodes-and-two-jumpers).
- **Slower rising edge.** Above 1 MB only the pull-up brings SMEMR# and SMEMW# back high. With 4.7k that may take around 100 ns (estimate), and the write data stayed valid for about 110 ns after the strobe in our capture. Reads should not mind. If writes go wrong, make the pull-up stronger with the unused resistors of RN2 on the original board: join pins 8 and 9 to pin 5 (SMEMW#). That makes about 1.6k. The same with pins 10 and 11 to pin 4 (SMEMR#), only if reads need it. Pins 4 and 5 then read about 1.6k to pin 1 in the check above. A 1k resistor from pin 5 to pin 1 does the same job.

## On the next board revision

Both diodes on the board, each with a jumper to switch it on: [roadmap](../dev/ROADMAP.md#8-bit-memory-cards-in-the-high-window-two-diodes-and-two-jumpers).
