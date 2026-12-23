# regress.ps1: one regression run on the real card (2026-12-22).
#
# Runs a fixed set of tests for the fitted card, compares the results with
# this PC's known-good ones and says PASS or FAIL.  Run it after every change
# to the driver, it8888ctl or software\core.
#
#   .\regress.ps1 -Card fdc -DryRun            # print the steps, touch nothing
#   .\regress.ps1 -Card fdc -Disk dos33        # floppy: READ ID, whole-disk image
#   .\regress.ps1 -Card fdc -Disk scratch1 -WriteTest   # DESTROYS one track of the disk first
#   .\regress.ps1 -Card gus                    # PicoGUS in GUS mode: DDMA uploads, verified
#   .\regress.ps1 -Card ne2k                   # NE2000: PROM (MAC) and buffer RAM
#   ... -Slot it8893                           # which ISA8888, when there are several
#   ... -Accept                                # save this run's values as known-good
#
# The script can't tell which card is fitted without writing to unknown ports,
# so -Card is required.  Cards that aren't fitted are simply not run.
#
# Several ISA8888 cards in the PC (2026-12-23): -Slot says which one this run
# is for (number, root port or adapter, see `it8888ctl cards`); each has its own
# card setup and its own known-good values.  two_cards.ps1 runs two at once.
#
# Run it elevated, with DOSBox-X closed, on a boot after a full power-off (one
# card setup per boot).  A second run in the same boot, same card, repeats the
# card tests and skips the bridge-path check.
#
# What it runs, in this order:
#   1. it8888ctl version and state: contract, driver free, no slow stop, no
#      abandoned DMA, the channel this card needs is allowed.  No bus cycle.
#   2. First run of a boot only: it8888ctl alive, then bridge-path (read-only),
#      compared with the known-good path.  Before the card setup, because the
#      windows look different after it.
#   3. The card's own setup script and tests (below).
#   4. it8888ctl state again: slow accesses, refusals, abandoned DMA since 1.
#
# It never does card setup itself: dev_fdc_readid.ps1, dev_ne2k_prom.ps1 and
# dev_gus_doom.ps1 -SetupOnly do, with their own once-per-boot checks.  After a
# step that failed on the hardware, no later card step runs.
#
# Known-good values: regress\known-good\<computer>.json, and floppy images next
# to it.  Logs: regress\runs\<time>-<card>\.  Neither is in git.
#
# Exit code: 0 pass, 1 a test failed, 2 not run (wrong boot, busy, bad options).

param(
    [ValidateSet('fdc', 'gus', 'ne2k')][string]$Card,
    [string]$Slot = '',               # which ISA8888 when there are several: number, root port (28.3) or adapter (asm1083, it8893)
    [string]$Disk = 'default',        # -Card fdc: a name for the disk in the drive; its image is compared under this name
    [ValidateSet('360k', '360k-250', '320k', '320k-250', '1200k')][string]$Geometry = '360k',
    [switch]$NoImage,                 # -Card fdc: skip the whole-disk image (about 45 s for 360K)
    [switch]$WriteTest,               # -Card fdc: format, write and read back one track.  DESTROYS that track
    [int]$Cylinder = 39,              # -WriteTest: which track
    [int]$Head = 1,
    [int]$Base = 0x300,               # -Card ne2k: the card's I/O base
    [switch]$Accept,                  # save this run's values as known-good (only if nothing failed)
    [switch]$DryRun
)
$ErrorActionPreference = 'Stop'
$here  = Split-Path -Parent $MyInvocation.MyCommand.Path
$vdma  = Join-Path $here '..\drivers\windows\win10-kmdf\it8888vdma'
$ctl   = Join-Path $vdma 'dist\Debug_x64\it8888ctl.exe'
$tests = Join-Path $vdma 'tests'
$gus   = Join-Path $here '..\emulators\dosbox-x\run\dev_gus_doom.ps1'
$psExe = (Get-Process -Id $PID).Path
$goodDir  = Join-Path $here 'regress\known-good'
$goodFile = Join-Path $goodDir "$([Environment]::MachineName).json"

