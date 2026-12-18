# asm1083_reset_probe.ps1 (2026-12-17)
#
# Follow-up to asm1083_status_probe.ps1.  That run showed: after the timed-out
# config read the ASM1083 stops answering, a hot reset of the link from the root
# port (0:28.1 3Eh bit 6) brings the ASM1083 back, but the IT8888 behind it still
# does not answer.  See docs/isa8888/asm1083.md.
#
# Run from a power-off, with nothing else run in this boot:
#   cd software\drivers\windows\win10-kmdf\it8888vdma
#   .\tests\asm1083_reset_probe.ps1
#
# Part 1 (no card I/O yet): does a hot reset reach the IT8888?
#   lock off, init, bridge-open, 58h = E4008220
#   hot reset, ASM1083 bus numbers back, bridge-open, alive, read 58h
#   58h = 00000000 means the hot reset also reset the IT8888; E4008220 means it did not.
# Part 2: card read, then hot reset with NO config read in between, then alive.
#   Can freeze the PC at that alive.
# Part 3 (only if part 2's alive timed out): hot reset again, then a bus reset
#   behind the ASM1083 (2:0.0 3Eh bit 6), then alive.
#
# Every line is flushed to asm1083-reset-<time>.log before the next step.

param(
    [string]$Ctl = (Join-Path $PSScriptRoot '..\dist\Debug_x64\it8888ctl.exe'),
    [int]$AsmBus = 2, [int]$AsmDev = 0, [int]$AsmFn = 0,
    [int]$RpBus = 0, [int]$RpDev = 28, [int]$RpFn = 1,
    [int]$ItBus = 3, [int]$ItDev = 1, [int]$ItFn = 0
)

$ErrorActionPreference = 'Continue'
if (-not (Test-Path $Ctl)) { Write-Host "it8888ctl.exe not found at $Ctl"; exit 1 }
$log = Join-Path (Get-Location) ("asm1083-reset-{0}.log" -f (Get-Date -Format 'yyyyMMdd-HHmmss'))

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

function HotReset([string]$tag) {
    Say "next: $tag hot reset of the link from the root port, then ASM1083 bus numbers and bridge-open"
    [void](Run "$tag root port reset on" @('pci-cfgwrite', "$RpBus", "$RpDev", "$RpFn", '0x3e', '2', '0x0040'))
    Start-Sleep -Milliseconds 100
    [void](Run "$tag root port reset off" @('pci-cfgwrite', "$RpBus", "$RpDev", "$RpFn", '0x3e', '2', '0x0000'))
    Start-Sleep -Seconds 1
    [void](Run "$tag ASM1083 id" @('pci-cfgread', "$AsmBus", "$AsmDev", "$AsmFn", '0x00', '4'))
    [void](Run "$tag ASM1083 bus numbers" @('pci-cfgwrite', "$AsmBus", "$AsmDev", "$AsmFn", '0x18', '4', '0x20030302'))
    [void](Run "$tag bridge-open" @('bridge-open'))
}

Say "asm1083_reset_probe: log $log"
[void](Run 'config lock off' @('safety', 'cfglock=off'))
[void](Run 'init' @('init'))
[void](Run 'bridge-open' @('bridge-open'))
[void](Run 'SB window' @('pci-cfgwrite', "$ItBus", "$ItDev", "$ItFn", '0x58', '4', '0xe4008220'))

Say '=== part 1: hot reset with no card I/O ==='
HotReset 'P1'
$c = Run 'P1 alive' @('alive')
if ($c -ne 0) {
    Say 'part 1: the IT8888 does not answer after a hot reset even without card I/O. Stopping here.'
    HotReset 'P1 end'
    Say 'stopped after part 1. Shut down normally if Windows lets you.'
    exit 2
}
[void](Run 'P1 IT8888 58h (00000000 = it was reset, e4008220 = it was not)' @('pci-cfgread', "$ItBus", "$ItDev", "$ItFn", '0x58', '4'))
[void](Run 'P1 IT8888 50h' @('pci-cfgread', "$ItBus", "$ItDev", "$ItFn", '0x50', '4'))

Say '=== part 2: card read, hot reset, alive ==='
[void](Run 'init' @('init'))
[void](Run 'SB window' @('pci-cfgwrite', "$ItBus", "$ItDev", "$ItFn", '0x58', '4', '0xe4008220'))
[void](Run 'card read' @('in', '0x822A', '1'))
HotReset 'P2'
Say 'next: alive after card read + hot reset (can freeze the PC)'
$c = Run 'P2 alive' @('alive')
if ($c -eq 0) {
    [void](Run 'P2 IT8888 58h' @('pci-cfgread', "$ItBus", "$ItDev", "$ItFn", '0x58', '4'))
    Say 'part 2: the IT8888 answers after card read + hot reset.'
} else {
    Say '=== part 3: hot reset again, bus reset behind the ASM1083, alive ==='
    HotReset 'P3'
    [void](Run 'P3 ASM1083 bus reset on' @('pci-cfgwrite', "$AsmBus", "$AsmDev", "$AsmFn", '0x3e', '2', '0x0040'))
    Start-Sleep -Milliseconds 100
    [void](Run 'P3 ASM1083 bus reset off' @('pci-cfgwrite', "$AsmBus", "$AsmDev", "$AsmFn", '0x3e', '2', '0x0000'))
    Start-Sleep -Seconds 1
    Say 'next: alive after hot reset + bus reset (can freeze the PC)'
    $c = Run 'P3 alive' @('alive')
    if ($c -ne 0) { HotReset 'P3 end' }
}
[void](Run 'init' @('init'))
[void](Run 'config lock auto' @('safety', 'cfglock=auto'))
Say 'done.'
