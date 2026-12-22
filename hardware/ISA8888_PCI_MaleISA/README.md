# ISA8888 PCI, male ISA edge variant

Same board as `../ISA8888_PCI`, except the J10 ISA straddle socket on the top
edge is replaced by **male ISA card-edge fingers** on a 10 mm tab, so the card's
top edge plugs into a female ISA slot (for example on a passive ISA backplane).
J2, the rear ISA socket, is unchanged. Everything else (parts, routing, the PCI
edge) is the same as the original, and DRC, unconnected and schematic parity
are all 0.

## ISA edge

- 98 fingers, 2.54 mm pitch, 1.65 x 7.0 mm, starting 0.5 mm from the tip.
  A/C rows on the front (F.Cu, the component side) and B/D rows on the back
  (B.Cu), the same as a normal ISA card: with the component side facing you and
  the fingers pointing down, A1 is on the right and the 16-bit section is
  on the left. This is the opposite of the J10 straddle socket on the
  original board, where the front pads carry B/D, because a socket's contacts
  face the card's other side. Each finger has a short track and a 0.3/0.6 mm via
  that crosses to the layer where the old J10 pad's route arrives, so every
  existing route is kept.
- Tab outline 86.8-167.0 mm (62-pin section), key gap 167.0-173.16 mm,
  173.16-220.34 mm (36-pin section). That is the same geometry as the
  BusAnalyzer ISA16 card's J1.
- Board height from the PCI finger tip to the ISA finger tip is 90.7 mm, under
  the 106.68 mm PCI full-height limit.

## Clearance in the ISA slot

Numbers are for a Sullins EBC49 ISA slot (15.49 mm tall insulator, the card
seats 7.24 mm deep):

- The tab is 10.0 mm deep, so when the card is fully seated the board
  shoulders on either side of the fingers sit **2.76 mm above the top of the
  slot insulator**. There is a line and a note on User.Drawings.
- The adjacent ISA slots are 20.32 mm (0.8") away on either side. Only the bare
  tab sits below the insulator top, so nothing on this card can touch a
  neighbouring slot's connector.
- The J2 rear socket body starts about 17.6 mm from the ISA tip and stands about
  15.5 mm off the back face. It clears the neighbouring slot's connector, but it
  takes most of the 20.32 mm space toward the next slot on the back side. If J2
  is populated (or has a card in it), leave the backplane slot on that side empty.

## Fab

Order as a plain 2-layer board: FR-4 1.6 mm, 1 oz, HASL lead-free or ENIG,
no gold fingers, no bevel. The stackup in the file says HASL with a
non-bevelled edge connector, so the Gerber job file reports that.
Vias are already 0.3 mm drill. The silkscreen block on the back lists the
optional upgrades (30 µ" hard gold on the PCI and ISA fingers, 45° bevel on both
edges) with "BUILT AS" tick boxes.

Track/space is 0.15 mm / 0.12 mm, as in the original board. That is tighter than
the 6/6 mil some fabs treat as standard. Your PCBWay cart showed the original board
at $68.88 for 5 with these rules, so they are left as is.
