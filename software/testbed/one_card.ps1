# one_card.ps1: a floppy controller and a PicoGUS on ONE ISA8888 (2026-12-23).
#
# For an ISA8888 that carries more than one card, for example through a
# backplane.  Reads the whole disk (DMA channel 2) and uses the PicoGUS (GUS
# mode, channel 1) at the same time (it8888ctl fdc-gus-image):
#   - after every track side, a DMA upload to the PicoGUS, every byte read back
#   - from a quarter of the disk on, PicoGUS port accesses while a track comes
#     in: every 50 ms, then 10 ms, then 3 ms
# The two DMA channels are never armed together.  The disk image must be the
# known-good one that regress.ps1 -Card fdc -Accept saved.
#
#   .\one_card.ps1 -Disk dos33                  # the whole test, about a minute
#   .\one_card.ps1 -Disk dos33 -Pace 0,0,0,0    # uploads only, nothing while a track comes in
#   .\one_card.ps1 -DryRun                      # print the steps, touch nothing
#
# Needs a boot after a full power-off: it does its own card setup, with a window
# for each card (cfg60 PicoGUS, cfg64 floppy controller).  A boot already set up
# by another script is refused.  A second run in the same boot skips the setup.
# Both channels must be allowed: it8888ctl channels 1,2 save
# Elevated, DOSBox-X closed.  Logs: regress\runs\<time>-one\.
#
# Exit code: 0 pass, 1 a test failed, 2 not run.

param(
    [string]$Disk = 'default',        # the disk's name, as given to regress.ps1
    [ValidateSet('360k', '360k-250', '320k', '320k-250', '1200k')][string]$Geometry = '360k',
    [string]$Slot = '',               # which ISA8888 when there are several
    [ValidateCount(4, 4)][ValidateRange(0, 1000)][int[]]$Pace = @(0, 50, 10, 3),   # ms between PicoGUS accesses, for each quarter of the disk; 0 = none
    [switch]$DryRun
)
$ErrorActionPreference = 'Stop'
$here  = Split-Path -Parent $MyInvocation.MyCommand.Path
$vdma  = Join-Path $here '..\drivers\windows\win10-kmdf\it8888vdma'
$ctl   = Join-Path $vdma 'dist\Debug_x64\it8888ctl.exe'
$goodFile = Join-Path $here "regress\known-good\$([Environment]::MachineName).json"
. (Join-Path (Join-Path $vdma 'tests') 'card_pick.ps1')

function Quit([string]$why) { Write-Host $why; Write-Host 'NOT RUN'; exit 2 }
$runDir = $null
$fresh = $true
if (-not $DryRun) {
    if (-not (Test-Path $ctl)) { Quit "MISSING: $ctl" }
    $ctl = (Resolve-Path $ctl).Path
    if (-not (Select-String -Path $ctl -SimpleMatch -Quiet 'fdc-gus-image')) { Quit "This it8888ctl.exe has no fdc-gus-image yet. Build it: $vdma\build_all.bat (the installed driver stays as it is)." }
    $me = New-Object Security.Principal.WindowsPrincipal([Security.Principal.WindowsIdentity]::GetCurrent())
    if (-not $me.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) { Quit 'Run this in an elevated PowerShell (Run as administrator).' }
    if (Get-Process dosbox-x, it8888ctl -ErrorAction SilentlyContinue) { Quit 'Close DOSBox-X and it8888ctl first.' }
    $good = $null
    if (Test-Path $goodFile) { $good = (Get-Content $goodFile -Raw | ConvertFrom-Json)."image.$Disk.$Geometry" }
    if (-not $good) { Quit "No known-good image of disk '$Disk' ($Geometry): run regress.ps1 -Card fdc -Disk $Disk -Accept first (its own boot)." }
    $isa = Select-IsaCard $ctl $Slot; if (-not $isa.Ok) { Quit $isa.Why }
    $no = Protect-IsaCard $ctl $isa; if ($no) { Quit $no }
    # power-on identity and the once-per-boot marker, as in regress.ps1
    $ev = Get-WinEvent -FilterHashtable @{LogName='System'; ProviderName='Microsoft-Windows-Kernel-Boot'; Id=27} -MaxEvents 1 -ErrorAction SilentlyContinue
    if ($ev) { $boot = $ev.TimeCreated.ToString('o'); $bootType = [int]$ev.Properties[0].Value }
    else { $boot = (Get-CimInstance Win32_OperatingSystem).LastBootUpTime.ToString('o'); $bootType = -1 }
    if ($bootType -gt 0) { Quit 'This power-on was a Windows Fast Startup resume. Run  shutdown /s /t 0 , switch off at the wall for 30 s, and boot.' }
    $what = Get-IsaMark $isa $boot
    if ($what -and $what -notlike 'fdc+gus*') { Quit "This boot was already set up for '$what'. One card setup per boot: shut down, power off at the wall for 30 s, boot, then run this first." }
    $fresh = -not $what
    $runDir = Join-Path $here ("regress\runs\{0}-one" -f (Get-Date -Format 'yyyyMMdd-HHmmss'))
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
    Log ('{0} {1,-22} {2}' -f $(if ($ok) { 'PASS ' } else { 'FAIL ' }), $test, $detail)
}
# A setup step that failed: nothing more reaches the cards.
function Step([string[]]$a) {
    $r = Ctl $a
    if ($DryRun -or $r.Exit -eq 0) { return $r }
    Log "$($a[0]) failed (exit $($r.Exit)). Nothing more is sent to the cards."
    if ($r.Exit -ne 4) { Log 'Shut down and power off at the wall for 30 s before anything else.' }
    Log "logs: $runDir"; Log 'NOT RUN'; exit 2
}
# Slow accesses, stops, refusals and abandoned DMA so far (no bus cycle).
function Get-Counters {
    $r = Ctl @('state')
    if ($DryRun) { return $null }
    $c = [ordered]@{ Exit = $r.Exit; Mask = -1; Slow = -1; Stops = -1; Refused = -1; Abandoned = -1 }
    if ($r.Text -match 'channel allow mask ([0-9A-Fa-f]{2}); refused: not owner (\d+), channel (\d+), DMA free while armed (\d+)') {
        $c.Mask = [Convert]::ToInt32($Matches[1], 16); $c.Refused = [int]$Matches[2] + [int]$Matches[3] + [int]$Matches[4]
    }
    if ($r.Text -match 'abandoned=\w+ \([^)]*total (\d+)\)') { $c.Abandoned = [int]$Matches[1] }
    if ($r.Text -match 'slowest [^)]*\), slow (\d+)') { $c.Slow = [int]$Matches[1] }
    if ($r.Text -match 'stopped (\d+) times') { $c.Stops = [int]$Matches[1] }
    return $c
}

