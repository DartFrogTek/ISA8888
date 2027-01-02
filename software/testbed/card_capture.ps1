# card_capture.ps1: one ISA card alone, with a capture of both buses for each operation (2027-01-01).
#
#   .\card_capture.ps1 -Card picomem -Board a -DryRun    # print the steps, touch nothing
#   .\card_capture.ps1 -Card picomem -Board a            # the whole card
#   .\card_capture.ps1 -Card picomem -Board a -Ops memr,memw    # only these
#   .\card_capture.ps1 -Collect                          # after a freeze and reboot: save what the TLA still has
#   .\card_capture.ps1 -Check <run folder>               # check a saved run again.  No card, no TLA
#   .\card_capture.ps1 -Report                           # which card has shown which operation
#
# For each operation in card_captures.psd1: load its trigger on the TLA714, start, run the
# test, save tla-isa.csv and tla-pci.csv, check them (tla\tla_check.ps1).
# What you do on the TLA first, and in which order to take the cards: docs\isa8888\card-captures.md.
#
# One card, in the TLA714 ISA probe card, in an ISA8888 in the PCI probe card.  No backplane and
# no male-to-male adapter: a fault in those looks like a fault of the card.
#
# Order of a run: a PCI configuration read (only in a boot that had no card setup yet), then
# regress.ps1 -Card <card> without a capture, then the operations.  After an operation that
# failed on the hardware nothing else runs.
#
# Runs: regress\captures\<time>-<card>-<board>\, not in git.  Exit code: 0 pass, 1 failed, 2 not run.

param(
    [string]$Card = '',
    [string]$Board = '',              # which ISA8888 this is: your own name for it, letters, digits and -
    [string]$Slot = '',               # which ISA8888 when there are several, as in regress.ps1
    [string[]]$Ops = @(),             # only these operations, in the order of the plan
    [string]$Disk = 'default',        # floppy: as in regress.ps1
    [ValidateSet('360k', '360k-250', '320k', '320k-250', '1200k')][string]$Geometry = '360k',
    [switch]$WriteTest,               # floppy: also the DMA write.  DESTROYS cylinder 39, head 1
    [switch]$Reset,                   # also capture RESETDRV: recover.ps1 -Test, resets the slot three times, at the end
    [switch]$NoRegress,               # leave out regress.ps1 -Card <card>: it passed in this boot already
    [switch]$Manual,                  # load the triggers by hand on the TLA; the script waits for Enter each time
    [switch]$Accept,                  # save the measured times as known-good, if all passed
    [int]$TlaSamples = 65536,         # of LA 2 (PCI), 0 = all (about 10 minutes for each operation)
    [switch]$Collect,
    [string]$Check = '',
    [switch]$Report,
    [switch]$DryRun
)
$ErrorActionPreference = 'Stop'
$here  = Split-Path -Parent $MyInvocation.MyCommand.Path
$vdma  = Join-Path $here '..\drivers\windows\win10-kmdf\it8888vdma'
$ctl   = Join-Path $vdma 'dist\Debug_x64\it8888ctl.exe'
$tests = Join-Path $vdma 'tests'
$psExe = (Get-Process -Id $PID).Path
$runs  = Join-Path $here 'regress\captures'
$goodFile = Join-Path $here "regress\known-good\$([Environment]::MachineName).captures.json"
$plan  = Import-PowerShellDataFile (Join-Path $here 'card_captures.psd1')

function Quit([string]$why) { Write-Host $why; Write-Host 'NOT RUN'; exit 2 }
$script:log = ''
function Log([string]$s) { Write-Host $s; if ($script:log) { Add-Content -LiteralPath $script:log -Value $s -Encoding UTF8 } }
. (Join-Path $here 'tla\tla_check.ps1')
. (Join-Path $here 'tla\tla_run.ps1')
$tlaRun.Samples = $TlaSamples

