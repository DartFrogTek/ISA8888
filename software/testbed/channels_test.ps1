# channels_test.ps1: change the DMA channels a card may use while the driver
# runs, without a power-off (2026-12-23): it8888ctl channels.
#
#   1. read a floppy sector by DMA (channel 2)
#   2. take channel 2 away: a floppy read and a direct DMA start must both be
#      refused, before anything reaches the card
#   3. allow channel 2 again and read the same sector: same bytes as in 1
#
#   .\channels_test.ps1                # a few seconds
#   .\channels_test.ps1 -DryRun        # print the steps, touch nothing
#
# Needs a boot already set up for the floppy controller: by one_card.ps1,
# dev_gus_doom.ps1 with -FloppySlot, or dev_fdc_readid.ps1.  Any readable disk
# in the drive; nothing is written to it.  Elevated, DOSBox-X closed.
# The channels are put back as they were at the end, also after a failure, and
# the saved setting (channels ... save) is never changed.
# Logs: regress\runs\<time>-channels\.
#
# Exit code: 0 pass, 1 a test failed, 2 not run.

param(
    [ValidateSet('360k', '360k-250', '320k', '320k-250', '1200k')][string]$Geometry = '360k',
    [string]$Slot = '',               # which ISA8888 when there are several
    [switch]$DryRun
)
$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$vdma = Join-Path $here '..\drivers\windows\win10-kmdf\it8888vdma'
$ctl  = Join-Path $vdma 'dist\Debug_x64\it8888ctl.exe'
. (Join-Path (Join-Path $vdma 'tests') 'card_pick.ps1')

function Quit([string]$why) { Write-Host $why; Write-Host 'NOT RUN'; exit 2 }
$runDir = $null
if (-not $DryRun) {
    if (-not (Test-Path $ctl)) { Quit "MISSING: $ctl" }
    $ctl = (Resolve-Path $ctl).Path
    $me = New-Object Security.Principal.WindowsPrincipal([Security.Principal.WindowsIdentity]::GetCurrent())
    if (-not $me.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) { Quit 'Run this in an elevated PowerShell (Run as administrator).' }
    if (Get-Process dosbox-x, it8888ctl -ErrorAction SilentlyContinue) { Quit 'Close DOSBox-X and it8888ctl first.' }
    $isa = Select-IsaCard $ctl $Slot; if (-not $isa.Ok) { Quit $isa.Why }
    $no = Protect-IsaCard $ctl $isa; if ($no) { Quit $no }
    $ev = Get-WinEvent -FilterHashtable @{LogName='System'; ProviderName='Microsoft-Windows-Kernel-Boot'; Id=27} -MaxEvents 1 -ErrorAction SilentlyContinue
    if ($ev) { $boot = $ev.TimeCreated.ToString('o'); $bootType = [int]$ev.Properties[0].Value }
    else { $boot = (Get-CimInstance Win32_OperatingSystem).LastBootUpTime.ToString('o'); $bootType = -1 }
    if ($bootType -gt 0) { Quit 'This power-on was a Windows Fast Startup resume. Run  shutdown /s /t 0 , switch off at the wall for 30 s, and boot.' }
    $what = Get-IsaMark $isa $boot
    if (-not $what) { Quit 'The card is not set up in this boot. Run one_card.ps1 first (after a full power-off), then this.' }
    if ($what -ne 'fdc' -and $what -notlike 'fdc+gus*') { Quit "This boot was set up for '$what', without the floppy controller. One card setup per boot: shut down, power off at the wall for 30 s, boot, run one_card.ps1, then this." }
    $runDir = Join-Path $here ("regress\runs\{0}-channels" -f (Get-Date -Format 'yyyyMMdd-HHmmss'))
    $null = New-Item -ItemType Directory -Force $runDir
    $runDir = (Resolve-Path $runDir).Path
}
function Log([string]$s) {
    Write-Host $s
    if (-not $DryRun) { Add-Content -Path (Join-Path $runDir 'run.log') -Value $s -Encoding UTF8 }
}
function Ctl([string[]]$a) {
    $ErrorActionPreference = 'Continue'
    Log "> it8888ctl $($a -join ' ')"
    if ($DryRun) { return $null }
    $lines = New-Object System.Collections.Generic.List[string]
    Push-Location $runDir
    try {
        & $ctl @a 2>&1 | ForEach-Object {
            $s = $(if ($_ -is [System.Management.Automation.ErrorRecord]) { $_.Exception.Message } else { "$_" })
            $lines.Add($s); Log "    $s"
        }
        return [pscustomobject]@{ Exit = $LASTEXITCODE; Text = ($lines -join "`n") }
    } finally { Pop-Location }
}
$script:failed = 0
function Result([string]$test, [bool]$ok, [string]$detail) {
    if (-not $ok) { $script:failed++ }
    Log ('{0} {1,-24} {2}' -f $(if ($ok) { 'PASS ' } else { 'FAIL ' }), $test, $detail)
}
# The channel mask and the counters of the driver (no bus cycle).
function Get-Counters {
    $r = Ctl @('state')
    if ($DryRun) { return $null }
    $c = [ordered]@{ Exit = $r.Exit; Mask = -1; Refused = -1; Slow = -1; Stops = -1; Abandoned = -1 }
    if ($r.Text -match 'channel allow mask ([0-9A-Fa-f]{2}); refused: not owner \d+, channel (\d+)') { $c.Mask = [Convert]::ToInt32($Matches[1], 16); $c.Refused = [int]$Matches[2] }
    if ($r.Text -match 'abandoned=\w+ \([^)]*total (\d+)\)') { $c.Abandoned = [int]$Matches[1] }
    if ($r.Text -match 'slowest [^)]*\), slow (\d+)') { $c.Slow = [int]$Matches[1] }
    if ($r.Text -match 'stopped (\d+) times') { $c.Stops = [int]$Matches[1] }
    return $c
}
function Get-Sha([string]$name) {
    $f = Join-Path $runDir $name
    if (Test-Path $f) { return (Get-FileHash $f -Algorithm SHA256).Hash }
    return ''
}
$readA = @('fdc-read', '0', "geom=$Geometry", 'out=before.bin', 'log=read-before.log')
$readB = @('fdc-read', '0', "geom=$Geometry", 'out=refused.bin', 'log=read-refused.log')
$readC = @('fdc-read', '0', "geom=$Geometry", 'out=after.bin', 'log=read-after.log')
# channel 2, card to memory, 1 byte, unmask, no card setup: the driver checks
# the channel before it touches the card
$arm = @('ddma-arm', '2', '1', '0', '1', '0x280')