Log "=== floppy and PicoGUS on one ISA8888$(if ($DryRun) { ' (DRY RUN)' }) $(Get-Date -Format 'yyyy-MM-dd HH:mm:ss') ==="
if (-not $DryRun -and $isa.Text) { Log $isa.Text }
$s0 = Get-Counters
if (-not $DryRun) {
    if ($s0.Exit -ne 0) { Log "The driver is not free or not clean (state exit $($s0.Exit)). Nothing was run."; Log 'NOT RUN'; exit 2 }
    if (($s0.Mask -band 6) -ne 6) { Log ("DMA channels 1 and 2 are not both allowed (mask {0:X2}). Run  it8888ctl channels 1,2 save  and then this again." -f $s0.Mask); Log 'NOT RUN'; exit 2 }
}

# ---- card setup, once per boot: the steps of dev_fdc_readid.ps1 and
# dev_gus_doom.ps1 with a window for each card ----
if ($fresh) {
    $null = Step @('alive')
    $null = Step @('init')
    if (-not $DryRun) { Set-IsaMark $isa $boot 'fdc+gus' }      # at once: a second init in one boot froze the PC
    $null = Step @('bridge-open')
    $null = Step @('window', '0x5C', '0x8340', '8')             # PicoGUS 340h-347h
    $null = Step @('window', '0x60', '0x8240', '16')            # PicoGUS 240h-24Fh
    $null = Step @('window', '0x64', '0x87F0', '8')             # floppy controller 3F0h-3F7h
    $null = Ctl @('aspm', 'off')                                # as in the other setups: a failure here does not end the run
    $null = Step @('dma-alloc-low', '65536')
} else { Log 'Card setup already ran this boot, skipping it.' }

# ---- the test ----
$r = Ctl @('fdc-gus-image', 'out=both.img', "geom=$Geometry", "pace=$($Pace -join ',')")
if ($DryRun) { $null = Get-Counters; Write-Host '(dry run: nothing was run)'; exit 0 }
Log ''
if ($r.Text -match 'RESULT: NOT RUN|refusing:') { Log 'The test did not start (reason above).'; Log "logs: $runDir"; Log 'NOT RUN'; exit 2 }
$img = Join-Path $runDir 'both.img'
if ($r.Text -match 'RESULT: \w+, (\d+) of (\d+) sectors read, (\d+) bad, (\d+) tracks retried; (\d+) uploads, (\d+) bad; (\d+) port checks during floppy DMA, (\d+) bad, slowest (\d+) us') {
    $n = @(1..9 | ForEach-Object { [int]$Matches[$_] })
    $sha = $(if (Test-Path $img) { (Get-FileHash $img -Algorithm SHA256).Hash } else { '' })
    Result 'floppy image' ($sha -eq $good) "disk '$Disk', $($n[0]) of $($n[1]) sectors, $($n[3]) tracks retried, $(if ($sha -eq $good) { 'same as known-good' } elseif ($sha) { 'DIFFERS from known-good' } else { 'not finished' })"
    Result 'PicoGUS DMA uploads' ($n[4] -gt 0 -and $n[5] -eq 0) "$($n[4]) between tracks, $($n[5]) bad, every byte read back"
    if (($Pace | Measure-Object -Maximum).Maximum -gt 0) {
        Result 'PicoGUS during reads' ($n[6] -gt 0 -and $n[7] -eq 0) "$($n[6]) checks while a track came in, $($n[7]) bad, slowest access $($n[8]) us"
    }
    if ($r.Exit -ne 0) { Result 'fdc-gus-image' $false "exit $($r.Exit): follow its RESULT line above before touching the cards again" }
    elseif ($sha -eq $good) { Remove-Item $img }
} else { Result 'fdc-gus-image' $false "exit $($r.Exit), no RESULT line: power off at the wall for 30 s" }
$s1 = Get-Counters
$d = @()
if ($s1.Exit -ne 0) { $d += "state exit $($s1.Exit)" }
foreach ($k in 'Slow', 'Stops', 'Refused', 'Abandoned') { if ($s1[$k] -lt 0 -or $s0[$k] -lt 0) { $d += "$k unreadable" } elseif ($s1[$k] -ne $s0[$k]) { $d += "$k $($s1[$k] - $s0[$k])" } }
Result 'driver counters' ($d.Count -eq 0) $(if ($d.Count) { $d -join ', ' } else { 'no slow access, no stop, no refusal, no abandoned DMA' })
Log "logs: $runDir"
if ($script:failed) { Log "RESULT: FAIL ($script:failed)"; exit 1 }
Log 'RESULT: PASS'
exit 0