# ---- which card has shown what ----
if ($Report) {
    $all = @(Get-ChildItem $runs -Filter result.json -Recurse -ErrorAction SilentlyContinue | Sort-Object FullName | ForEach-Object { Get-Content -LiteralPath $_.FullName -Raw | ConvertFrom-Json })
    if (-not $all.Count) { Quit "No runs in $runs." }
    $last = @{}                       # the newest one of each card, board and operation
    foreach ($x in $all) { $k = "$($x.Card)|$($x.Board)|$($x.Op)"; if ($x.Status -ne 'SKIP' -or -not $last.ContainsKey($k)) { $last[$k] = $x } }
    $out = @('# Captured operations', '', "Made by ``card_capture.ps1 -Report`` on $(Get-Date -Format 'yyyy-MM-dd'). The newest run of each operation counts.", '', '| Card | Board | Operation | Result | Date |', '| --- | --- | --- | --- | --- |')
    foreach ($c in $plan.Order) {
        $boards = @($last.Values | Where-Object { $_.Card -eq $c } | ForEach-Object { $_.Board } | Sort-Object -Unique)
        if (-not $boards.Count) { $out += "| $($plan.Cards[$c].Name) | | | not captured yet | |"; continue }
        foreach ($b in $boards) {
            foreach ($o in @($plan.Board) + @($plan.Cards[$c].Ops) + @(@{ Id = 'reset'; What = 'RESETDRV' })) {
                $x = $last["$c|$b|$($o.Id)"]
                $out += "| $($plan.Cards[$c].Name) | $b | $($o.What) | $(if ($x) { $x.Status } else { 'not captured yet' }) | $(if ($x) { $x.Time }) |"
            }
        }
    }
    $f = Join-Path $runs 'report.md'
    $out | Set-Content -LiteralPath $f -Encoding UTF8
    $out | Select-Object -Skip 4 | ForEach-Object { Write-Host $_ }
    Write-Host "saved: $f"
    exit 0
}

# ---- one operation's files: check them, compare with known-good, write check.txt and result.json ----
$known = @{}
if (Test-Path -LiteralPath $goodFile) { (Get-Content -LiteralPath $goodFile -Raw | ConvertFrom-Json).PSObject.Properties | ForEach-Object { $known[$_.Name] = $_.Value } }
$measured = @{}
$results = New-Object System.Collections.Generic.List[object]

function Save-OpResult([string]$dir, [hashtable]$op, [string]$card, [string]$board, [string]$status, [string]$detail, $crystal) {
    $time = Get-Date -Format 'yyyy-MM-dd HH:mm'
    $f = $(if ($dir) { Join-Path $dir 'result.json' })
    if ($Check -and $f -and (Test-Path -LiteralPath $f)) { $time = (Get-Content -LiteralPath $f -Raw | ConvertFrom-Json).Time }      # when it ran, not when it was checked
    $x = [pscustomobject]@{ Card = $card; Board = $board; Op = $op.Id; What = $op.What; Trigger = $op.Trigger; Status = $status; Detail = $detail; Crystal = $crystal; Time = "$time" }
    if ($dir) { $x | ConvertTo-Json | Set-Content -LiteralPath $f -Encoding UTF8 }
    $results.Add($x)
    Log ("[{0}] {1}: {2}" -f $status, $op.Id, $detail)
}
# The checker's view of one folder.  $ranWhy: what was wrong with the test itself, '' = nothing.
function Test-OpFolder([string]$dir, [hashtable]$op, [string]$card, [string]$board, [string]$ranWhy) {
    $f = @('tla-isa.csv', 'tla-pci.csv' | ForEach-Object { $p = Join-Path $dir $_; if (Test-Path -LiteralPath $p) { $p } else { '' } })
    if (-not ($f[0] -and $f[1])) {
        Save-OpResult $dir $op $card $board 'FAIL' "$(if ($ranWhy) { "$ranWhy; " })no capture of $(if (-not $f[0] -and -not $f[1]) { 'either bus' } elseif ($f[0]) { 'PCI' } else { 'ISA' })" $null; return
    }
    $r = Test-TlaCapture $f[0] $f[1] $op.Expect
    $text = @(Format-TlaCheck $r)
    foreach ($k in $r.Numbers.Keys) {
        $key = "$card.$($op.Id).$k"; $measured[$key] = $r.Numbers[$k]
        if ($known.ContainsKey($key) -and [Math]::Abs($known[$key] - $r.Numbers[$k]) -gt 35) { $text += 'NOTE: {0} is {1:0} ns, known-good is {2:0}' -f $k, $r.Numbers[$k], $known[$key] }      # one PCI clock and a sample
    }
    $text | Set-Content -LiteralPath (Join-Path $dir 'check.txt') -Encoding UTF8
    foreach ($l in $text) { Log "    $l" }
    $why = @($ranWhy) + @($r.Bad) | Where-Object { $_ }
    $n = @($text | Where-Object { $_ -like 'NOTE: *' }).Count
    $status = $(if ($why) { 'FAIL' } else { 'PASS' })
    Save-OpResult $dir $op $card $board $status $(if ($why) { @($why) -join '; ' } else { "$($op.What)$(if ($n) { ", $n note(s)" })" }) $r.Crystal
}
function Get-Op([string]$card, [string]$id) {
    if ($id -eq 'reset') { return @{ Id = 'reset'; Trigger = 'isa-reset'; Expect = @{ Edge = 'RESETDRV' }; What = 'RESETDRV' } }
    return (@($plan.Board) + @($plan.Cards[$card].Ops) | Where-Object { $_.Id -eq $id } | Select-Object -First 1)
}
function Write-Summary {
    Log ''
    foreach ($x in $results) { Log ('{0,-5} {1,-10} {2}' -f $x.Status, $x.Op, $x.Detail) }
    return @($results | Where-Object { $_.Status -eq 'FAIL' }).Count
}

