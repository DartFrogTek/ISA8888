# memory_check.ps1: a card with memory answers at its ports, but its memory reads FF. Why? (2026-12-30)
#
# Run it after `it8888ctl setup low` (or `setup`) in the same boot, elevated, DOSBox-X closed.
#   1. asks a PicoMEM through its ports what it has at D0000-DBFFF
#   2. looks whether a memory read is taken by anyone behind the last bridge
#   3. times the reads: about as long as a port read (3.2 us) means that they reach the slot
#   4. changes the PicoMEM's test byte (D4001) by memory and by its ports, to tell a lost read
#      from a lost write, and puts it back
# Else written: the PicoMEM's command ports, and one status bit of the bridge above the IT8888, to clear it.
param([string]$Slot = '')
$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$ctl = Join-Path $here '..\drivers\windows\win10-kmdf\it8888vdma\dist\Debug_x64\it8888ctl.exe'
if (-not (Test-Path $ctl)) { Write-Host "MISSING: $ctl"; exit 2 }
$ctl = (Resolve-Path $ctl).Path
if ($Slot) { $env:IT8888_CARD = $Slot }

$tmpDir = [IO.Path]::GetTempPath()
function Ctl([string[]]$a, [switch]$MayFail) {
    $old = $ErrorActionPreference; $ErrorActionPreference = 'Continue'
    Push-Location $tmpDir                    # its log files go there
    try { $t = (& $ctl @a 2>&1 | ForEach-Object { "$_" }) -join "`n" } finally { Pop-Location; $ErrorActionPreference = $old }
    if ($LASTEXITCODE -ne 0 -and -not $MayFail) { Write-Host "> it8888ctl $($a -join ' ')`n$t"; throw "it8888ctl failed (exit $LASTEXITCODE)" }
    $t
}
function PortIn([int]$p) {
    if ((Ctl @('in', ('0x{0:X}' -f $p), '1')) -notmatch '=0x([0-9a-f]+)') { throw 'no value from a port read' }
    [Convert]::ToInt32($Matches[1], 16)
}
# The PicoMEM keeps one byte for tests at D4001.  Its command 0Bh puts $v there from inside
# and gives back what was there: a second way to that byte, without the memory signals.
function Swap([int]$v) {
    PortOut 0x86A1 $v; $null = PortIn 0x86A1
    PortOut 0x86A0 0x0B
    $n = 0
    do { $s = PortIn 0x86A0; $n++ } while ($s -eq 1 -and $n -lt 20)
    if ($s -ne 0) { throw ('the PicoMEM did not finish command 0B (status {0:X2})' -f $s) }
    PortIn 0x86A1
}
function PortOut([int]$p, [int]$v) { $null = Ctl @('out', ('0x{0:X}' -f $p), '1', "$v") }
function CfgRead($n, [int]$off) {
    if ((Ctl @('pci-cfgread', $n[0], $n[1], $n[2], "$off", '2')) -notmatch 'value=0x([0-9a-f]+)') { throw 'no value from a config read' }
    [Convert]::ToInt32($Matches[1], 16)
}

$scan = Ctl @('mem-scan')
Write-Host $scan
$m = [regex]::Matches($scan, '(?m)^([0-9A-F]{5})-([0-9A-F]{5})\s')
$first = [Convert]::ToInt32($m[0].Groups[1].Value, 16)
$last = [Convert]::ToInt32($m[$m.Count - 1].Groups[2].Value, 16)
$from = [Math]::Max($first, 0xD4000); $to = [Math]::Min($last, 0xDFFFF)

Write-Host "`n1. The PicoMEM's own answer"
$b = 0x86A0                                  # 2A0h as the setup opens it
$ready = $false
$x = PortIn ($b + 3); $y = PortIn ($b + 3)
if ($y -ne (($x + 1) -band 0xFF)) { Write-Host '   no PicoMEM answers at 2A0h' }
else {
    $st = PortIn $b
    Write-Host ('   status {0:X2} (00 = ready, 04 = still starting)' -f $st)
    if ($st -eq 0) {
        $ready = $true
        foreach ($k in 0x34..0x36) {
            PortOut ($b + 1) $k; $null = PortIn ($b + 1)
            PortOut $b 5                     # what is at this 16 KB block?
            $n = 0
            do { $st = PortIn $b; $n++ } while ($st -eq 1 -and $n -lt 20)
            $t = PortIn ($b + 2)
            $what = switch ($t) { 0 { 'nothing' } 2 { 'its RAM' } 8 { 'its BIOS' } default { 'something else' } }
            Write-Host ('   {0:X5}: type {1:X2} = {2} (status {3:X2})' -f ($k * 0x4000), $t, $what, $st)
        }
    }
}