function Quit([string]$why) { Write-Host $why; Write-Host 'NOT RUN'; exit 2 }

if (-not $Card) { Quit 'Give -Card fdc, gus or ne2k: the card that is in the ISA8888 now.' }
if ($Disk -notmatch '^[A-Za-z0-9_-]+$') { Quit '-Disk: letters, digits, - and _ only.' }
if ($WriteTest -and $Card -ne 'fdc') { Quit '-WriteTest is for -Card fdc.' }
if ($WriteTest -and -not $PSBoundParameters.ContainsKey('Disk')) { Quit '-WriteTest destroys a track: name the scratch disk with -Disk, so it is not mixed up with another disk''s image.' }
foreach ($p in @($ctl, $tests, $gus)) { if (-not (Test-Path $p)) { Quit "MISSING: $p" } }
. (Join-Path $tests 'card_pick.ps1')
$isa = New-IsaCard

# ---- results ----
$results = New-Object System.Collections.Generic.List[object]
$script:stopped = $false      # a hardware step failed: no more card steps
$script:pending = @{}         # values to save with -Accept
$known = @{}
if (Test-Path $goodFile) {
    (Get-Content $goodFile -Raw | ConvertFrom-Json).PSObject.Properties | ForEach-Object { $known[$_.Name] = $_.Value }
}
if (-not $DryRun) {
    $runDir = Join-Path $here ("regress\runs\{0}-{1}" -f (Get-Date -Format 'yyyyMMdd-HHmmss'), $Card)
    $null = New-Item -ItemType Directory -Force $runDir
    $runDir = (Resolve-Path $runDir).Path
}
function Log([string]$s) {
    Write-Host $s
    if (-not $DryRun) { Add-Content -Path (Join-Path $runDir 'run.log') -Value $s -Encoding UTF8 }
}
function Result([string]$test, [string]$status, [string]$detail) {
    $results.Add([pscustomobject]@{ Test = $test; Status = $status; Detail = $detail })
    Log ("[{0}] {1}: {2}" -f $status, $test, $detail)
}
# Compare a value (string or string array) with the known-good one.
function Compare-Known([string]$test, [string]$key, $value, [string]$detail) {
    if ($Accept) { $script:pending[$key] = $value; Result $test 'NEW' "$detail (to be saved as known-good)"; return }
    if (-not $known.ContainsKey($key)) { Result $test 'NEW' "$detail. No known-good value yet: check it, then run with -Accept"; return }
    $d = @(Compare-Object @($known[$key]) @($value))
    if ($d.Count -eq 0) { Result $test 'PASS' "$detail, same as known-good"; return }
    foreach ($x in $d) { Log ("    {0} {1}" -f $(if ($x.SideIndicator -eq '<=') { 'known-good:' } else { 'now:       ' }), $x.InputObject) }
    Result $test 'FAIL' "$detail, differs from known-good (lines above)"
}

# ---- running things ----
# stderr of a native program as plain text: with 'Stop', Windows PowerShell 5.1
# would end the script on the first stderr line (see dev_sb_setup.ps1).
function Invoke-Logged([string]$exe, [string[]]$a) {
    $ErrorActionPreference = 'Continue'
    $lines = New-Object System.Collections.Generic.List[string]
    & $exe @a 2>&1 | ForEach-Object {
        $s = $(if ($_ -is [System.Management.Automation.ErrorRecord]) { $_.Exception.Message } else { "$_" })
        $lines.Add($s); Log "    $s"
    }
    return [pscustomobject]@{ Exit = $LASTEXITCODE; Lines = $lines.ToArray(); Text = ($lines -join "`n") }
}
function Ctl([string[]]$a) {
    Log "> it8888ctl $($a -join ' ')"
    if ($DryRun) { return $null }
    Push-Location $runDir          # it8888ctl puts its own logs in the current folder
    try { return Invoke-Logged (Resolve-Path $ctl).Path $a } finally { Pop-Location }
}
function Script-Run([string]$path, [string[]]$a) {
    Log "> $(Split-Path -Leaf $path) $($a -join ' ')"
    if ($DryRun) { return $null }
    return Invoke-Logged $psExe (@('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', (Resolve-Path $path).Path) + $a)
}
# A failed hardware step: say so and run no more card steps.
function Fail-Card([string]$test, $r, [string]$why) {
    $script:stopped = $true
    $hint = switch ($r.Exit) {
        4 { 'another program has the driver; not a wedge' }
        6 { 'the driver stopped all card access: power off at the wall for 30 s' }
        default { 'follow the last lines above before touching the card again' }
    }
    Result $test 'FAIL' "$why (exit $($r.Exit)): $hint"
}

