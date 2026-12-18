# Contributing

## Layout rules

- **Logic goes in `software/core`.** Anything about the IT8888, the ISA bus or a card is plain C99, with no OS headers and no globals, so every driver and emulator can use it. Platform folders only adapt it.
- **One folder per platform, emulator and board.** A new one follows the shape of the existing ones (see the README in `software/drivers`, `software/emulators`, `hardware`). No empty placeholder folders.
- **No binaries or build output in git.** Release builds go to GitHub Releases. Third-party programs are fetched by `software/testbed/fetch.ps1`, never committed.
- **Scripts** are PowerShell and must run in both Windows PowerShell 5.1 (what every Windows PC has) and PowerShell 7. Use repo-relative paths (no user paths, no drive letters). Do not use what 5.1 lacks: `??`, `?:`, `&&`/`||` between commands, `?.`, `ForEach-Object -Parallel`, `$IsWindows`, `-AsHashtable`, `-AsByteStream`, `[IO.Path]::GetRelativePath`. Keep `.ps1`/`.psd1` files ASCII, since 5.1 reads a file without a BOM as ANSI. Pass `-Encoding` when writing text.

## Licenses

- Code in `software/` is MIT unless its folder says otherwise. Start new C files with `/* SPDX-License-Identifier: MIT */`.
- Emulator glue and patches take the emulator's license (`software/emulators/dosbox-x/glue` and `patches`: GPL-2.0-or-later). Never put core logic there.
- Hardware is CERN-OHL-P v2.

## Before a pull request

- `software/core/tests/run_tests.ps1` (or `run_tests.sh`) passes.
- New hardware behaviour that can hang the bus is documented in `docs/dev/` and enforced in `software/core`.
- Hardware tests say which board revision, card and software version they ran on.

## Versioning

- Software: one version for `software/`, [Semantic Versioning](https://semver.org/), tags `vX.Y.Z`, stays `0.x` while interfaces change. The Windows driver version is `X.Y.Z.<build>`.
- Hardware: a new PCB is a new revision folder (`isa8888-rev1`); a different chip or layer count is a new family (`isa8888-G-rev0`); a BOM-only change is a build letter in the board's CHANGELOG. Tags: `hw/<board>-rev<N>`.
- Changes go in [CHANGELOG.md](CHANGELOG.md) (software) or the board's own CHANGELOG (hardware).
