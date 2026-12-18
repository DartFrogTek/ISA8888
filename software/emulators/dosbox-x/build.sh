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
  git -C "$repo" submodule update --init "$sub"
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

cp "$here/glue/isa8888.cpp" "$here/glue/isa8888_fdc.cpp" "$hw/"
cp "$core/cards/isa8888_bridge.c" "$core/cards/isa8888_bridge.h" "$hw/"
cp "$core/backends/win32/isa8888_backend_win32.c" "$core/backends/win32/isa8888_backend_win32.h" "$hw/"
cp "$core/backends/sim/isa8888_backend_sim.c" "$core/backends/sim/isa8888_backend_sim.h" "$hw/"
cp "$drv/public.h" "$hw/it8888_public.h"
# the floppy core keeps its folder layout (its includes are relative)
ic="$hw/isa8888core"
mkdir -p "$ic/cards" "$ic/fdc" "$ic/include/isa8888" "$ic/backends/sim"
cp "$core/cards/isa8888_floppy.c" "$core/cards/isa8888_floppy.h" "$core/cards/isa8888_bridge.h" "$ic/cards/"
cp "$core/fdc/fdc.c" "$ic/fdc/"
cp "$core/include/isa8888/fdc.h" "$core/include/isa8888/types.h" "$ic/include/isa8888/"
cp "$core/backends/sim/isa8888_fdc_sim.c" "$core/backends/sim/isa8888_fdc_sim.h" "$ic/backends/sim/"
echo "copied bridge files into $hw"
