# software/testbed

Test programs, disk images, and card and program profiles, the same for every emulator and for real DOS. How to use it: [docs/isa8888/testbed.md](../../docs/isa8888/testbed.md).

| Path | What |
| --- | --- |
| `catalog.psd1` | every third-party item: source, license, SHA-256 |
| `fetch.ps1` | downloads or takes "bring your own" files, checks them, puts them in `hdd/` |
| `hdd/` | the DOS files the runners mount; only our config files are tracked |
| `disks/*.psd1` | disk profiles: which `hdd/` folders go where on a disk image |
| `mkdisk.ps1` | raw FAT16 hard disk image from a disk profile, no emulator needed |
| `cards/`, `programs/` | card and program profiles |
| `testkit.ps1`, `sb_games.ps1` | profile loading and per-game sound setup, used by the runners |
| `regress.ps1` | one regression run on the real card, compared with known-good results (`regress/`, not in git) |
| `card_capture.ps1` | one card alone, with a logic analyzer capture and a check for each bus operation ([how to](../../docs/isa8888/card-captures.md)); its plan is `card_captures.psd1` |
| `recover.ps1` | gets the ISA8888 and its cards back after sleep or a slow access, without a power-off; `-Test` finds out if that works |
| `tla/` | TLA714 logic analyzer captures from the dev PC ([README](tla/README.md)) |
| `cache/`, `byo/`, `out/` | downloads, your own files, built images (not in git) |
