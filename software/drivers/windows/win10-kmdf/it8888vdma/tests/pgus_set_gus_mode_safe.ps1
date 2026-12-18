# pgus_set_gus_mode_safe.ps1: replaced (2026-12-15).
#
# The old version of this script ran init-free bridge-iowin, the PicoGUS reads
# and the save with no boot check.  Run on a boot that had already been set up
# (dev_gus_doom.ps1 had run init + bridge-iowin), it froze the PC on
# 2026-12-15 00:47, the same way a second setup in one boot did on 2026-12-11.
#
# The safe way back to GUS mode is pgus_set_sb_mode_safe.ps1 -BackToGus: once
# per boot, timed read-only check first, logged before every step.  This file
# only forwards to it.
#
#   .\pgus_set_gus_mode_safe.ps1 -CheckOnly     (fresh boot: window setup + read-only check)
#   .\pgus_set_gus_mode_safe.ps1 -WriteOnly     (same boot: boot mode GUS + save)
param([switch]$CheckOnly, [switch]$WriteOnly, [switch]$WhatIf)
$fwd = @{ BackToGus = $true }
if ($CheckOnly) { $fwd.CheckOnly = $true }
if ($WriteOnly) { $fwd.WriteOnly = $true }
if ($WhatIf)    { $fwd.WhatIf = $true }
& (Join-Path $PSScriptRoot "pgus_set_sb_mode_safe.ps1") @fwd
exit $LASTEXITCODE