# Driver counters from `it8888ctl state` (no bus cycle).
function Get-State([string]$when) {
    $r = Ctl @('state')
    if ($DryRun) { return $null }
    $t = $r.Text
    $s = @{ Exit = $r.Exit; Mask = -1; Slow = 0; Stops = 0; Refused = 0; Abandoned = 0; Parsed = $true }
    if ($t -match 'channel allow mask ([0-9A-Fa-f]{2}); refused: not owner (\d+), channel (\d+), DMA free while armed (\d+)') {
        $s.Mask = [Convert]::ToInt32($Matches[1], 16); $s.Refused = [int]$Matches[2] + [int]$Matches[3] + [int]$Matches[4]
    } else { $s.Parsed = $false }
    if ($t -match 'abandoned=\w+ \([^)]*total (\d+)\)') { $s.Abandoned = [int]$Matches[1] } else { $s.Parsed = $false }
    if ($t -match 'slowest [^)]*\), slow (\d+)') { $s.Slow = [int]$Matches[1] } else { $s.Parsed = $false }
    if ($t -match 'stopped (\d+) times') { $s.Stops = [int]$Matches[1] } else { $s.Parsed = $false }
    return $s
}

# bridge-path without what changes from run to run: times, the date, the log
# name, and the PCI status bits (they latch errors from earlier accesses).
function Get-PathLines([string[]]$lines) {
    @($lines | ForEach-Object { ($_ -replace '^\s*\d+\.\d+ ms\s+', '').TrimEnd() } | Where-Object {
        $_ -and
        $_ -notmatch '^bridge-path \d' -and $_ -notmatch '^bridge-path done' -and $_ -notmatch '^log ' -and
        $_ -notmatch '^(FLAG: )?\[\d+\] (status|secondary status|PCIe device status)\b' -and
        $_ -notmatch 'root status'
    } | ForEach-Object { $_ -replace '(== IT8888 .*command [0-9A-F]{4}) status [0-9A-F]{4}', '$1' })
}

# Known-good key for the bridge path: one per adapter card, named after the last
# bridge above the IT8888 (1B21:1080 = ASM1083), so that changing adapters is
# not a failure and -Accept keeps the other adapter's values.
function Get-PathKey([string[]]$lines) {
    $id = 'none'
    foreach ($l in $lines) { if ($l -match '^== \[\d+\] \S+ ([0-9A-Fa-f]{4}:[0-9A-Fa-f]{4})\b') { $id = $Matches[1].ToUpper() } }
    return "bridge-path.$id"
}
# Files saved before 2026-12-23 have one bridge path with no adapter in its name.
if ($known.ContainsKey('bridge-path')) {
    $k = Get-PathKey @($known['bridge-path'])
    if (-not $known.ContainsKey($k)) { $known[$k] = $known['bridge-path'] }
    $known.Remove('bridge-path')
}

