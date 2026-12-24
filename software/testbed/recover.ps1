# recover.ps1: get the ISA8888 and its cards back without switching the PC off
# (2026-12-24).  Resets the slot, the IT8888 and the ISA bus, then does the card
# setup again and lists the cards that answer.
#
#   .\recover.ps1                  # after sleep, after a slow access, or when DMA was left running
#   .\recover.ps1 -Test            # does it work here?  Part 1: a healthy card, three times.
#                                  # Part 2: makes one access time out on purpose, then recovers.
#   .\recover.ps1 -Test -Part 1    # part 1 only
#   .\recover.ps1 -DryRun          # print the steps, touch nothing
#
# PART 2 CAN FREEZE THE PC (power button, then 30 s off at the wall).  It asks
# before it starts: save your work first.  It needs the ASM1083 adapter.
# Needs driver 0.6.  Elevated, DOSBox-X closed.  Also after
# hibernation or a Fast Startup, if the driver saw the power go.
# Every line of the log is on the disk before the step it names runs:
# regress\runs\<time>-recover\run.log.
#
# Exit code: 0 the cards answer again, 1 not, 2 not run.

param(
    [switch]$Test,
    [ValidateSet(0, 1, 2)][int]$Part = 0,
    [string]$Slot = '',               # which ISA8888 when there are several
    [switch]$DryRun
)
$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$vdma = Join-Path $here '..\drivers\windows\win10-kmdf\it8888vdma'
$ctl  = Join-Path $vdma 'dist\Debug_x64\it8888ctl.exe'
. (Join-Path (Join-Path $vdma 'tests') 'card_pick.ps1')