# ---- a saved run again ----
if ($Check) {
    $d = @($Check, (Join-Path $runs $Check) | Where-Object { Test-Path -LiteralPath $_ -PathType Container }) | Select-Object -First 1
    if (-not $d) { Quit "No folder $Check." }
    foreach ($o in @(Get-ChildItem -LiteralPath $d -Directory | Sort-Object Name)) {
        $i = Join-Path $o.FullName 'op.json'
        if (-not (Test-Path -LiteralPath $i)) { continue }
        $x = Get-Content -LiteralPath $i -Raw | ConvertFrom-Json
        $op = Get-Op $x.Card $x.Op
        if (-not $op) { Log "$($o.Name): operation $($x.Op) is not in the plan any more"; continue }
        Log "--- $($x.Op)"
        # the result of the test itself stays as it was
        Test-OpFolder $o.FullName $op $x.Card $x.Board "$($x.RanWhy)"
    }
    if (-not $results.Count) { Quit "No operations in $d." }
    exit $(if ((Write-Summary)) { 1 } else { 0 })
}

# ---- after a freeze ----
if ($Collect) {
    $w = @(Get-ChildItem $runs -Filter tla-started.txt -Recurse -ErrorAction SilentlyContinue | Sort-Object FullName) | Select-Object -Last 1
    if (-not $w) { Quit "No run with a capture in $runs." }
    $dir = $w.DirectoryName
    if (Test-Path -LiteralPath (Join-Path $dir 'tla-isa.csv')) { Quit "The last operation, $dir, has its capture already." }
    $script:log = Join-Path (Split-Path -Parent $dir) 'run.log'
    $x = Get-Content -LiteralPath (Join-Path $dir 'op.json') -Raw | ConvertFrom-Json
    Log "=== TLA collected $(Get-Date -Format 'yyyy-MM-dd HH:mm:ss') into $dir ==="
    Stop-TlaRun 'when it was collected'
    if (-not $tlaRun.Ready) { Write-Host 'NOT RUN'; exit 2 }
    $null = Save-TlaRun $dir
    $x.RanWhy = 'the PC froze or the run was broken off'
    $x | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $dir 'op.json') -Encoding UTF8
    Test-OpFolder $dir (Get-Op $x.Card $x.Op) $x.Card $x.Board $x.RanWhy
    exit 1
}

# ---- a run ----
$Card = $Card.Trim().ToLower(); $Board = $Board.Trim().ToLower()
if (-not $plan.Cards.ContainsKey($Card)) { Quit "-Card is one of: $($plan.Order -join ', ')." }
if ($Board -notmatch '^[a-z0-9-]{1,20}$') { Quit '-Board: a name for the ISA8888 that is in the PC, so that the two are not mixed up, e.g. -Board a. Letters, digits and - only.' }
if ($Disk -notmatch '^[A-Za-z0-9_-]+$') { Quit '-Disk: letters, digits, - and _ only.' }
if ($WriteTest -and $Card -ne 'fdc') { Quit '-WriteTest is for the floppy.' }
if ($WriteTest -and -not $PSBoundParameters.ContainsKey('Disk')) { Quit '-WriteTest destroys a track: name the scratch disk with -Disk.' }
$Ops = @($Ops | ForEach-Object { $_ -split ',' } | ForEach-Object { $_.Trim().ToLower() } | Where-Object { $_ })
$ids = @($plan.Board + $plan.Cards[$Card].Ops | ForEach-Object { $_.Id })
$odd = @($Ops | Where-Object { $_ -notin $ids }); if ($odd.Count) { Quit "-Ops $($odd -join ','): $Card has $($ids -join ', ')." }
function Test-Wanted([hashtable]$op) { -not $Ops.Count -or $op.Id -in $Ops }
foreach ($p in @($(if (-not $DryRun) { $ctl }), $tests | Where-Object { $_ })) { if (-not (Test-Path $p)) { Quit "MISSING: $p" } }
. (Join-Path $tests 'card_pick.ps1')
$isa = New-IsaCard; $boot = ''; $fresh = $true

