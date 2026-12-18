# asm1083_status_probe.ps1 (2026-12-17)
#
# What do the ASM1083 and the root port above it record when the IT8888 stops
# answering?  See docs/isa8888/asm1083.md, "The config freeze and the config lock".
#
# Run from a power-off, with nothing else run in this boot:
#   cd software\drivers\windows\win10-kmdf\it8888vdma
#   .\tests\asm1083_status_probe.ps1
#
# Steps:
#   1  config lock off, init, bridge-open, SB window (58h = E4008220)
#   2  dump the ASM1083 and the root port            (clean state)
#   3  one card read (822A)
#   4  dump both again                               (after card I/O, before any config cycle)
#   5  alive: ONE config read of the IT8888.  Expected: FFFFFFFF after about 45 ms.
#   6  dump the root port only                       (what the timed-out cycle left behind)
#   7  hot reset of the link from the root port, dump the root port, dump the ASM1083
#   8  ASM1083 bus numbers back, bridge-open, alive  (so that Windows can shut down)
#
# Every line is written to asm1083-status-<time>.log and flushed to disk before
# the next step, so after a freeze the log's last line is the step that hung.
# Step 5 can freeze the PC.  Step 6 reads bus 0 only.  The ASM1083 dump in step 7
# is the first cycle down the link after the timed-out read and can freeze the PC.

param(
    [string]$Ctl = (Join-Path $PSScriptRoot '..\dist\Debug_x64\it8888ctl.exe'),
    [int]$AsmBus = 2, [int]$AsmDev = 0, [int]$AsmFn = 0,
    [int]$RpBus = 0, [int]$RpDev = 28, [int]$RpFn = 1,
    [int]$ItBus = 3, [int]$ItDev = 1, [int]$ItFn = 0
)

$ErrorActionPreference = 'Continue'
if (-not (Test-Path $Ctl)) { Write-Host "it8888ctl.exe not found at $Ctl"; exit 1 }
$log = Join-Path (Get-Location) ("asm1083-status-{0}.log" -f (Get-Date -Format 'yyyyMMdd-HHmmss'))

function Say([string]$s) {
    $line = "{0}  {1}" -f (Get-Date -Format 'HH:mm:ss.fff'), $s
    $fs = [System.IO.File]::Open($log, [System.IO.FileMode]::Append, [System.IO.FileAccess]::Write, [System.IO.FileShare]::Read)
    try {
        $b = [System.Text.Encoding]::UTF8.GetBytes($line + "`r`n")
        $fs.Write($b, 0, $b.Length)
        $fs.Flush($true)
    } finally { $fs.Close() }
    Write-Host $line
}

function Run([string]$what, [string[]]$a) {
    Say (">>> {0}: it8888ctl {1}" -f $what, ($a -join ' '))
    $out = & $Ctl @a 2>&1
    $code = $LASTEXITCODE
    foreach ($l in $out) { Say ("    " + [string]$l) }
    Say ("<<< exit {0}" -f $code)
    return $code
}

function Dumps([string]$tag) {
    [void](Run "$tag ASM1083 dump" @('pci-dumpcfg', "$AsmBus", "$AsmDev", "$AsmFn"))
    [void](Run "$tag root port dump" @('pci-dumpcfg', "$RpBus", "$RpDev", "$RpFn"))
}

Say "asm1083_status_probe: log $log"
[void](Run 'safety before' @('safety'))
[void](Run 'config lock off' @('safety', 'cfglock=off'))
[void](Run 'init' @('init'))
[void](Run 'bridge-open' @('bridge-open'))
[void](Run 'SB window' @('pci-cfgwrite', "$ItBus", "$ItDev", "$ItFn", '0x58', '4', '0xe4008220'))
Dumps 'A (clean)'
[void](Run 'card read' @('in', '0x822A', '1'))
Dumps 'B (after card I/O)'
Say 'next: alive = ONE config read of the IT8888 (can freeze the PC)'
[void](Run 'alive' @('alive'))
# Second version (after the run of 06:40): the ASM1083's own config space hung
# the PC after the timed-out read.  So from here on, the root port first (bus 0,
# no cycle goes down the link), then a hot reset of the link from the root port,
# and only then the ASM1083.
[void](Run 'C root port dump (after the config read)' @('pci-dumpcfg', "$RpBus", "$RpDev", "$RpFn"))
Start-Sleep -Seconds 2
Say 'still running 2 s after the timed-out read'
Say 'next: hot reset of the link from the root port (3Eh bit 6 on, then off)'
[void](Run 'root port reset on' @('pci-cfgwrite', "$RpBus", "$RpDev", "$RpFn", '0x3e', '2', '0x0040'))
Start-Sleep -Milliseconds 100
[void](Run 'root port reset off' @('pci-cfgwrite', "$RpBus", "$RpDev", "$RpFn", '0x3e', '2', '0x0000'))
Start-Sleep -Seconds 1
[void](Run 'C2 root port dump (after the hot reset)' @('pci-dumpcfg', "$RpBus", "$RpDev", "$RpFn"))
Say 'next: first cycle down the link since the timed-out read (can freeze the PC)'
[void](Run 'C2 ASM1083 dump (after the hot reset)' @('pci-dumpcfg', "$AsmBus", "$AsmDev", "$AsmFn"))
Say 'next: give the ASM1083 its bus numbers back, then bridge-open'
[void](Run 'ASM1083 bus numbers' @('pci-cfgwrite', "$AsmBus", "$AsmDev", "$AsmFn", '0x18', '4', '0x20030302'))
[void](Run 'bridge-open' @('bridge-open'))
[void](Run 'alive after reset' @('alive'))
Dumps 'D (after the bus reset)'
[void](Run 'config lock auto' @('safety', 'cfglock=auto'))
Say 'done. Windows can be shut down normally now.'
