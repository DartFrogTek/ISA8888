# hardware

One folder per board and revision. Licensed CERN-OHL-P v2 (see `LICENSE` in this folder).

```
hardware/
  lib/kicad/              shared KiCad symbols and footprints
  <board>-rev<N>/         one board revision
    *.kicad_pro/_sch/_pcb KiCad sources (version in board.json)
    <board>-rev<N>.pdf    schematic
    gerbers/              fabrication files
    bom.csv               BOM with manufacturer part numbers
    images/               photos and renders
    board.json            revision, build, KiCad version, status
    CHANGELOG.md          builds and changes
```

- A new PCB fabrication (any copper, outline or drill change) is a new revision folder: `isa8888-rev1`.
- A different chip or layer count for the same purpose is a new family: `isa8888-G-rev0`.
- A BOM or population change on the same PCB is a build letter in the board's CHANGELOG.
- The revision on the silkscreen matches the folder name. Board releases are tagged `hw/<board>-rev<N>`.
- Library paths in `fp-lib-table` and `sym-lib-table` use `${KIPRJMOD}/../lib/kicad/...`, never absolute paths.