Log "=== DMA channels changed at runtime$(if ($DryRun) { ' (DRY RUN)' }) $(Get-Date -Format 'yyyy-MM-dd HH:mm:ss') ==="
if ($DryRun) {
    $null = Get-Counters
    foreach ($a in $readA, @('channels', '1'), @('state'), $readB, $arm, @('state'), @('channels', '1,2'), @('state'), $readC, @('state')) { $null = Ctl $a }
    Write-Host '(dry run: nothing was run; the last "channels" puts back what was allowed before)'; exit 0
}
if ($isa.Text) { Log $isa.Text }
$s0 = Get-Counters
if ($s0.Exit -ne 0 -or $s0.Mask -lt 0) { Log "The driver is not free or not clean (state exit $($s0.Exit)). Nothing was run."; Log 'NOT RUN'; exit 2 }
if (-not ($s0.Mask -band 4)) { Log ("DMA channel 2 is not allowed (mask {0:X2}). With a floppy controller fitted, run  it8888ctl channels 1,2  and then this again." -f $s0.Mask); Log 'NOT RUN'; exit 2 }
$full = '0x{0:X2}' -f $s0.Mask
$less = '0x{0:X2}' -f ($s0.Mask -band 0xFB)

$r = Ctl $readA
if ($r.Exit -ne 0) {
    Log "The first floppy read failed (exit $($r.Exit)), so there is nothing to compare with. Channels not changed. Is a readable $Geometry disk in the drive?"
    if ($r.Exit -eq 3) { Log 'Shut down and power off at the wall for 30 s before anything else.' }
    Log "logs: $runDir"; Log 'NOT RUN'; exit 2
}
$sha = Get-Sha 'before.bin'
$changed = $false
$unsafe = $false       # DMA started that should have been refused: no more card access
try {
    $r = Ctl @('channels', $less)
    $s1 = Get-Counters
    $changed = ($s1.Mask -ne $s0.Mask)
    $off = ($r.Exit -eq 0 -and $s1.Mask -ge 0 -and -not ($s1.Mask -band 4))
    Result 'channel 2 off' $off ("mask {0:X2} -> {1:X2}" -f $s0.Mask, $s1.Mask)
    # only while the driver says that channel 2 is off
    if ($off) {
        $r = Ctl $readB
        Result 'floppy read refused' ($r.Exit -ne 0 -and $r.Text -match 'refusing: channel 2 is not in' -and -not (Get-Sha 'refused.bin')) "exit $($r.Exit)"
        $r = Ctl $arm
        $s2 = Get-Counters
        $unsafe = ($r.Exit -eq 0)
        Result 'DMA start refused' ($r.Exit -ne 0 -and $s2.Refused -eq $s1.Refused + 1) "exit $($r.Exit), refusals $($s1.Refused) -> $($s2.Refused)"
        if ($unsafe) { $null = Ctl @('ddma-finish') }
    }
} finally {
    if ($changed) { $null = Ctl @('channels', $full) }
}
$s3 = Get-Counters
Result 'channel 2 on again' ($s3.Mask -eq $s0.Mask) ("mask {0:X2}" -f $s3.Mask)
if ($unsafe) { Log 'A DMA start that should have been refused went through. Shut down and power off at the wall for 30 s.' }
elseif ($s3.Exit -eq 0 -and $s3.Mask -eq $s0.Mask) {
    $r = Ctl $readC
    $same = ($r.Exit -eq 0 -and $sha -and (Get-Sha 'after.bin') -eq $sha)
    Result 'floppy read works again' $same $(if ($same) { 'same bytes as before' } else { "exit $($r.Exit), not the same bytes as before" })
    if ($r.Exit -eq 3) { Log 'Shut down and power off at the wall for 30 s before anything else.' }
}
$s4 = Get-Counters
$d = @()
if ($s4.Exit -ne 0) { $d += "state exit $($s4.Exit)" }
foreach ($k in 'Slow', 'Stops', 'Abandoned') { if ($s4[$k] -lt 0 -or $s0[$k] -lt 0) { $d += "$k unreadable" } elseif ($s4[$k] -ne $s0[$k]) { $d += "$k $($s4[$k] - $s0[$k])" } }
Result 'driver counters' ($d.Count -eq 0) $(if ($d.Count) { $d -join ', ' } else { 'no slow access, no stop, no abandoned DMA' })
Log "logs: $runDir"
if ($script:failed) { Log "RESULT: FAIL ($script:failed)"; exit 1 }
Log 'RESULT: PASS'
exit 0