# ---- before anything runs ----
$need = @{ fdc = 2; gus = 1; ne2k = -1 }[$Card]
$fresh = $true
if (-not $DryRun) {
    $me = New-Object Security.Principal.WindowsPrincipal([Security.Principal.WindowsIdentity]::GetCurrent())
    if (-not $me.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) { Quit 'Run this in an elevated PowerShell (Run as administrator).' }
    if (Get-Process dosbox-x, it8888ctl -ErrorAction SilentlyContinue) { Quit 'Close DOSBox-X and it8888ctl first (the driver allows one user at a time).' }
    $isa = Select-IsaCard $ctl $Slot        # the child scripts and it8888ctl get it from $env:IT8888_CARD
    if (-not $isa.Ok) { Quit $isa.Why }
    $no = Protect-IsaCard $ctl $isa
    if ($no) { Quit $no }
    # power-on identity and the shared once-per-boot marker, as in dev_fdc_readid.ps1
    $ev = Get-WinEvent -FilterHashtable @{LogName='System'; ProviderName='Microsoft-Windows-Kernel-Boot'; Id=27} -MaxEvents 1 -ErrorAction SilentlyContinue
    if ($ev) { $boot = $ev.TimeCreated.ToString('o'); $bootType = [int]$ev.Properties[0].Value }
    else { $boot = (Get-CimInstance Win32_OperatingSystem).LastBootUpTime.ToString('o'); $bootType = -1 }
    if ($bootType -gt 0) { Quit "This power-on was a Windows Fast Startup resume. Run  shutdown /s /t 0 , switch off at the wall for 30 s, and boot." }
    $what = (Get-IsaMark $isa $boot) -replace '^ne2k-.*', 'ne2k'     # dev_ne2k_prom.ps1 adds the card's base
    if ($what) {
        if ($what -ne $Card) { Quit "This boot was already set up for '$what'. One card setup per boot: shut down, power off fully, boot, then run this." }
        $fresh = $false
    }
}

# Bus numbers and channel masks differ once there is a second card, so those
# values are kept apart from the one-card ones.
$many = $(if ($isa.Count -gt 1) { ".$($isa.Count)cards" } else { '' })

Log "=== ISA8888 regression run: card $Card$(if ($DryRun) { ' (DRY RUN)' }) $(Get-Date -Format 'yyyy-MM-dd HH:mm:ss') ==="
if ($isa.Text) { Log $isa.Text }

# ---- 1. driver ----
$r = Ctl @('version')
if (-not $DryRun) {
    if ($r.Exit -ne 0) { Fail-Card 'driver version' $r 'driver and it8888ctl do not match' }
    else { Result 'driver version' 'PASS' (($r.Lines | Where-Object { $_ -match 'it8888vdma \d' }) -replace '^version: ', '') }
}
$s0 = Get-State 'before'
if (-not $DryRun -and -not $script:stopped) {
    if ($s0.Exit -ne 0) { Fail-Card 'driver state' $s0 'the driver is not free or not clean' }
    elseif (-not $s0.Parsed) { $script:stopped = $true; Result 'driver state' 'FAIL' 'cannot read the counters from it8888ctl state' }
    elseif ($need -ge 0 -and -not ($s0.Mask -band (1 -shl $need))) {
        $script:stopped = $true
        Result 'driver state' 'FAIL' ("DMA channel {0} is not allowed (mask {1:X2}). If the fitted card drives it: it8888ctl channels {0} save, or a list such as 1,2,3" -f $need, $s0.Mask)
    }
    else { Compare-Known 'channel mask' "mask.$Card$many" ('{0:X2}' -f $s0.Mask) ('mask {0:X2}' -f $s0.Mask) }
}

# ---- 2. the path to the IT8888, before the card setup ----
if (-not $script:stopped) {
    if (-not $fresh) { Result 'bridge path' 'SKIP' 'card setup already ran this boot; checked on the first run of a boot' }
    else {
        $r = Ctl @('alive')
        if (-not $DryRun -and $r.Exit -ne 0) { Fail-Card 'bridge path' $r 'the IT8888 does not answer normally' }
        else {
            $r = Ctl @('bridge-path')
            if (-not $DryRun) {
                $pl = @(Get-PathLines $r.Lines)
                if ($r.Exit -ne 0 -or $pl.Count -lt 5) { Fail-Card 'bridge path' $r 'bridge-path failed' }
                else { $pk = Get-PathKey $pl; Compare-Known 'bridge path' "$pk$many" $pl "adapter $($pk -replace '^bridge-path\.', ''), $($pl.Count) lines" }
            }
        }
    }
}

