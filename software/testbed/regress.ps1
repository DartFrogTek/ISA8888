# regress.ps1: one regression run on the real cards (2026-12-22).
#
# Runs a fixed set of tests for every fitted card, compares the results with
# this PC's known-good ones and says PASS or FAIL.  Run it after every change
# to the driver, it8888ctl or software\core.
#
#   .\regress.ps1 -Disk dos33                  # every fitted card, in one boot (about 3 minutes)
#   .\regress.ps1 -Disk scratch1 -WriteTest    # the same, and DESTROYS one track of the floppy first
#   .\regress.ps1 -DryRun                      # print the steps, touch nothing
#   .\regress.ps1 -Card fdc -Disk dos33        # floppy only: READ ID, whole-disk image
#   .\regress.ps1 -Card gus                    # PicoGUS in GUS mode only: DDMA uploads, verified
#   .\regress.ps1 -Card ne2k                   # NE2000 only: PROM (MAC) and buffer RAM
#   .\regress.ps1 -Card sb                     # Sound Blaster only: a tone by DMA, and 16-bit DMA on a card that has it
#   .\regress.ps1 -Scsi                        # every card with a SCSI card next to them: port 779h open
#   .\regress.ps1 -Card scsi,midi               # the SCSI card, then the PicoGUS's MIDI port next to it (2026-12-30)
#   .\regress.ps1 -Card scsi -ScsiPort 0x220    # the SCSI card at that port: 0x280, 0x340, 0x220 or 0x320 (2026-12-30)
#   .\regress.ps1 -Set two-boards-all -Disk dos33   # the cards and tests of sets\two-boards-all.cfg, on both ISA8888s (card_sets.ps1)
#   .\regress.ps1 -Card sb,ide,modem            # these tests, in this order (2026-12-30)
#   ... -Slot it8893                           # which ISA8888, when there are several
#   ... -Accept                                # save this run's values as known-good
#   ... -Tla                                   # a TLA714 captures the bus during the run (2026-12-31)
#   .\regress.ps1 -TlaCollect                   # after a freeze and reboot: get that capture.  Touches no card
#
# Without -Card it tests the cards that answer.  A card that answered at the last
# -Accept and does not now is a failure.  -Card fdc,ne2k: these, and each has to answer.
#
# Tests besides the cards: fdc+gus (both at once; runs by itself after fdc and gus), ide (the
# IDE port of a Sound Blaster), io (a multi-I/O card), midi (the PicoGUS's port 330h).
# video: it answers, and its BIOS is read twice and has the right checksum.
# picomem: the same if its BIOS is in reach, and bytes go in and out of its RAM (needs a boot set up with `low`).
# picogfx only has to answer.
#
# Several ISA8888 in the PC (2026-12-23): -Slot says which one this run is for
# (number, root port or adapter, see `it8888ctl cards`); each has its own card
# setup and its own known-good values.  two_cards.ps1 runs two at once.
#
# Run it elevated, with DOSBox-X closed, on a boot after a full power-off.  Other
# card scripts may run before or after it in the same boot.
#
# What it runs, in this order:
#   1. it8888ctl version and state: contract, driver free, no slow stop, no
#      abandoned DMA.  No bus cycle.
#   2. First card script of a boot only: it8888ctl alive, then bridge-path
#      (read-only), compared with the known-good path.  Before the card setup,
#      because the windows look different after it.
#   3. The card setup if this boot had none (it8888ctl setup: every card), and
#      whether it allowed the DMA channels the cards need.
#   4. Floppy, then PicoGUS, then both at once (one_card.ps1, needs a known-good
#      image of the disk), then the network card, the Sound Blaster (10 s of a tone
#      for each kind of transfer), the SCSI card with its disk (read only) and, next
#      to a GUS, the PicoGUS's MIDI port (four notes; hearing them needs a synthesizer).
#   5. it8888ctl state again: slow accesses, refusals, abandoned DMA since 1.
#
# The SCSI card answers only in a boot whose first setup was `it8888ctl setup scsi`,
# by hand or by -Scsi here.  Then it is tested without being asked for, at the first
# port of 280h, 340h, 220h and 320h that no other card has, or at -ScsiPort.
#
# After a step that failed on the hardware, no later card step runs.
#
# -Tla: starts a capture before the first card step, with the trigger that is set on the
# TLA, and puts tla-isa.csv and tla-pci.csv into the run's folder at the end.  It replaces
# the capture that is in the TLA.  Without an answer from the TLA the run goes on without
# it, and nothing about the TLA changes a result.  tla\README.md.
#
# Known-good values: regress\known-good\<computer>.json, and floppy images next
# to it.  Logs: regress\runs\<time>-<cards>\.  Neither is in git.
#
# Exit code: 0 pass, 1 a test failed, 2 not run (wrong boot, busy, bad options).