Write-Host "`n2. Does anyone behind the bridge take a memory read?"
$nodes = @([regex]::Matches((Ctl @('bridge-path')), '\[\d+\] (\d+):(\d+)\.(\d+)') | ForEach-Object { , @($_.Groups[1].Value, $_.Groups[2].Value, $_.Groups[3].Value) })
$bus = $nodes[$nodes.Count - 1]
$null = Ctl @('pci-cfgwrite', $bus[0], $bus[1], $bus[2], '0x1E', '2', '0x2000')
$s0 = CfgRead $bus 0x1E
$tmp = Join-Path $tmpDir 'isa8888-memory-check.bin'
$null = Ctl @('mem-read', ('0x{0:X5}' -f $from), ('0x{0:X5}' -f $to), "out=$tmp")
$s1 = CfgRead $bus 0x1E
Write-Host ('   bridge {0}:{1}.{2} secondary status: {3:X4} cleared, {4:X4} after the reads' -f $bus[0], $bus[1], $bus[2], $s0, $s1)
if ($s0 -band 0x2000) { Write-Host '   the bit did not clear, so this says nothing' }
elseif ($s1 -band 0x2000) { Write-Host '   NOBODY took them (master abort): the IT8888 does not answer to these addresses' }
else { Write-Host '   no master abort: the IT8888 took them, or they never came this far (see 3)' }

Write-Host "`n3. Time for each read"
$one = @(1..5 | ForEach-Object { (Measure-Command { $null = Ctl @('mem-read', ('0x{0:X5}' -f $from), ('0x{0:X5}' -f $from), "out=$tmp") }).TotalMilliseconds } | Sort-Object)[2]
$all = @(1..5 | ForEach-Object { (Measure-Command { $null = Ctl @('mem-read', ('0x{0:X5}' -f $from), ('0x{0:X5}' -f $to), "out=$tmp") }).TotalMilliseconds } | Sort-Object)[2]
Write-Host ('   {0} bytes: {1:N0} ms, one byte: {2:N0} ms, so {3:N2} microseconds for each read' -f ($to - $from + 1), $all, $one, (($all - $one) * 1000 / ($to - $from)))
Remove-Item -LiteralPath $tmp -ErrorAction SilentlyContinue
if ($ready -and $from -le 0xD4001) {
    Write-Host "`n4. One byte of the PicoMEM's RAM (D4001), by memory and by its ports"
    if ((Ctl @('mem-write') -MayFail) -notmatch 'mem-write <address>') { Write-Host '   this it8888ctl.exe has no mem-write: build the tool again' }
    else {
        $keep = Swap 0x5A
        $r = 0; $w = 0; $seen = @()
        foreach ($v in 0xA5, 0x3C, 0xC3) {
            if ((Ctl @('mem-read', '0xD4001', '0xD4001')) -notmatch 'D4001: ([0-9A-F]{2})') { throw 'no byte from mem-read' }
            $got = [Convert]::ToInt32($Matches[1], 16)
            $null = Ctl @('mem-write', '0xD4001', "$v")
            $now = Swap 0x5A
            if ($got -eq 0x5A) { $r++ }
            if ($now -eq $v) { $w++ }
            $seen += ('read {0:X2} (5A is right), wrote {1:X2} and the card has {2:X2}' -f $got, $v, $now)
        }
        $null = Swap $keep
        $seen | ForEach-Object { Write-Host "   $_" }
        Write-Host "   memory reads right: $r of 3, memory writes that arrived: $w of 3"
        if ($w -eq 3 -and $r -eq 0) { Write-Host '   writes arrive and reads do not: the address lines are good, look at SMEMR# (slot pin B12)' }
        elseif ($w -eq 0 -and $r -eq 0) { Write-Host '   neither arrives: look at SMEMR# and SMEMW# (B12, B11), then the address pins A12-A15' }
    }
}
Write-Host "`nDONE: please paste all of this"