# ---- 3. the card ----
function Test-Fdc {
    $rate = @{ '360k' = 300; '320k' = 300; '360k-250' = 250; '320k-250' = 250; '1200k' = 500 }[$Geometry]
    $r = Script-Run (Join-Path $tests 'dev_fdc_readid.ps1') @()
    if (-not $DryRun) {
        if ($r.Exit -ne 0) { Fail-Card 'floppy READ ID' $r 'dev_fdc_readid.ps1 stopped'; return }
        $ok = @(0, 1 | Where-Object { $r.Text -match "READ ID $rate kbps head ${_}: .*-> OK  C=0 H=$_ " })
        if ($ok.Count -eq 2) { Result 'floppy READ ID' 'PASS' "both heads clean at $rate kbps" }
        else { Result 'floppy READ ID' 'FAIL' "$($ok.Count) of 2 heads clean at $rate kbps: is a $Geometry disk in the drive?"; $script:stopped = $true; return }
    }
    if ($WriteTest) {
        $r = Ctl @('fdc-write-test', "cyl=$Cylinder", "head=$Head", 'wipe=yes', "geom=$Geometry")
        if (-not $DryRun) {
            if ($r.Exit -eq 0 -and $r.Text -match 'RESULT: OK') { Result 'floppy write' 'PASS' "cylinder $Cylinder head ${Head}: formatted, written, read back identical" }
            else { Fail-Card 'floppy write' $r 'fdc-write-test did not end in RESULT: OK'; return }
        }
    }
    if ($NoImage) { Result 'floppy image' 'SKIP' '-NoImage'; return }
    $r = Ctl @('fdc-image', 'out=floppy.img', "geom=$Geometry")
    if ($DryRun) { return }
    if ($r.Exit -ne 0 -or $r.Text -notmatch 'RESULT: OK') { Fail-Card 'floppy image' $r 'fdc-image did not end in RESULT: OK'; return }
    $img  = Join-Path $runDir 'floppy.img'
    $sha  = (Get-FileHash $img -Algorithm SHA256).Hash
    $key  = "image.$Disk.$Geometry"
    $good = Join-Path $goodDir "$([Environment]::MachineName).$Disk.$Geometry.img"
    $retry = $(if ($r.Text -match '(\d+) retries') { $Matches[1] } else { '?' })
    if (-not $Accept -and $known.ContainsKey($key) -and $known[$key] -ne $sha -and (Test-Path $good)) {
        $a = [IO.File]::ReadAllBytes($good); $b = [IO.File]::ReadAllBytes($img)
        $bad = @(for ($l = 0; $l * 512 -lt [Math]::Max($a.Length, $b.Length); $l++) {
            for ($i = $l * 512; $i -lt $l * 512 + 512; $i++) { if ($i -ge $a.Length -or $i -ge $b.Length -or $a[$i] -ne $b[$i]) { $l; break } }
        })
        Log "    $($bad.Count) sectors differ from the known-good image, first: LBA $(($bad | Select-Object -First 10) -join ', ')"
    }
    Compare-Known 'floppy image' $key $sha "disk '$Disk', $retry retries, SHA-256 $($sha.Substring(0, 12))..."
    if ($Accept) { $script:pendingImage = @{ From = $img; To = $good } }
    elseif ($known[$key] -eq $sha) { Remove-Item $img }      # identical to the known-good one
}
function Test-Gus {
    $r = Script-Run $gus @('-SetupOnly')
    if (-not $DryRun -and $r.Text -notmatch 'Card setup done \(-SetupOnly\)') { Fail-Card 'GUS setup' $r 'dev_gus_doom.ps1 -SetupOnly did not finish'; return }
    $r = Ctl @('dma-alloc-low', '65536')
    if (-not $DryRun -and $r.Exit -ne 0) { Fail-Card 'GUS DMA buffer' $r 'no DMA buffer below 16 MB'; return }
    foreach ($st in @(@{ N = '1'; What = 'one 8 KB upload' }, @{ N = '3'; What = '10 uploads of 512 bytes' })) {
        $r = Ctl @('ddma-step-test', $st.N)
        if ($DryRun) { continue }
        $t = "GUS DDMA, $($st.What)"
        if ($r.Exit -eq 0 -and $r.Text -match 'end: (\d+) of \1 cycles ran, 0 verify mismatches, no freeze') { Result $t 'PASS' 'terminal count seen, first and last 16 bytes of each verified' }
        else { Fail-Card $t $r "ddma-step-test $($st.N) did not pass"; return }
    }
}
function Test-Ne2k {
    $r = Script-Run (Join-Path $tests 'dev_ne2k_prom.ps1') @('-Base', "$Base", '-Ram')
    if ($DryRun) { return }
    if ($r.Text -notmatch 'MAC:\s+((?:[0-9A-F]{2}:){5}[0-9A-F]{2})') { Fail-Card 'NE2000 PROM' $r 'no MAC read'; return }
    $mac = $Matches[1]
    $w = $(if ($r.Text -match 'width: (\S+) card') { $Matches[1] } else { '?' })
    Compare-Known 'NE2000 PROM' 'ne2k.prom' "$mac $w" "MAC $mac, $w card"
    if ($r.Exit -eq 0 -and $r.Text -match 'buffer RAM OK \((\d+) words') { Result 'NE2000 buffer RAM' 'PASS' "$($Matches[1]) words written and read back" }
    else { Fail-Card 'NE2000 buffer RAM' $r 'the buffer RAM test did not pass' }
}
if (-not $script:stopped) {
    switch ($Card) { 'fdc' { Test-Fdc } 'gus' { Test-Gus } 'ne2k' { Test-Ne2k } }
}