param(
    [string[]]$Card = @(),            # tests in this order: see $tested below; none = every card that answers
    [string]$Slot = '',               # which ISA8888 when there are several: number, root port (28.3) or adapter (asm1083, it8893)
    [string]$Disk = 'default',        # floppy: a name for the disk in the drive; its image is compared under this name
    [ValidateSet('360k', '360k-250', '320k', '320k-250', '1200k')][string]$Geometry = '360k',
    [switch]$NoImage,                 # floppy: skip the whole-disk image (about 45 s for 360K)
    [switch]$WriteTest,               # floppy: format, write and read back one track.  DESTROYS that track
    [int]$Cylinder = 39,              # -WriteTest: which track
    [int]$Head = 1,
    [int]$Base = 0x300,               # NE2000: the card's I/O base
    [switch]$Scsi,                    # set this boot up for a SCSI card (it8888ctl setup scsi)
    [ValidateSet(0, 0x280, 0x220, 0x320, 0x340)][int]$ScsiPort = 0,   # where the SCSI card is told to answer; 0 = a free one
    [string]$Set = '',                # a file in sets\: which cards are behind which ISA8888, and their tests
    [ValidateSet('', 'normal', 'low', 'scsi', 'disks')][string]$Setup = '',  # the card setup this boot needs (card_sets.ps1 works it out)
    [string[]]$Optional = @(),        # of -Card: may be missing
    [int[]]$Refuse = @(),             # ports of another card: the SCSI test must refuse them and write nothing
    [switch]$Accept,                  # save this run's values as known-good (only if nothing failed)
    [switch]$Tla,                     # capture the run with the TLA714 (tla\README.md)
    [int]$TlaSamples = 65536,         # -Tla, -TlaCollect: how many samples of LA 2 (PCI), 0 = all (about 10 minutes for 1M)
    [switch]$TlaCollect,              # only: put what the TLA holds into the newest -Tla run's folder
    [string]$TlaFolder = '',          # -TlaCollect: another run's folder, by name or path
    [switch]$DryRun
)
$ErrorActionPreference = 'Stop'
$here  = Split-Path -Parent $MyInvocation.MyCommand.Path
$vdma  = Join-Path $here '..\drivers\windows\win10-kmdf\it8888vdma'
$ctl   = Join-Path $vdma 'dist\Debug_x64\it8888ctl.exe'
$tests = Join-Path $vdma 'tests'
$psExe = (Get-Process -Id $PID).Path
$goodDir  = Join-Path $here 'regress\known-good'
$goodFile = Join-Path $goodDir "$([Environment]::MachineName).json"

function Quit([string]$why) { Write-Host $why; Write-Host 'NOT RUN'; exit 2 }

# ---- the logic analyzer, alone ----
if ($Tla -or $TlaCollect) { . (Join-Path $here 'tla\tla_run.ps1'); $tlaRun.Samples = $TlaSamples }
if ($TlaCollect) {
    $to = Find-TlaFolder (Join-Path $here 'regress\runs') $TlaFolder
    if (-not $to) { Quit "No run folder$(if ($TlaFolder) { " $TlaFolder" }) in regress\runs." }
    function Log([string]$s) { Write-Host $s; if (-not $DryRun) { Add-Content -LiteralPath (Join-Path $to 'run.log') -Value $s -Encoding UTF8 } }
    if ($DryRun) { Write-Host "Would stop the TLA if it still waits, and save tla-isa.csv and tla-pci.csv in $to"; Write-Host '(dry run: nothing was run)'; exit 0 }
    Log "=== TLA collected $(Get-Date -Format 'yyyy-MM-dd HH:mm:ss') into $to ==="
    Stop-TlaRun 'when it was collected'
    if (-not $tlaRun.Ready) { Write-Host 'NOT RUN'; exit 2 }
    if ((Save-TlaRun $to) -ne 2) { exit 1 }
    exit 0
}

