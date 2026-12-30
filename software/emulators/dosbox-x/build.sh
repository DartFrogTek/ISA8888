#!/usr/bin/env bash
# Patch the pinned DOSBox-X submodule and copy the ISA8888 bridge into it.
# For MSYS2 / Git Bash / Linux.  Build afterwards the usual DOSBox-X way
# (./build-debug, or ./autogen.sh && ./configure && make).  On Windows,
# setup.ps1 also builds with Visual Studio.  Safe to run again.
set -euo pipefail
here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
repo="$(cd "$here/../../.." && pwd)"
dbx="$here/upstream"
hw="$dbx/src/hardware"
core="$repo/software/core"
drv="$repo/software/drivers/windows/win10-kmdf/it8888vdma/driver"

pin=05b0cfa68f9a95aacc0d462e96e3911cd597c98d
sub=software/emulators/dosbox-x/upstream
if git -C "$repo" config -f .gitmodules --get "submodule.$sub.path" >/dev/null 2>&1; then
  if [ -z "$(git -C "$repo" ls-files --stage -- "$sub")" ] && [ -f "$dbx/src/dosbox.cpp" ]; then
    # tree present, no index entry (after a reset): use the tree as it is
    head=$(git -C "$dbx" rev-parse HEAD 2>/dev/null || true)
    echo "upstream is not in git's index; using the tree as it is (HEAD $head)"
    [ "$head" = "$pin" ] || echo "WARNING: upstream HEAD is not the pin $pin"
    echo "to record it: git update-index --add --cacheinfo 160000,$pin,$sub"
  else
    git -C "$repo" submodule update --init "$sub"
  fi
else
  echo "adding the DOSBox-X submodule (first run)"
  git -C "$repo" submodule add https://github.com/joncampbell123/dosbox-x.git "$sub"
  git -C "$repo/$sub" checkout --quiet "$pin"
  git -C "$repo" add .gitmodules "$sub"
  echo "submodule added at $pin; commit .gitmodules and $sub"
fi

if grep -q ISA8888_Init "$dbx/src/gui/sdlmain.cpp"; then
  echo "hooks already applied"
else
  git -C "$dbx" apply --ignore-whitespace "$here/patches/dosbox-x-hooks.patch"
  echo "hooks applied"
fi
# card = fdc (2026-12-16): four more compile units, for trees patched before
if grep -q isa8888_fdc.cpp "$dbx/vs/dosbox-x.vcxproj"; then
  echo "fdc build entries already applied"
else
  git -C "$dbx" apply --ignore-whitespace "$here/patches/dosbox-x-fdc.patch"
  echo "fdc build entries applied"
fi
# core it8888_cfg.c as a compile unit (2026-12-20): the glue's window checks
if grep -q it8888_cfg.c "$dbx/vs/dosbox-x.vcxproj"; then
  echo "core build entries already applied"
else
  git -C "$dbx" apply --ignore-whitespace "$here/patches/dosbox-x-core.patch"
  echo "core build entries applied"
fi
# a PicoGUS and the floppy on one ISA8888 (2026-12-23): core isa8888_share.c
if grep -q isa8888_share.c "$dbx/vs/dosbox-x.vcxproj"; then
  echo "share build entries already applied"
else
  git -C "$dbx" apply --ignore-whitespace "$here/patches/dosbox-x-share.patch"
  echo "share build entries applied"
fi
# two sound cards on one ISA8888 (2026-12-26): core isa8888_pair.c
if grep -q isa8888_pair.c "$dbx/vs/dosbox-x.vcxproj"; then
  echo "pair build entries already applied"
else
  git -C "$dbx" apply --ignore-whitespace "$here/patches/dosbox-x-pair.patch"
  echo "pair build entries applied"
fi
# boot card = true (2026-12-24): one hook in the BIOS, to boot from a card
if grep -q ISA8888_BootCard "$dbx/src/ints/bios.cpp"; then
  echo "boot card hook already applied"
else
  git -C "$dbx" apply --ignore-whitespace "$here/patches/dosbox-x-bootcard.patch"
  echo "boot card hook applied"
fi
# a PicoMEM with DOSBox-X's own DOS (2026-12-24): its boot code comes back here
if grep -q ISA8888_LegacyBoot "$dbx/src/ints/bios.cpp"; then
  echo "legacy boot hook already applied"
