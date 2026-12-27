# picogus_mode.ps1: switch a PicoGUS to another mode while the PC runs, without a
# power-off (2026-12-26; the modes besides GUS and Sound Blaster 2026-12-27).
#
#   .\picogus_mode.ps1 sb          # Sound Blaster
#   .\picogus_mode.ps1 gus         # Gravis Ultrasound
#   .\picogus_mode.ps1 psg         # Tandy 3-voice and CMS/Game Blaster
#   .\picogus_mode.ps1 usb         # CD-ROM drive and serial mouse
#   .\picogus_mode.ps1 adlib       # AdLib and serial mouse
#   .\picogus_mode.ps1 midi        # MPU-401 with its interrupt
#   .\picogus_mode.ps1 sb -DryRun  # print the steps, touch nothing
#
# Saves the mode in the card (pgus_set_sb_mode_safe.ps1), then resets the slot and
# the ISA bus (recover.ps1): the ISA reset restarts the PicoGUS, which starts in the
# saved mode.  That resets every card on this ISA8888, so close whatever uses one.
# The card's own reboot command (E2h) is not used: it would restart the card in the
# middle of a bus cycle.
# Elevated, DOSBox-X closed.  Needs driver 0.6 and an it8888ctl built on or after
# 2026-12-26 (docs\isa8888\testbed.md).
#
# Exit code: 0 the card runs in that mode, 1 not, 2 not run.

param(
    [Parameter(Mandatory = $true, Position = 0)][ValidateSet('gus', 'sb', 'adlib', 'midi', 'psg', 'usb')][string]$Mode,
    [string]$Slot = '',               # which ISA8888 when there are several
    [switch]$DryRun
)
$ErrorActionPreference = 'Stop'
$here  = Split-Path -Parent $MyInvocation.MyCommand.Path
$vdma  = Join-Path $here '..\drivers\windows\win10-kmdf\it8888vdma'
$tests = Join-Path $vdma 'tests'
$ctl   = Join-Path $vdma 'dist\Debug_x64\it8888ctl.exe'
$name  = @{ gus = 'GUS'; sb = 'Sound Blaster'; adlib = 'AdLib'; midi = 'MPU-401'; psg = 'Tandy/CMS'; usb = 'USB' }[$Mode]
$fwOf  = @{ gus = 'gus'; sb = 'sb'; adlib = 'adlib'; midi = 'mpu401'; psg = 'psg'; usb = 'usb' }
$t0    = Get-Date

function Quit([string]$why) { Write-Host $why; Write-Host 'NOT RUN'; exit 2 }
if (-not $DryRun) {
    if (-not (Test-Path $ctl)) { Quit "MISSING: $ctl" }
    $ctl = (Resolve-Path $ctl).Path
    $me = New-Object Security.Principal.WindowsPrincipal([Security.Principal.WindowsIdentity]::GetCurrent())
    if (-not $me.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) { Quit 'Run this in an elevated PowerShell (Run as administrator).' }
    if (Get-Process dosbox-x, it8888ctl -ErrorAction SilentlyContinue) { Quit 'Close DOSBox-X and it8888ctl first.' }
}
. (Join-Path $tests 'card_pick.ps1')

Write-Host "=== 1. save $name mode in the PicoGUS ==="
& (Join-Path $tests 'pgus_set_sb_mode_safe.ps1') -Mode $Mode -Slot $Slot -WhatIf:$DryRun
$code = $LASTEXITCODE
if ($code -eq 3) { Write-Host "RESULT: OK, the PicoGUS already runs in $name mode. Nothing was changed."; exit 0 }
if ($code -notin 0, 4) { Write-Host 'RESULT: FAIL, the mode was not changed (see above). The bus was not reset.'; exit 1 }

Write-Host ''
Write-Host '=== 2. reset the slot and the ISA bus, so that the card starts again ==='
& (Join-Path $here 'recover.ps1') -Slot $Slot -DryRun:$DryRun
$code = $LASTEXITCODE
if ($DryRun) { exit 0 }
if ($code -ne 0) { Write-Host "RESULT: FAIL, $name mode is saved, but the reset did not work (see above). The card starts in it after a power-off."; exit 1 }

Write-Host ''
Write-Host '=== 3. which mode does the card run in? ==='
$ErrorActionPreference = 'Continue'      # Windows PowerShell 5.1: stderr of a native program is no error here
$isa = Select-IsaCard $ctl $Slot
if (-not $isa.Ok) { Write-Host $isa.Why; Write-Host 'RESULT: FAIL, not known'; exit 1 }
$which = $(if ($isa.Slot) { $isa.Slot } else { "$($isa.Number)" })
Push-Location $env:TEMP                  # it8888ctl puts its logs in the current folder
try { $t = @(& $ctl "card=$which" setup 2>&1 | ForEach-Object { "$_" }); $code = $LASTEXITCODE } finally { Pop-Location }
$t | Where-Object { $_ -match '^(PicoGUS|Gravis|Sound Blaster|FITTED|CHANNELS|SETUP)' } | ForEach-Object { Write-Host "  $_" }
$fw = "$(@($t | Where-Object { $_ -match '^PicoGUS: picogus' }) | Select-Object -First 1)"
$now = "$(@($fwOf.Keys | Where-Object { $fw -match "picogus-$($fwOf[$_])" }) | Select-Object -First 1)"
$sec = [int]((Get-Date) - $t0).TotalSeconds
if ($code -eq 0 -and $now -eq $Mode) { Write-Host "RESULT: OK, the PicoGUS runs in $name mode now ($sec s)"; exit 0 }
if ($code -eq 0 -and $now) { Write-Host "RESULT: FAIL, the reset did not restart the PicoGUS. $name mode is saved: it starts after a power-off, or after 30 s of sleep and recover.ps1."; exit 1 }
Write-Host 'RESULT: FAIL, the PicoGUS does not answer. Save your work, shut down, power off at the wall for 30 s, and boot.'
exit 1