# "-Card fdc,gus" from powershell -File comes as one string
$Card = @($Card | ForEach-Object { $_ -split ',' } | ForEach-Object { $_.Trim().ToLower() } | Where-Object { $_ -and $_ -ne 'all' })
$Optional = @($Optional | ForEach-Object { $_ -split ',' } | ForEach-Object { $_.Trim().ToLower() } | Where-Object { $_ })
$tested = 'fdc', 'gus', 'fdc+gus', 'ne2k', 'sb', 'ide', 'scsi', 'midi', 'modem', 'io', 'video', 'picomem', 'picogfx'
$answer = 'fdc', 'gus', 'ne2k', 'sb', 'video', 'picomem', 'picogfx'       # the setup says whether these are there
if ($Set) {
    if ($Card.Count -or $Scsi -or $ScsiPort -or $WriteTest -or $Setup) { Quit '-Set takes its cards and tests from its file. Next to it: -Disk, -NoImage, -Slot, -Accept, -Tla, -TlaSamples, -DryRun.' }
    $a = @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', (Join-Path $here 'card_sets.ps1'), $Set, '-Run')
    if ($PSBoundParameters.ContainsKey('Disk')) { $a += '-Disk', $Disk }
    if ($Slot) { $a += '-Slot', $Slot }
    if ($Tla) { $a += '-Tla', '-TlaSamples', "$TlaSamples" }
    foreach ($x in 'NoImage', 'Accept', 'DryRun') { if ($PSBoundParameters.ContainsKey($x)) { $a += "-$x" } }
    & $psExe @a
    exit $LASTEXITCODE
}
if ($Setup -eq 'scsi' -or (-not $Setup -and ($Card -contains 'scsi' -or $ScsiPort))) { $Scsi = $true }
$odd = @($Card | Where-Object { $_ -notin $tested })
if ($odd.Count) { Quit "-Card $($odd -join ','): $($tested -join ', ') have tests here. Leave -Card out for every card that answers." }
$all = -not $Card.Count
$cardText = $(if ($all) { 'all' } else { $Card -join '+' })
if ($Disk -notmatch '^[A-Za-z0-9_-]+$') { Quit '-Disk: letters, digits, - and _ only.' }
if ($WriteTest -and -not $all -and $Card -notcontains 'fdc') { Quit '-WriteTest is for the floppy.' }
if ($WriteTest -and -not $PSBoundParameters.ContainsKey('Disk')) { Quit '-WriteTest destroys a track: name the scratch disk with -Disk, so it is not mixed up with another disk''s image.' }
foreach ($p in @($ctl, $tests)) { if (-not (Test-Path $p)) { Quit "MISSING: $p" } }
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
    $runDir = Join-Path $here ("regress\runs\{0}-{1}" -f (Get-Date -Format 'yyyyMMdd-HHmmss'), $cardText)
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

# Windows has the bridges' windows closed; `it8888ctl setup` run by hand before this
# script opens them, and then the known-good lines about them cannot match.  Then
# those lines are left out on both sides, and -Accept keeps the saved ones.
function Test-PathOpen([string[]]$lines) { [bool]($lines -match '^PIO to .*every bridge passes it') }
function Get-PathFixed([string[]]$lines) {
    @($lines | Where-Object { $_ -notmatch '^PIO to |^(FLAG: )?\[\d+\] (command |I/O window |memory window |I/O enable is off|positive decode and its I/O window)' })
}

# ---- before anything runs ----
$need = @{ fdc = 2; gus = 1 }     # and sb: 1, or 3 next to a GUS
$fresh = $true
$boot = ''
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
    $no = Test-IsaResume $ctl $isa $bootType; if ($no) { Quit $no }
    $fresh = -not (Get-IsaMark $isa $boot)
}

# Bus numbers differ once there is a second card, so those values are kept apart
# from the one-card ones.
$many = $(if ($isa.Count -gt 1) { ".$($isa.Count)cards" } else { '' })

Log "=== ISA8888 regression run: $(if ($all) { 'every fitted card' } else { "card $cardText" })$(if ($DryRun) { ' (DRY RUN)' }) $(Get-Date -Format 'yyyy-MM-dd HH:mm:ss') ==="
if ($isa.Text) { Log $isa.Text }

# ---- 1. driver ----
$r = Ctl @('version')
if (-not $DryRun) {
    if ($r.Exit -ne 0) {
        $why = 'driver and it8888ctl do not match'
        if ($r.Text -match 'open .* failed: [23]\b') { $why = 'the driver has no card: install it again (install_rebuild_it8888vdma_signed.ps1 -SkipBuild), if the card is in Device Manager' }
        Fail-Card 'driver version' $r $why
    }
    else { Result 'driver version' 'PASS' (($r.Lines | Where-Object { $_ -match 'it8888vdma \d' }) -replace '^version: ', '') }
}
$s0 = Get-State 'before'
if (-not $DryRun -and -not $script:stopped) {
    if ($s0.Exit -ne 0) { Fail-Card 'driver state' $s0 'the driver is not free or not clean' }
    elseif (-not $s0.Parsed) { $script:stopped = $true; Result 'driver state' 'FAIL' 'cannot read the counters from it8888ctl state' }
}