$runDir = ''
if (-not $DryRun) {
    $me = New-Object Security.Principal.WindowsPrincipal([Security.Principal.WindowsIdentity]::GetCurrent())
    if (-not $me.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) { Quit 'Run this in an elevated PowerShell (Run as administrator).' }
    if (Get-Process dosbox-x, it8888ctl -ErrorAction SilentlyContinue) { Quit 'Close DOSBox-X and it8888ctl first (the driver allows one user at a time).' }
    $isa = Select-IsaCard $ctl $Slot
    if (-not $isa.Ok) { Quit $isa.Why }
    $no = Protect-IsaCard $ctl $isa; if ($no) { Quit $no }
    $ev = Get-WinEvent -FilterHashtable @{LogName='System'; ProviderName='Microsoft-Windows-Kernel-Boot'; Id=27} -MaxEvents 1 -ErrorAction SilentlyContinue
    if ($ev) { $boot = $ev.TimeCreated.ToString('o'); $bootType = [int]$ev.Properties[0].Value }
    else { $boot = (Get-CimInstance Win32_OperatingSystem).LastBootUpTime.ToString('o'); $bootType = -1 }
    $no = Test-IsaResume $ctl $isa $bootType; if ($no) { Quit $no }
    $fresh = -not (Get-IsaMark $isa $boot)
    # without the TLA there is nothing to do here
    $s = Get-TlaStatus
    if (-not $s) { Quit "The TLA does not answer: $($tlaRun.Why)" }
    if ($s -eq 'running') { Quit 'The TLA is busy with a capture. Stop it there, or with tla\tla.ps1 stop.' }
    $runDir = (New-Item -ItemType Directory -Force (Join-Path $runs "$(Get-Date -Format 'yyyyMMdd-HHmmss')-$Card-$Board")).FullName
    $script:log = Join-Path $runDir 'run.log'
}
Log "=== $($plan.Cards[$Card].Name) alone, board $Board$(if ($DryRun) { ' (DRY RUN)' }) $(Get-Date -Format 'yyyy-MM-dd HH:mm:ss') ==="
if ($isa.Text) { Log $isa.Text }

function Invoke-Logged([string]$exe, [string[]]$a, [string]$in) {
    $ErrorActionPreference = 'Continue'      # Windows PowerShell 5.1: stderr of a native program is no error here
    $lines = New-Object System.Collections.Generic.List[string]
    Push-Location $in                        # it8888ctl puts its own logs in the current folder
    try {
        & $exe @a 2>&1 | ForEach-Object {
            $s = $(if ($_ -is [System.Management.Automation.ErrorRecord]) { $_.Exception.Message } else { "$_" })
            $lines.Add($s); Log "    $s"
        }
        $code = $LASTEXITCODE
    } finally { Pop-Location }
    return [pscustomobject]@{ Exit = $code; Text = ($lines -join "`n") }
}
function Invoke-Script([string]$path, [string[]]$a, [string]$in) { Invoke-Logged $psExe (@('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', $path) + $a) $in }
function Expand-Run([hashtable]$op) { "$($op.Run)".Replace('{disk}', $Geometry).Replace('{sb16}', $script:sb16).Replace('{mem}', $script:mem).Trim() }
function Invoke-Op([hashtable]$op, [string]$in) {
    $w = @((Expand-Run $op) -split '\s+' | Where-Object { $_ })
    $more = @($w | Select-Object -Skip 1)
    if ($w[0] -eq 'recover.ps1') { return (Invoke-Script (Join-Path $here 'recover.ps1') ($more + @(if ($Slot) { '-Slot', $Slot })) $in) }
    if ($w[0] -like '*.ps1') { return (Invoke-Script (Resolve-Path (Join-Path $tests $w[0])).Path $more $in) }
    return (Invoke-Logged (Resolve-Path $ctl).Path $w $in)
}