function Quit([string]$why) { Write-Host $why; Write-Host 'NOT RUN'; exit 2 }
$runDir = $null; $isa = $null; $boot = ''
if (-not $DryRun) {
    if (-not (Test-Path $ctl)) { Quit "MISSING: $ctl" }
    $ctl = (Resolve-Path $ctl).Path
    $me = New-Object Security.Principal.WindowsPrincipal([Security.Principal.WindowsIdentity]::GetCurrent())
    if (-not $me.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) { Quit 'Run this in an elevated PowerShell (Run as administrator).' }
    if (Get-Process dosbox-x, it8888ctl -ErrorAction SilentlyContinue) { Quit 'Close DOSBox-X and it8888ctl first.' }
    if (-not (Select-String -Path $ctl -SimpleMatch -Quiet 'recover [yes]')) { Quit "This it8888ctl.exe has no 'recover' command yet: build and install the current driver and tools (install_rebuild_it8888vdma_signed.ps1), then a full power-off." }
    $isa = Select-IsaCard $ctl $Slot; if (-not $isa.Ok) { Quit $isa.Why }
    $ev = Get-WinEvent -FilterHashtable @{LogName='System'; ProviderName='Microsoft-Windows-Kernel-Boot'; Id=27} -MaxEvents 1 -ErrorAction SilentlyContinue
    if ($ev) { $boot = $ev.TimeCreated.ToString('o'); $bootType = [int]$ev.Properties[0].Value }
    else { $boot = (Get-CimInstance Win32_OperatingSystem).LastBootUpTime.ToString('o'); $bootType = -1 }
    # after hibernation the driver must have seen the power go: that is what this script is for
    $no = Test-IsaResume $ctl $isa $bootType
    if ($no -and $no -notmatch 'recover\.ps1') { Quit $no }
    if ($no -and $Test) { Quit 'The test starts from a healthy card: run .\recover.ps1 first, without -Test.' }
    $runDir = Join-Path $here ("regress\runs\{0}-recover" -f (Get-Date -Format 'yyyyMMdd-HHmmss'))
    $null = New-Item -ItemType Directory -Force $runDir
    $runDir = (Resolve-Path $runDir).Path
}
# Straight to the disk: a freeze loses what Windows still holds in memory.
function Log([string]$s) {
    Write-Host $s
    if ($DryRun) { return }
    $f = New-Object System.IO.FileStream((Join-Path $runDir 'run.log'), [System.IO.FileMode]::Append, [System.IO.FileAccess]::Write, [System.IO.FileShare]::Read, 4096, [System.IO.FileOptions]::WriteThrough)
    try { $b = [Text.Encoding]::UTF8.GetBytes("$(Get-Date -Format 'HH:mm:ss.fff') $s`r`n"); $f.Write($b, 0, $b.Length); $f.Flush($true) } finally { $f.Dispose() }
}
function Ctl([string[]]$a) {
    $ErrorActionPreference = 'Continue'
    Log "> it8888ctl $($a -join ' ')"
    if ($DryRun) { return [pscustomobject]@{ Exit = 0; Text = '' } }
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
$off = 'Save your work, shut down, power off at the wall for 30 s, and boot.'
$script:failed = 0; $script:reset = $false; $script:kept = $false
function Result([string]$name, [bool]$ok, [string]$detail) {
    if ($DryRun) { return }
    if (-not $ok) { $script:failed++ }
    Log ('{0} {1,-26} {2}' -f $(if ($ok) { 'PASS ' } else { 'FAIL ' }), $name, $detail)
}
function Finish([int]$code, [string]$text) { Log $text; if ($runDir) { Log "logs: $runDir" }; exit $code }

# Recovery only.  The boot mark goes first: from here on the old setup is gone.
function Recover {
    if (-not $DryRun) { Set-IsaMark $isa $boot 'failed' }
    $r = Ctl @('recover', 'yes')
    if ($DryRun) { return $r }
    if ($r.Exit -eq 0) { $script:reset = $true; Remove-IsaMark $isa; Start-Sleep -Seconds 2 }   # the cards start up after the ISA reset
    return $r
}
# The card setup; returns the cards that answer as one text, $null = it failed.
function Setup {
    $script:kept = $false
    $u = Use-IsaSetup $ctl $isa $boot @() { param($s) Log $s; if ($s -match 'SETUP: ALREADY') { $script:kept = $true } } $runDir -DryRun:$DryRun
    if (-not $u.Ok) { Log $u.Why; return $null }
    if ($script:reset -and $script:kept) { Set-IsaMark $isa $boot 'failed'; Log 'The IT8888 still had its old setup: it was not reset.'; return $null }
    return "$(@($u.Fitted) -join ', ')"
}

Log "=== recovery without a power-off$(if ($Test) { ' (test)' })$(if ($DryRun) { ' (DRY RUN)' }) $(Get-Date -Format 'yyyy-MM-dd HH:mm:ss') ==="
if (-not $DryRun -and $isa.Text) { Log $isa.Text }
$s = Ctl @('state')
$p = Ctl @('recover')
if ($p.Exit -ne 0) { Finish 2 'NOT RUN: a recovery is not possible here (see the line above).' }

if (-not $Test) {
    if (-not $DryRun) {
        Log $(switch ($s.Exit) { 7 { 'why: the driver noticed that the PC slept' } 6 { 'why: the driver stopped after a slow access' } 5 { 'why: DMA was left running' } default { 'why: asked for; the driver sees nothing wrong' } })
    }
    $r = Recover
    if ($r.Exit -ne 0) { Finish 1 "RESULT: the card did not come back. $off" }
    $f = Setup
    if ($null -eq $f) { Finish 1 "RESULT: the card setup failed after the recovery. $off" }
    Finish 0 $(if ($DryRun) { '(dry run: nothing was run)' } else { "RESULT: OK, set up again. Cards that answer: $(if ($f) { $f } else { 'none' })" })
}

# ---- test ----
if ($s.Exit -ne 0) { Finish 2 "NOT RUN: the test starts from a healthy card (state exit $($s.Exit)). Run .\recover.ps1 first, or power off." }
$want = Setup
if ($null -eq $want) { Finish 2 'NOT RUN: the card setup failed.' }
if (-not $DryRun) { Log "cards before: $(if ($want) { $want } else { 'none' })" }
if ($Part -ne 2) {
    Log '--- part 1: recover a healthy card, three times'
    for ($i = 1; $i -le $(if ($DryRun) { 1 } else { 3 }); $i++) {
        $r = Recover
        if ($r.Exit -ne 0) { Result "healthy, time $i" $false "recover exit $($r.Exit)"; Finish 1 "RESULT: FAIL. $off" }
        $f = Setup
        if ($null -eq $f) { Result "healthy, time $i" $false 'the setup failed'; Finish 1 "RESULT: FAIL. $off" }
        Result "healthy, time $i" ($f -eq $want) "cards: $f"
    }
}
if ($Part -ne 1 -and $script:failed) { Log 'part 2 is skipped after a failure in part 1' }
elseif ($Part -ne 1) {
    Log '--- part 2: an access that times out, then the recovery'
    if (-not $DryRun -and $isa.Bridge -ne 'asm1083') { Finish $(if ($script:failed) { 1 } else { 0 }) 'part 2 needs the ASM1083 adapter: skipped' }
    if (-not $DryRun) {
        Write-Host ''
        Write-Host 'THIS PART CAN FREEZE THE PC. Save your work and close everything else, also HWiNFO and other hardware tools.' -ForegroundColor Yellow
        if ((Read-Host 'Type yes to go on') -ne 'yes') { Finish $(if ($script:failed) { 1 } else { 0 }) 'part 2 was not run' }
    }
    # A clean IT8888, and only one window on it, with the fast decoding that made
    # the ASM1083 time out on 2026-12-17 (docs/isa8888/asm1083.md).
    $r = Recover
    if ($r.Exit -ne 0) { Result 'clean start' $false "recover exit $($r.Exit)"; Finish 1 "RESULT: FAIL. $off" }
    if (-not $DryRun) { Set-IsaMark $isa $boot 'started' }
    foreach ($a in @('init'), @('bridge-open'), @('safety', 'slow=latch'), @('cfgwrite', '0x5c', '4', '0xE5008300', 'fast')) {
        $r = Ctl $a
        if ($r.Exit -ne 0) { Result 'fast window' $false "$($a[0]) exit $($r.Exit)"; Finish 1 "RESULT: FAIL. $off" }
    }
    $null = Ctl @('in', '0x8300', '1')
    Log 'next: the config read that should time out. A freeze here means: the time-out itself froze the PC'
    $r = Ctl @('alive')
    $s = Ctl @('state')
    if (-not $DryRun -and $s.Exit -ne 6) {
        Result 'time-out' $false "the read did not time out (alive exit $($r.Exit), state exit $($s.Exit)): nothing to recover from"
    } else {
        Log 'next: the recovery. A freeze here means: a reset does not help once an access has timed out'
        $r = Recover
        Result 'recovered from a time-out' ($r.Exit -eq 0) $(if ($r.Exit -eq 0) { 'the IT8888 answers' } else { "recover exit $($r.Exit)" })
        if ($r.Exit -ne 0) { Finish 1 "RESULT: FAIL: the PC kept running, but the card needs a power-off. $off" }
    }
    if ($s.Exit -ne 6 -and -not $DryRun) { $r = Recover; if ($r.Exit -ne 0) { Finish 1 "RESULT: FAIL. $off" } }
    $f = Setup
    if ($null -eq $f) { Result 'cards after it' $false 'the setup failed'; Finish 1 "RESULT: FAIL. $off" }
    Result 'cards after it' ($f -eq $want) "cards: $f"
}
if ($DryRun) { Finish 0 '(dry run: nothing was run)' }
if ($script:failed) { Finish 1 "RESULT: FAIL ($script:failed)" }
Finish 0 'RESULT: PASS'
