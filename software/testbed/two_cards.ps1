# two_cards.ps1: two ISA8888 cards at work at the same time (2026-12-23).
#
# A floppy controller on one card and a PicoGUS (GUS mode) on the other: reads
# the whole disk while the PicoGUS card does DDMA uploads, over and over until
# the disk is read.  Every upload is verified, and the disk image must be the
# known-good one that regress.ps1 -Accept saved.
#
#   .\two_cards.ps1 -Disk dos33                        # floppy behind the ASM1083, PicoGUS behind the IT8893
#   .\two_cards.ps1 -Disk dos33 -FdcSlot it8893 -GusSlot asm1083
#   .\two_cards.ps1 -DryRun                            # print the steps, touch nothing
#
# Run regress.ps1 for each card alone first, in the same boot: it does the card
# setup, which this script never does.  Elevated, DOSBox-X closed.
# Logs: regress\runs\<time>-two\.
#
# Exit code: 0 pass, 1 a test failed, 2 not run.

param(
    [string]$Disk = 'default',        # the disk's name, as given to regress.ps1
    [ValidateSet('360k', '360k-250', '320k', '320k-250', '1200k')][string]$Geometry = '360k',
    [string]$FdcSlot = 'asm1083',     # number, root port (28.1) or adapter, see `it8888ctl cards`
    [string]$GusSlot = 'it8893',
    [switch]$DryRun
)
$ErrorActionPreference = 'Stop'
$here  = Split-Path -Parent $MyInvocation.MyCommand.Path
$vdma  = Join-Path $here '..\drivers\windows\win10-kmdf\it8888vdma'
$ctl   = Join-Path $vdma 'dist\Debug_x64\it8888ctl.exe'
$goodFile = Join-Path $here "regress\known-good\$([Environment]::MachineName).json"
. (Join-Path $vdma 'tests\card_pick.ps1')

function Quit([string]$why) { Write-Host $why; Write-Host 'NOT RUN'; exit 2 }
if (-not (Test-Path $ctl)) { Quit "MISSING: $ctl" }
$ctl = (Resolve-Path $ctl).Path

if (-not $DryRun) {
    $me = New-Object Security.Principal.WindowsPrincipal([Security.Principal.WindowsIdentity]::GetCurrent())
    if (-not $me.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) { Quit 'Run this in an elevated PowerShell (Run as administrator).' }
    if (Get-Process dosbox-x, it8888ctl -ErrorAction SilentlyContinue) { Quit 'Close DOSBox-X and it8888ctl first.' }
    $fdc = Select-IsaCard $ctl $FdcSlot; if (-not $fdc.Ok) { Quit $fdc.Why }
    $gus = Select-IsaCard $ctl $GusSlot; if (-not $gus.Ok) { Quit $gus.Why }
    Remove-Item Env:\IT8888_CARD, Env:\ISA8888_PICKED_IN -ErrorAction SilentlyContinue      # every command below names its card
    foreach ($c in @($fdc, $gus)) { $no = Protect-IsaCard $ctl $c; if ($no) { Quit $no } }
    if ($fdc.Number -eq $gus.Number) { Quit '-FdcSlot and -GusSlot name the same card.' }
    $ev = Get-WinEvent -FilterHashtable @{LogName='System'; ProviderName='Microsoft-Windows-Kernel-Boot'; Id=27} -MaxEvents 1 -ErrorAction SilentlyContinue
    $boot = $(if ($ev) { $ev.TimeCreated.ToString('o') } else { (Get-CimInstance Win32_OperatingSystem).LastBootUpTime.ToString('o') })
    $todo = @()
    if ((Get-IsaMark $fdc $boot) -ne 'fdc') { $todo += "  .\regress.ps1 -Card fdc -Slot $FdcSlot -Disk $Disk" }
    if ((Get-IsaMark $gus $boot) -ne 'gus') { $todo += "  .\regress.ps1 -Card gus -Slot $GusSlot" }
    if ($todo.Count) { Quit ("Not both cards passed their own setup in this boot. Run first:`r`n" + ($todo -join "`r`n")) }
    $good = $null
    if (Test-Path $goodFile) { $good = (Get-Content $goodFile -Raw | ConvertFrom-Json)."image.$Disk.$Geometry" }
    if (-not $good) { Quit "No known-good image of disk '$Disk' ($Geometry): run regress.ps1 -Card fdc -Slot $FdcSlot -Disk $Disk -Accept first." }
    $runDir = Join-Path $here ("regress\runs\{0}-two" -f (Get-Date -Format 'yyyyMMdd-HHmmss'))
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
            $lines.Add($s)
            Add-Content -Path (Join-Path $runDir 'run.log') -Value "    $s" -Encoding UTF8
        }
        return [pscustomobject]@{ Exit = $LASTEXITCODE; Text = ($lines -join "`n") }
    } finally { Pop-Location }
}
# Slow accesses, stops, refusals and abandoned DMA so far (no bus cycle).
function Get-Counters([string]$slot) {
    $r = Ctl @("card=$slot", 'state')
    if ($DryRun) { return $null }
    $c = [ordered]@{ Exit = $r.Exit; Slow = -1; Stops = -1; Refused = -1; Abandoned = -1 }
    if ($r.Text -match 'refused: not owner (\d+), channel (\d+), DMA free while armed (\d+)') { $c.Refused = [int]$Matches[1] + [int]$Matches[2] + [int]$Matches[3] }
    if ($r.Text -match 'abandoned=\w+ \([^)]*total (\d+)\)') { $c.Abandoned = [int]$Matches[1] }
    if ($r.Text -match 'slowest [^)]*\), slow (\d+)') { $c.Slow = [int]$Matches[1] }
    if ($r.Text -match 'stopped (\d+) times') { $c.Stops = [int]$Matches[1] }
    return $c
}
$script:failed = 0
function Result([string]$test, [bool]$ok, [string]$detail) {
    if (-not $ok) { $script:failed++ }
    Log ('{0} {1,-22} {2}' -f $(if ($ok) { 'PASS ' } else { 'FAIL ' }), $test, $detail)
}