# The trigger: by the script, or by hand where that does not work.
$script:byHand = [bool]$Manual
$script:loaded = ''
function Set-Trigger([string]$name) {
    if ($script:loaded -eq $name) { return $true }      # the last one is still in it
    if (-not $script:byHand) {
        $r = Invoke-TlaTool @('load', $name) ($tlaRun.Wait + 130)
        if ($r.Ok) { Log "TLA: loaded $name"; $script:loaded = $name; return $true }
        $hint = $(if ($r.Why -match 'unknown command') { ' The helper on the TLA is an old one: download it again (tla\README.md).' })
        Log "TLA: could not load ${name}: $($r.Why)$hint"
        if (-not $r.Why -or $r.Why -match 'No contact|no end after') { return $false }
        if ($r.Why -match 'LoadSystem|unknown command') { Log 'TLA: from now on by hand'; $script:byHand = $true }
    }
    if ((Read-Host "On the TLA: File, Load System, triggers\$name.tla. Then press Enter here, or type skip") -match '^\s*skip') { return $false }
    $script:loaded = $name
    return $true
}

$script:stopped = $false
$script:mem = '0xD4001'; $script:sb16 = 'sb16=1'; $script:dsp = 4
# One operation.  Sets $script:stopped after a fault on the hardware.
function Start-Op([hashtable]$op) {
    if ($script:stopped -or -not (Test-Wanted $op)) { return }
    $skip = ''
    if ($op.Needs -eq 'write' -and -not $WriteTest) { $skip = 'needs -WriteTest and a scratch disk' }
    if ($op.Needs -eq 'dsp4' -and $script:dsp -lt 4) { $skip = 'the card is no Sound Blaster 16' }
    if ($op.Needs -eq 'irq' -and -not $skip -and -not $DryRun -and $script:irqWhy) { $skip = $script:irqWhy }
    Log "--- $($op.Id): $($op.What)"
    if ($skip) { Save-OpResult '' $op $Card $Board 'SKIP' $skip $null; return }
    if ($DryRun) {
        Log "> tla.ps1 load $($op.Trigger)"; Log '> tla.ps1 start'
        Log "> $(if ($op.Run -notlike '*.ps1*') { 'it8888ctl ' })$(Expand-Run $op)"
        Log '> tla.ps1 status, stop if no trigger came, pull slot 1 and slot 3, check'
        return
    }
    $dir = (New-Item -ItemType Directory -Force (Join-Path $runDir ('{0:00}-{1}' -f $results.Count, $op.Id))).FullName
    $info = [pscustomobject]@{ Card = $Card; Board = $Board; Op = $op.Id; RanWhy = '' }
    $info | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $dir 'op.json') -Encoding UTF8
    if (-not (Set-Trigger $op.Trigger)) { Save-OpResult $dir $op $Card $Board 'SKIP' "the trigger $($op.Trigger) was not loaded" $null; return }
    $tlaRun.Armed = $false; $tlaRun.Ready = $false; $tlaRun.Stopped = $false; $tlaRun.Trigger = $op.Trigger
    Start-TlaRun $dir
    if (-not $tlaRun.Armed) { Save-OpResult $dir $op $Card $Board 'FAIL' 'the capture did not start' $null; return }
    Log "> $(Expand-Run $op)"
    $r = Invoke-Op $op $dir
    Stop-TlaRun
    if ($op.None -and $r.Text -match $op.None) { Save-OpResult $dir $op $Card $Board 'SKIP' "the card or the slot has no such part: $($Matches[0])" $null; return }
    $why = ''
    if ($r.Exit -ne 0) { $why = "the test ended with exit $($r.Exit)" }
    elseif ($op.Pass -and $r.Text -notmatch $op.Pass) { $why = 'the test did not say that it passed' }
    if ($op.Id -eq 'ior' -and $Card -eq 'sb' -and $r.Text -match 'DSP version (\d+)\.') { $script:dsp = [int]$Matches[1]; if ($script:dsp -lt 4) { $script:sb16 = '' } }
    $miss = ($tlaRun.Ready -and $tlaRun.Stopped)
    if ($why -and $op.Needs -ne 'irq') { $script:stopped = $true }
    $info.RanWhy = $(if ($miss) { @($why, 'the trigger never fired') -ne '' -join '; ' } else { $why })
    $info | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $dir 'op.json') -Encoding UTF8
    if ($tlaRun.Ready) { $null = Save-TlaRun $dir }
    Test-OpFolder $dir $op $Card $Board $info.RanWhy
    if ($script:stopped) { Log 'The test failed, so nothing else runs. Read its last lines above before you touch the card again.' }
}