else
  git -C "$dbx" apply --ignore-whitespace "$here/patches/dosbox-x-legacyboot.patch"
  echo "legacy boot hook applied"
fi
# the CD-ROM drive on a PicoGUS (2026-12-27): IMGMOUNT takes ISA8888-CD
if grep -q isa8888_cd.cpp "$dbx/vs/dosbox-x.vcxproj"; then
  echo "CD-ROM hooks already applied"
else
  git -C "$dbx" apply --ignore-whitespace "$here/patches/dosbox-x-cdrom.patch"
  echo "CD-ROM hooks applied"
fi
# the disk on a SCSI card (2026-12-27): ISASCSI.COM
if grep -q isa8888_scsi.cpp "$dbx/vs/dosbox-x.vcxproj"; then
  echo "SCSI build entries already applied"
else
  git -C "$dbx" apply --ignore-whitespace "$here/patches/dosbox-x-scsi.patch"
  echo "SCSI build entries applied"
fi
# the PicoGFX as a second monitor (2026-12-27): one hook after each picture
if grep -q isa8888_picogfx.cpp "$dbx/vs/dosbox-x.vcxproj"; then
  echo "screen hook already applied"
else
  git -C "$dbx" apply --ignore-whitespace "$here/patches/dosbox-x-screen.patch"
  echo "screen hook applied"
fi

cp "$here/glue/isa8888.cpp" "$here/glue/isa8888_fdc.cpp" "$here/glue/isa8888_cd.cpp" "$here/glue/isa8888_scsi.cpp" "$here/glue/isa8888_picogfx.cpp" "$hw/"
mkdir -p "$hw/picogfx"
cp "$here/glue/picogfx/pgfx_pack.h" "$here/glue/picogfx/pgfx_code.h" "$here/glue/picogfx/pgfx_protocol.h" "$hw/picogfx/"
cp "$core/cards/isa8888_bridge.c" "$core/cards/isa8888_bridge.h" "$core/cards/isa8888_gf1.h" "$hw/"
cp "$core/backends/win32/isa8888_backend_win32.c" "$core/backends/win32/isa8888_backend_win32.h" "$hw/"
cp "$core/backends/sim/isa8888_backend_sim.c" "$core/backends/sim/isa8888_backend_sim.h" "$core/backends/sim/isa8888_crt.h" "$hw/"
cp "$core/backends/sim/isa8888_vga_sim.c" "$core/backends/sim/isa8888_vga_sim.h" "$hw/"
cp "$core/backends/sim/isa8888_picomem_sim.c" "$core/backends/sim/isa8888_picomem_sim.h" "$hw/"
cp "$drv/public.h" "$hw/it8888_public.h"
# the floppy core keeps its folder layout (its includes are relative)
ic="$hw/isa8888core"
mkdir -p "$ic/cards" "$ic/fdc" "$ic/hw" "$ic/include/isa8888" "$ic/backends/sim"
cp "$core/cards/isa8888_floppy.c" "$core/cards/isa8888_floppy.h" "$core/cards/isa8888_bridge.h" "$ic/cards/"
cp "$core/cards/isa8888_share.c" "$core/cards/isa8888_share.h" "$core/cards/isa8888_pair.c" "$core/cards/isa8888_pair.h" "$core/cards/isa8888_mke.c" "$core/cards/isa8888_mke.h" "$core/cards/isa8888_scsi.c" "$core/cards/isa8888_scsi.h" "$core/cards/isa8888_ide.c" "$core/cards/isa8888_ide.h" "$core/cards/isa8888_ide_disk.c" "$core/cards/isa8888_ide_disk.h" "$core/cards/isa8888_fat16.h" "$core/cards/isa8888_irqline.h" "$core/cards/isa8888_irqwire.h" "$ic/cards/"
cp "$core/fdc/fdc.c" "$ic/fdc/"
cp "$core/include/isa8888/fdc.h" "$core/include/isa8888/types.h" "$core/include/isa8888/it8888_cfg.h" "$ic/include/isa8888/"
cp "$core/hw/it8888_cfg.c" "$ic/hw/"
cp "$core/backends/sim/isa8888_fdc_sim.c" "$core/backends/sim/isa8888_fdc_sim.h" "$core/backends/sim/isa8888_crt.h" "$core/backends/sim/isa8888_pair_sim.c" "$core/backends/sim/isa8888_pair_sim.h" "$ic/backends/sim/"
echo "copied bridge files into $hw"
