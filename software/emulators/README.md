# software/emulators

One folder per emulator, the same shape each time:

```
<emulator>/
  upstream/        git submodule of the emulator, pinned to a tested commit
  patches/         the smallest possible hooks into the emulator
  glue/            the emulator-side adapter: calls software/core, nothing else
  build.ps1        submodule + patches + copy core + build (Windows PowerShell 5.1 or 7)
  run/             runners: start a program on a card, collect logs
  conf/            emulator config files the runners use
  COPYING          the emulator's license, which covers glue/ and patches/
```

Logic never goes in `glue/`: if two emulators would need it, it belongs in `software/core`. The glue and patches take the emulator's license; the core stays MIT.

| Folder | Emulator | Pinned at |
| --- | --- | --- |
| `dosbox-x` | [DOSBox-X](https://github.com/joncampbell123/dosbox-x) | `05b0cfa` (master, 2026-12) |