# 1. before the card setup: after the first port access a configuration read can freeze the PC (ASM1083)
foreach ($o in $plan.Board) {
    if (-not (Test-Wanted $o)) { continue }
    if ($fresh) { Start-Op $o } else { Log "--- $($o.Id)"; Save-OpResult '' $o $Card $Board 'SKIP' 'only in a boot that had no card setup yet, and as the first thing in it' $null }
}
# 2. the card's own tests, which also set the boot up.  They say whether the card works at all
$more = @(if ($Slot) { '-Slot', $Slot })
if (-not $script:stopped -and -not $NoRegress) {
    $a = @('-Card', $Card) + $(if ($Card -eq 'fdc') { @('-Disk', $Disk, '-Geometry', $Geometry, '-NoImage') } else { @() }) + $more
    Log "> regress.ps1 $($a -join ' ')"
    if (-not $DryRun) {
        $r = Invoke-Script (Join-Path $here 'regress.ps1') $a $runDir
        if ($r.Exit -ne 0) { Log "RESULT: FAIL: regress.ps1 -Card $Card did not pass, so there was nothing to capture"; exit 1 }
    }
}
if (-not $script:stopped -and @($plan.Cards[$Card].Ops | Where-Object { Test-Wanted $_ }).Count) {
    $need = @(if ($Card -in 'fdc', 'gus', 'ne2k', 'sb', 'video', 'picomem', 'picogfx') { $Card })
    $u = Use-IsaSetup $ctl $isa $boot $need { param($x) Log $x } $(if ($runDir) { $runDir } else { $env:TEMP }) -DryRun:$DryRun -Scsi:($Card -eq 'scsi') -Low:($Card -eq 'picomem')
    if (-not $u.Ok) { Log "RESULT: FAIL: card setup: $($u.Why)"; exit 1 }
}
if (-not $script:stopped -and -not $DryRun) {
    if ($Card -eq 'picomem') {      # its RAM is 16 KB above its BIOS, which is at D0000h if it cannot be seen
        $t = (@(& $ctl mem-scan 2>&1 | ForEach-Object { "$_" }) -join "`n")
        $rom = @([regex]::Matches($t, '(?m)^([0-9A-F]{5})-[0-9A-F]{5}\s+\d+ KB  card BIOS') | ForEach-Object { [Convert]::ToInt32($_.Groups[1].Value, 16) } | Where-Object { $_ -ge 0xC8000 }) | Select-Object -First 1
        if ($rom) { $script:mem = '0x{0:X5}' -f ($rom + 0x4001) }
    }
    $script:irqWhy = ''
    if (@($plan.Cards[$Card].Ops | Where-Object { $_.Needs -eq 'irq' -and (Test-Wanted $_) }).Count) { $script:irqWhy = Enable-IsaIrq $ctl $isa { param($x) Log $x } }
}
# 3. the operations
foreach ($o in $plan.Cards[$Card].Ops) { Start-Op $o }
# 4. the reset, last: the card setup runs again after it
if ($Reset) {
    $o = Get-Op $Card 'reset'; $o.Run = 'recover.ps1 -Test'; $keep = $Ops; $Ops = @()
    Start-Op $o
    $Ops = $keep
}

if ($DryRun) { Write-Host '(dry run: nothing was run)'; exit 0 }
$failed = Write-Summary
if ($Accept -and $measured.Count) {
    if ($failed) { Log 'Measured times NOT saved as known-good: something failed.' }
    else {
        $null = New-Item -ItemType Directory -Force (Split-Path -Parent $goodFile)
        foreach ($k in $measured.Keys) { $known[$k] = $measured[$k] }
        $o = [ordered]@{}; foreach ($k in ($known.Keys | Sort-Object)) { $o[$k] = $known[$k] }
        $o | ConvertTo-Json | Set-Content -LiteralPath $goodFile -Encoding UTF8
        Log "Measured times saved as known-good: $goodFile"
    }
}
Log "logs: $runDir"
if ($failed) { Log "RESULT: FAIL ($failed)"; exit 1 }
$n = @($results | Where-Object { $_.Status -eq 'SKIP' }).Count
Log "RESULT: PASS$(if ($n) { " ($n skipped)" })"
exit 0