if ($Tla -and -not $script:stopped) { Start-TlaRun $runDir -DryRun:$DryRun }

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
                else {
                    $pk = Get-PathKey $pl
                    $text = "adapter $($pk -replace '^bridge-path\.', '')"
                    $saved = @($known["$pk$many"])
                    if ((Test-PathOpen $pl) -and $known.ContainsKey("$pk$many") -and -not (Test-PathOpen $saved)) {
                        $d = @(Compare-Object @(Get-PathFixed $saved) @(Get-PathFixed $pl))
                        foreach ($x in $d) { Log ("    {0} {1}" -f $(if ($x.SideIndicator -eq '<=') { 'known-good:' } else { 'now:       ' }), $x.InputObject) }
                        if ($d.Count) { Result 'bridge path' 'FAIL' "$text, differs from known-good (lines above)" }
                        else { Result 'bridge path' 'PASS' "$text, same as known-good; its windows were open already (setup was run before this), so they were not compared" }
                    } else { Compare-Known 'bridge path' "$pk$many" $pl "$text, $($pl.Count) lines" }
                }
            }
        }
    }
}

# ---- 3. the card setup, and which cards answer ----
$run = $(if ($all) { @('fdc', 'gus', 'ne2k', 'sb', 'video', 'picomem') } else { $Card })
if (-not $script:stopped) {
    $u = Use-IsaSetup $ctl $isa $boot $(if ($all) { @() } else { @($Card | Where-Object { $_ -in $answer -and $_ -notin $Optional } | ForEach-Object { $_ -replace '^ne2k$', ('ne2k-{0:x}' -f $Base) }) }) { param($x) Log $x } $runDir -DryRun:$DryRun -Scsi:$Scsi -Disks:($Setup -eq 'disks') -Low:($Setup -eq 'low' -or (-not $Setup -and $Card -contains 'picomem'))
    if ($DryRun -and $all) { $run += @(if ($Scsi) { 'scsi' }) + 'midi' }
    if (-not $u.Ok) { $script:stopped = $true; Result 'card setup' 'FAIL' $u.Why }
    elseif (-not $DryRun -and $null -eq $u.Fitted) { $script:stopped = $true; Result 'card setup' 'FAIL' 'this boot was set up by an older script: shut down, power off at the wall for 30 s, boot, then run this first' }
    elseif (-not $DryRun) {
        $fit = @($u.Fitted)
        $key = "fitted.$(if ($isa.Slot) { $isa.Slot } else { $isa.Number })"
        $t = $(if ($fit.Count) { "$($fit -join ', ')" } else { 'none' })
        if ($all) {
            $gone = @(@($known[$key]) | Where-Object { $_ -and $fit -notcontains $_ })
            if ($Accept) { $script:pending[$key] = $fit; Result 'cards that answer' 'NEW' "$t (to be saved as known-good)" }
            elseif ($gone.Count) { Result 'cards that answer' 'FAIL' "$t. Missing: $($gone -join ', '). If you took it out, run with -Accept" }
            elseif (@($known[$key]).Count -eq $fit.Count) { Result 'cards that answer' 'PASS' "$t, same as known-good" }
            else { Result 'cards that answer' 'NEW' "$t. -Accept saves this" }
            $run = @($run | Where-Object { $fit -contains $_ })
            foreach ($x in $fit) { if ($x -notin $tested) { Result $x 'SKIP' 'answers; this run has no test for it' } }
            # "all" and not "all-ports": the PicoGUS's port is closed, so 779h is open
            if ($Scsi -or (Get-IsaMark $isa $boot) -in 'all', 'all-disks') { $run += 'scsi' }
            if ($fit -contains 'gus') { $run += 'midi' }
            if (-not $run.Count) { Result 'cards' 'FAIL' 'no card with a test answers' }
        } else {
            Result 'cards that answer' 'PASS' $t
            foreach ($x in @($run | Where-Object { $_ -in $Optional -and $_ -in $answer -and $fit -notcontains $_ })) { Result $x 'SKIP' 'does not answer; the set has it with a ?' ; $run = @($run | Where-Object { $_ -ne $x }) }
        }
        if ($run -contains 'sb') { $need['sb'] = $(if ($fit -contains 'gus') { 3 } else { 1 }) }
        # the setup chooses them from the cards that answer
        $m = (Get-State 'after the setup').Mask
        $on = $(if ($m -le 0) { 'none' } else { @(0..7 | Where-Object { $m -band (1 -shl $_) }) -join ', ' })
        $lack = @($run | Where-Object { $need.ContainsKey($_) -and ($m -lt 0 -or -not ($m -band (1 -shl $need[$_]))) })
        if ($lack.Count) {
            $script:stopped = $true
            Result 'DMA channels' 'FAIL' "allowed: $on. $(@($lack | ForEach-Object { "$_ needs channel $($need[$_])" }) -join ', '). Is this it8888ctl.exe built from the current source?"
        } else { Result 'DMA channels' 'PASS' "allowed: $on" }
    }
}