# ---- 4. driver counters since the start ----
$s1 = Get-State 'after'
if ($DryRun) { Write-Host '(dry run: nothing was run)'; exit 0 }
if ($s0.Parsed -and $s1.Parsed) {
    $d = @()
    foreach ($k in 'Slow', 'Stops', 'Refused', 'Abandoned') { $n = $s1[$k] - $s0[$k]; if ($n -ne 0) { $d += "$k $n" } }
    if ($s1.Exit -ne 0) { $d += "state exit $($s1.Exit)" }
    if ($d.Count) { Result 'driver counters' 'FAIL' "during this run: $($d -join ', ')" }
    else { Result 'driver counters' 'PASS' 'no slow access, no stop, no refusal, no abandoned DMA' }
} else { Result 'driver counters' 'FAIL' 'cannot read the counters from it8888ctl state' }

# ---- summary ----
$failed = @($results | Where-Object { $_.Status -eq 'FAIL' }).Count
$new    = @($results | Where-Object { $_.Status -eq 'NEW' }).Count
Log ''
foreach ($x in $results) { Log ('{0,-5} {1,-34} {2}' -f $x.Status, $x.Test, $x.Detail) }
if ($Accept -and $script:pending.Count) {
    if ($failed) { Log 'Known-good values NOT saved: a test failed.' }
    else {
        $null = New-Item -ItemType Directory -Force $goodDir
        foreach ($k in $script:pending.Keys) { $known[$k] = $script:pending[$k] }
        $o = [ordered]@{}; foreach ($k in ($known.Keys | Sort-Object)) { $o[$k] = $known[$k] }
        $o | ConvertTo-Json -Depth 4 | Set-Content -Encoding UTF8 $goodFile
        if ($script:pendingImage) { Copy-Item $script:pendingImage.From $script:pendingImage.To -Force }
        Log "Known-good values saved: $goodFile"
    }
}
Log "logs: $runDir"
if ($failed) { Log "RESULT: FAIL ($failed)"; exit 1 }
Log "RESULT: PASS$(if ($new -and -not $Accept) { " ($new without a known-good value yet: -Accept saves them)" })"
exit 0