Log "=== two ISA8888 cards at once$(if ($DryRun) { ' (DRY RUN)' }) $(Get-Date -Format 'yyyy-MM-dd HH:mm:ss') ==="
if (-not $DryRun) { Log "floppy:  $($fdc.Text)"; Log "PicoGUS: $($gus.Text)" }
$f0 = Get-Counters $FdcSlot
$g0 = Get-Counters $GusSlot
if (-not $DryRun -and ($f0.Exit -ne 0 -or $g0.Exit -ne 0)) { Log "A card's driver is not free or not clean (state exit $($f0.Exit) and $($g0.Exit)). Nothing was run."; Log 'NOT RUN'; exit 2 }
$r = Ctl @("card=$GusSlot", 'dma-alloc-low', '65536')
if (-not $DryRun -and $r.Exit -ne 0) { Log $r.Text; Log 'No DMA buffer below 16 MB for the PicoGUS card.'; Log 'NOT RUN'; exit 2 }

Log "> it8888ctl card=$FdcSlot fdc-image out=floppy.img geom=$Geometry     (in the background)"
if ($DryRun) {
    $null = Ctl @("card=$GusSlot", 'ddma-step-test', '3')
    Write-Host '    ... again until the disk is read'
    Write-Host '(dry run: nothing was run)'; exit 0
}
$p = Start-Process -FilePath $ctl -ArgumentList "card=$FdcSlot", 'fdc-image', 'out=floppy.img', "geom=$Geometry" -WorkingDirectory $runDir -PassThru -NoNewWindow `
        -RedirectStandardOutput (Join-Path $runDir 'floppy.out.txt') -RedirectStandardError (Join-Path $runDir 'floppy.err.txt')
$null = $p.Handle          # without this Windows PowerShell 5.1 loses the exit code
$runs = 0; $during = 0; $bad = ''
do {
    $r = Ctl @("card=$GusSlot", 'ddma-step-test', '3')
    $runs++
    if ($r.Exit -ne 0 -or $r.Text -notmatch 'end: (\d+) of \1 cycles ran, 0 verify mismatches, no freeze') { $bad = "run $runs, exit $($r.Exit)"; Log $r.Text; break }
    if (-not $p.HasExited) { $during++ }
} while (-not $p.HasExited)
if (-not $p.HasExited) { Log 'waiting for the floppy read to end by itself (it is not stopped from here) ...' }
$p.WaitForExit()
$ft = "$(Get-Content (Join-Path $runDir 'floppy.out.txt') -Raw)$(Get-Content (Join-Path $runDir 'floppy.err.txt') -Raw)"
Log ''
$img = Join-Path $runDir 'floppy.img'
if ($p.ExitCode -ne 0 -or $ft -notmatch 'RESULT: OK' -or -not (Test-Path $img)) { Log $ft; Result 'floppy image' $false "fdc-image exit $($p.ExitCode), log floppy.out.txt" }
else {
    $sha = (Get-FileHash $img -Algorithm SHA256).Hash
    $retry = $(if ($ft -match '(\d+) retries') { $Matches[1] } else { '?' })
    Result 'floppy image' ($sha -eq $good) "disk '$Disk', $retry retries, $(if ($sha -eq $good) { 'same as known-good' } else { 'DIFFERS from known-good' })"
    if ($sha -eq $good) { Remove-Item $img }
}
if ($bad) { Result 'GUS DDMA' $false $bad }
elseif (-not $during) { Result 'GUS DDMA' $false 'the floppy read ended before one round of uploads did: nothing ran at the same time' }
else { Result 'GUS DDMA' $true "$($runs * 10) uploads, every one verified, $($during * 10) of them while the disk was read" }
foreach ($x in @(@{ N = 'floppy card counters'; S = $FdcSlot; Old = $f0 }, @{ N = 'GUS card counters'; S = $GusSlot; Old = $g0 })) {
    $n = Get-Counters $x.S
    $d = @()
    if ($n.Exit -ne 0) { $d += "state exit $($n.Exit)" }
    foreach ($k in 'Slow', 'Stops', 'Refused', 'Abandoned') { if ($n[$k] -lt 0) { $d += "$k unreadable" } elseif ($n[$k] -ne $x.Old[$k]) { $d += "$k $($n[$k] - $x.Old[$k])" } }
    Result $x.N ($d.Count -eq 0) $(if ($d.Count) { $d -join ', ' } else { 'no slow access, no stop, no refusal, no abandoned DMA' })
}
Log "logs: $runDir"
if ($script:failed) { Log "RESULT: FAIL ($script:failed)"; exit 1 }
Log 'RESULT: PASS'
exit 0