# ---- 4. the cards ----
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
function Test-Sb {
    $r = Ctl @('sb-step-test', '2')
    $dsp = '4.00'
    if (-not $DryRun) {
        if ($r.Exit -ne 0 -or $r.Text -notmatch 'DSP version (\d+\.\d+)') { Fail-Card 'Sound Blaster DSP' $r 'no version read'; return }
        $dsp = $Matches[1]
        Compare-Known 'Sound Blaster DSP' 'sb.dsp' $dsp "version $dsp"
    }
    $ch = $(if ($need['sb'] -eq 3) { @('ch=3') } else { @() })
    $kinds = @($(if ([int]($dsp -split '\.')[0] -ge 4) { @(@{ A = @('sb16=1'); What = '8-bit tone' }, @{ A = @('sb16=2'); What = '16-bit tone' }) } else { @{ A = @(); What = 'tone' } }))
    foreach ($k in $kinds) {
        $r = Ctl (@('sb-step-test', '7', 'mode=autoinit', 'session=1') + $k.A + $ch)
        if ($DryRun) { continue }
        $t = "Sound Blaster, $($k.What)"
        if ($r.Exit -eq 0 -and $r.Text -match 'end: stage 7 done, no freeze') { Result $t 'PASS' "10 s over DMA $($need['sb'])" }
        else { Fail-Card $t $r 'sb-step-test 7 did not pass'; return }
    }
    if ($kinds.Count -lt 2) { return }
    # DMA 5: only a card whose mixer takes it (CT2230) and with the 16-bit part of the slot
    $r = Ctl @('dma16-test', 'check')
    if (-not $DryRun -and $r.Text -match 'DMA16 CHECK: (CARD HAS NO CHANNEL 5|DRQ5 NOT QUIET)') {
        Compare-Known '16-bit DMA' 'sb.dma16' 'none' $(if ($Matches[1] -like 'CARD*') { 'the card has no 16-bit channel' } else { 'the slot has no DRQ5 (an 8-bit slot, or a bad contact)' })
        return
    }
    if (-not $DryRun -and ($r.Exit -ne 0 -or $r.Text -notmatch 'DMA16 CHECK: PASS')) { Fail-Card '16-bit DMA' $r 'dma16-test check did not pass'; return }
    $r = Ctl @('dma16-test', 'record', 'heard=high')    # words, as measured on 2026-12-29
    if ($DryRun) { return }
    if ($r.Exit -eq 0 -and $r.Text -match 'DMA16 RECORD: PASS') { Compare-Known '16-bit DMA' 'sb.dma16' 'DMA 5' '4096 words recorded over DMA 5, each in its place' }
    else { Fail-Card '16-bit DMA' $r 'dma16-test record did not pass' }
}
function Test-Scsi {
    $r = Ctl (@('scsi-test') + @(if ($ScsiPort) { '0x{0:x}' -f $ScsiPort }))
    if ($DryRun) { return }
    if ($r.Exit -ne 0 -or $r.Text -notmatch 'RESULT: PASS: the card works, and (\d+) drive') {
        if ($r.Exit -eq 0) { Result 'SCSI card' 'FAIL' 'the card works, but no drive answers' } else { Fail-Card 'SCSI card' $r 'scsi-test did not pass' }
        return
    }
    $fast = $(if ($r.Text -match '(?m)^FAST MODE: (.+)$') { $Matches[1].Trim() } else { 'not tried' })
    if ($r.Text -match '(?m)^card at ([0-9A-F]+)h .*: a 5380') { Log "    the SCSI card is at $($Matches[1])h" }
    Compare-Known 'SCSI card' 'scsi.fast' ($fast -replace ' \(writing is tried.*$', '') "bus lines good, disk read the same each time, fast mode: $fast"
}
# Last, so that the SCSI card is awake next to it.
function Test-Midi {
    $r = Ctl @('pgus-test', 'midi')
    if ($DryRun) { return }
    if ($r.Exit -eq 0 -and $r.Text -match 'RESULT: PASS') { Compare-Known 'PicoGUS MIDI' 'pgus.midi' 'works' 'port 330h answers and took every note'; return }
    $none = $(if ($r.Text -match 'this is not only MIDI') { 'not tested: the SCSI card is at 320h and covers 330h' }
              elseif ($r.Text -match 'no PicoGUS answers|nothing answers at 330h|switched off in the card') { 'no MIDI port answers' } else { '' })
    if ($none -and $all -and -not $known.ContainsKey('pgus.midi')) { Result 'PicoGUS MIDI' 'SKIP' $none; return }
    if ($none) { Result 'PicoGUS MIDI' 'FAIL' $none; return }
    Fail-Card 'PicoGUS MIDI' $r 'pgus-test midi did not pass'
}
# Another card has the port: the SCSI test has to say so and write nothing there.  The
# tests of the other cards after this show whether they noticed anything.
function Test-Refuse([int]$Port) {
    $r = Ctl @('scsi-test', ('0x{0:x}' -f $Port))
    if ($DryRun) { return }
    $t = 'SCSI kept off {0:X}h' -f $Port
    if ($r.Exit -eq 2 -and $r.Text -match 'RESULT: NOT STARTED: another card has that port') {
        Result $t 'PASS' $(if ($r.Text -match '(?m)^[0-9A-F]+h is taken by (.+)$') { "refused, nothing written there: $($Matches[1].Trim())" } else { 'refused, nothing written there' })
    } elseif ($r.Exit -eq 2) { Result $t 'FAIL' "refused for another reason: $(@($r.Lines | Where-Object { $_ -match '^RESULT: ' }) | Select-Object -Last 1)" }
    else { Fail-Card $t $r 'the SCSI card was put on a port that another card should have' }
}
# The IDE port of a Sound Blaster.  Reads only.
function Test-Ide {
    $r = Ctl @('ide-test')
    if ($DryRun) { return }
    if ($r.Exit -eq 0 -and $r.Text -match 'RESULT: PASS: .*and (\d+) drive') { Compare-Known 'IDE port' 'ide' 'works' "$($Matches[1]) drive(s) read, all 16 data lines good"; return }
    if ($r.Text -match 'RESULT: FAIL: no drive found' -and -not $known.ContainsKey('ide')) { Result 'IDE port' 'SKIP' 'no drive is connected to it'; return }
    if ($r.Exit -eq 2) { Result 'IDE port' 'FAIL' ("$(@($r.Lines | Where-Object { $_ -match '^RESULT: ' }) | Select-Object -Last 1)" -replace '^RESULT: ', ''); return }
    Fail-Card 'IDE port' $r 'ide-test did not pass'
}
function Test-Modem {
    $r = Ctl @('modem-test')
    if ($DryRun) { return }
    if ($r.Exit -eq 0 -and $r.Text -match 'RESULT: PASS') { Compare-Known 'modem' 'modem' 'works' 'its serial port and AT commands work'; return }
    if ($r.Text -match 'RESULT: FAIL: no serial port answers') {
        if ('modem' -in $Optional) { Result 'modem' 'SKIP' 'does not answer; the set has it with a ?' } else { Result 'modem' 'FAIL' 'no serial port answers' }
        return
    }
    Fail-Card 'modem' $r 'modem-test did not pass'
}
function Test-Io {
    $r = Ctl @('io-test')
    if ($DryRun) { return }
    if ($r.Exit -eq 0 -and $r.Text -match 'RESULT: (PASS.*)') { Compare-Known 'multi-I/O card' 'io' ($Matches[1].Trim()) $Matches[1].Trim() }
    else { Fail-Card 'multi-I/O card' $r 'io-test did not pass' }
}
# A card with a BIOS: found where it should be, checksum right, the same twice.  Reads only.
# A SerdaVision that is a CGA, Hercules, MDA or Tandy card has no BIOS.
# Is card memory below 1 MB in this boot?  Then what is open: @(first, last)
function Get-LowRange {
    if ($DryRun -or (Get-IsaMark $isa $boot) -ne 'all-low') { return $null }
    $m = [regex]::Matches((Ctl @('mem-scan')).Text, '(?m)^([0-9A-F]{5})-([0-9A-F]{5})\s+\d+ KB  (.*)$')
    if (-not $m.Count) { return $null }
    $rom = @($m | Where-Object { $_.Groups[3].Value -like 'card BIOS*' } | ForEach-Object { [Convert]::ToInt32($_.Groups[1].Value, 16) })
    return [pscustomobject]@{ First = [Convert]::ToInt32($m[0].Groups[1].Value, 16); Last = [Convert]::ToInt32($m[$m.Count - 1].Groups[2].Value, 16); Rom = $rom }
}
function Test-Video {
    $o = Get-LowRange
    if ($o -and $o.First -gt 0xC0000) { Result 'video card' 'PASS' ('answers at its ports. Its memory was not tested: this PC keeps C0000h to itself, only {0:X5}-{1:X5} goes to the cards' -f $o.First, $o.Last); return }
    Test-Bios 'video card' 'video' 0xC0000 0xC7FFF $true
}
# The PicoMEM keeps one byte for tests at 4001h of its memory.  Its command 0Bh puts a value there from
# inside and gives back what was there, so a write and a read are each checked by the other way.
function Swap-PicoByte([int]$p, [int]$v) {
    $null = Ctl @('out', ('0x{0:X}' -f ($p + 1)), '1', "$v")
    $null = Ctl @('in', ('0x{0:X}' -f ($p + 1)), '1')
    $null = Ctl @('out', ('0x{0:X}' -f $p), '1', '11')
    for ($n = 0; $n -lt 20; $n++) {
        $r = Ctl @('in', ('0x{0:X}' -f $p), '1')
        if ($r.Exit -ne 0 -or $r.Text -notmatch '=0x([0-9a-f]+)') { return -1 }
        $s = [Convert]::ToInt32($Matches[1], 16)
        if ($s -eq 1) { continue }
        if ($s -ne 0) { return -1 }
        $r = Ctl @('in', ('0x{0:X}' -f ($p + 1)), '1')
        if ($r.Exit -eq 0 -and $r.Text -match '=0x([0-9a-f]+)') { return [Convert]::ToInt32($Matches[1], 16) }
        return -1
    }
    return -1
}
function Test-PicoMem {
    if ($DryRun) { Log '> it8888ctl mem-scan, then bytes in and out of its RAM'; return }
    $o = Get-LowRange
    if (-not $o) { Result 'PicoMEM' 'SKIP' 'answers at its ports. Its memory needs a boot set up with `low`: power off at the wall for 30 s, then -Card picomem or a set with it'; return }
    # its BIOS is where it was set to be (D0000h, or BIOS in config.txt), its RAM 16 KB above
    $rom = @($o.Rom | Where-Object { $_ -ge 0xC8000 }) | Select-Object -First 1
    $at = $(if ($rom) { $rom } else { 0xD0000 }) + 0x4001
    if ($at -lt $o.First -or $at -gt $o.Last) { Result 'PicoMEM' 'SKIP' ('answers at its ports. Its RAM at {0:X5}h is not in the part this PC passes to the cards, {1:X5}-{2:X5}' -f ($at - 1), $o.First, $o.Last); return }
    $p = $isa.Base + 0x6A0                # 2A0h as the setup opens it
    $keep = Swap-PicoByte $p 0x5A
    if ($keep -lt 0) { Result 'PicoMEM' 'FAIL' 'answers at its ports, but its command 0Bh did not finish'; return }
    $rd = 0; $wr = 0; $vals = 0xA5, 0x3C, 0xC3
    foreach ($v in $vals) {
        $q = Ctl @('mem-read', ('0x{0:X5}' -f $at), ('0x{0:X5}' -f $at))
        if ($q.Exit -ne 0) { Fail-Card 'PicoMEM' $q 'mem-read did not pass'; return }
        if ($q.Text -match ('(?m)^{0:X5}: 5A' -f $at)) { $rd++ }
        $q = Ctl @('mem-write', ('0x{0:X5}' -f $at), "$v")
        if ($q.Exit -notin 0, 1) { Fail-Card 'PicoMEM' $q 'mem-write did not pass'; return }
        if ((Swap-PicoByte $p 0x5A) -eq $v) { $wr++ }
    }
    $null = Swap-PicoByte $p $keep
    if ($rd -ne 3 -or $wr -ne 3) { Result 'PicoMEM' 'FAIL' ('answers at its ports. Its RAM at {0:X5}h: {1} of 3 reads right, {2} of 3 writes arrived' -f ($at - 1), $rd, $wr); return }
    if ($rom) { Result 'PicoMEM RAM' 'PASS' ('{0:X5}h, 3 reads and 3 writes right' -f ($at - 1)); Test-Bios 'PicoMEM BIOS' 'picomem' $rom ($rom + 0x3FFF) $false; return }
    Result 'PicoMEM' 'PASS' ('RAM at {0:X5}h, 3 reads and 3 writes right. Its BIOS is not in the part this PC passes to the cards, {1:X5}-{2:X5}' -f ($at - 1), $o.First, $o.Last)
}
function Test-Bios([string]$Name, [string]$Key, [int]$First, [int]$Last, [bool]$MayMiss) {
    $a = @(('0x{0:x5}' -f $First), ('0x{0:x5}' -f $Last))
    $r = Ctl (@('mem-scan') + $a)
    if ($DryRun) { $null = Ctl (@('mem-read') + $a + "out=$Key-1.bin"); $null = Ctl (@('mem-read') + $a + "out=$Key-2.bin"); return }
    if ($r.Exit -ne 0) { Fail-Card $Name $r 'mem-scan did not pass'; return }
    if ($r.Text -notmatch ('(?m)^{0:X5}-.*card BIOS, (\d+) bytes, checksum (OK|WRONG)' -f $First)) {
        # the setup says which type it is; run again in the same boot it only lists the cards
        $type = $(if ($MayMiss) { (Ctl (@('setup') + @(if ($Setup -in 'scsi', 'disks') { $Setup }))).Text } else { '' })
        if ($MayMiss -and $type -match '(?m)^video card: ' -and $type -notmatch '(?m)^video card: VGA') { Result $Name 'PASS' 'answers; it has no BIOS, as a CGA, Hercules, MDA or Tandy type'; return }
        if ($r.Text -match 'card BIOS|something answers') { Result $Name 'FAIL' ('answers at its ports and in memory, but there is no BIOS at {0:X5}h' -f $First) }
        elseif ($MayMiss) { Result $Name 'SKIP' 'answers at its ports. Its memory reads nothing (FF), as an 8-bit card does in a boot set up without `low`. With a 16-bit card it is a fault' }
        else { Result $Name 'FAIL' 'answers at its ports, but its memory reads nothing (FF)' }
        return
    }
    $n = [int]$Matches[1]
    if ($Matches[2] -ne 'OK') { Result $Name 'FAIL' "its BIOS ($n bytes) has a wrong checksum: a bad read, or a contact"; return }
    $h = @(foreach ($i in 1, 2) {
        $f = "$Key-$i.bin"
        $q = Ctl @('mem-read', $a[0], ('0x{0:x5}' -f ($First + $n - 1)), "out=$f")
        if ($q.Exit -ne 0) { Fail-Card $Name $q 'mem-read did not pass'; return }
        (Get-FileHash (Join-Path $runDir $f) -Algorithm SHA256).Hash
    })
    if ($h.Count -ne 2) { return }
    if ($h[0] -ne $h[1]) { Result $Name 'FAIL' 'its BIOS read differently the second time'; return }
    Compare-Known $Name "bios.$Key" $h[0] ('BIOS at {0:X5}h, {1} KB, checksum right, the same twice' -f $First, [int]($n / 1024))
}
# Both at once: sound uploads and port accesses while the floppy reads.
function Test-Both {
    if ($NoImage) { Result 'floppy and GUS at once' 'SKIP' '-NoImage'; return }
    if (-not $DryRun -and ($Accept -or $WriteTest -or -not $known.ContainsKey("image.$Disk.$Geometry"))) {
        Result 'floppy and GUS at once' 'SKIP' "needs a known-good image of disk '$Disk', saved by an earlier run with -Accept, and no -WriteTest"; return
    }
    $a = @('-Disk', $Disk, '-Geometry', $Geometry)
    if ($Slot) { $a += @('-Slot', $Slot) }
    $r = Script-Run (Join-Path $here 'one_card.ps1') $a
    if ($DryRun) { return }
    if ($r.Exit -eq 0 -and $r.Text -match '(?m)^PASS\s+PicoGUS DMA uploads\s+(\d+)') { Result 'floppy and GUS at once' 'PASS' "$($Matches[1]) uploads during a whole disk, image same as known-good" }
    else { Fail-Card 'floppy and GUS at once' $r 'one_card.ps1 did not pass' }
}
$order = @($(if ($all) { @('fdc', 'gus', 'ne2k', 'sb', 'video', 'picomem', 'scsi', 'midi' | Where-Object { $run -contains $_ }) } else { $run }))
if (-not $Setup -and $order -contains 'fdc' -and $order -contains 'gus' -and $order -notcontains 'fdc+gus') {     # after the later of the two
    $at = [Math]::Max([array]::IndexOf($order, 'fdc'), [array]::IndexOf($order, 'gus'))
    $order = @($order[0..$at]) + 'fdc+gus' + @($order | Select-Object -Skip ($at + 1))
}
foreach ($p in $Refuse) { if (-not $script:stopped) { Test-Refuse $p } }
foreach ($t in $order) {
    if ($script:stopped) { break }
    switch ($t) {
        'fdc'     { Test-Fdc }
        'gus'     { Test-Gus }
        'fdc+gus' { Test-Both }
        'ne2k'    { Test-Ne2k }
        'sb'      { Test-Sb }
        'ide'     { Test-Ide }
        'scsi'    { Test-Scsi }
        'midi'    { Test-Midi }
        'modem'   { Test-Modem }
        'io'      { Test-Io }
        'video'   { Test-Video }
        'picomem' { Test-PicoMem }
        default   { if (-not $DryRun) { Result $t 'PASS' 'answers; this run has no further test for it' } }
    }
}

if ($Tla -and $DryRun) { Log '> tla.ps1 status, stop if no trigger came, then pull slot 1 and slot 3 into the run''s folder' }
elseif ($Tla -and $tlaRun.Armed) { Stop-TlaRun }

# ---- 5. driver counters since the start ----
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
if ($Tla -and $tlaRun.Ready) { $null = Save-TlaRun $runDir }
Log "logs: $runDir"
if ($failed) { Log "RESULT: FAIL ($failed)"; exit 1 }
Log "RESULT: PASS$(if ($new -and -not $Accept) { " ($new without a known-good value yet: -Accept saves them)" })"
exit 0
