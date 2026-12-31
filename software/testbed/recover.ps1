# recover.ps1: get the ISA8888 and its cards back without switching the PC off
# (2026-12-24).  Resets the slot, the IT8888 and the ISA bus, then does the card
# setup again and lists the cards that answer.
#
#   .\recover.ps1                  # after sleep or hibernation, when DMA was left running,
#                                  # or when a card access timed out (then it puts the PC to sleep)
#   .\recover.ps1 -Test            # does it work here?  Resets a healthy card three times.
#   .\recover.ps1 -Test -Part 2    # makes one access time out on purpose, then resets: FREEZES THE PC
#   .\recover.ps1 -Test -Part 3    # makes one access time out, then goes the way through sleep.  CAN FREEZE THE PC
#   .\recover.ps1 -DryRun          # print the steps, touch nothing
#
# After an access that timed out, behind the ASM1083 and as long as the PC still
# runs: only the PCIe link is reset, which closes the bridge, then the PC sleeps,
# which cuts the power of the slot, then the normal recovery.  Passed twice on the
# M93p on 2026-12-24.  It asks first.  PART 2 shows what does not work: the whole
# recovery without the sleep froze the M93p that day (power button, then 30 s off
# at the wall).  Only to try another PC or a changed reset.
# Needs driver 0.6.  Elevated, DOSBox-X closed.  Also after
# hibernation or a Fast Startup, if the driver saw the power go.
# Every line of the log is on the disk before the step it names runs:
# regress\runs\<time>-recover\run.log.
#
# Exit code: 0 the cards answer again, 1 not, 2 not run.

param(
    [switch]$Test,
    [ValidateSet(1, 2, 3)][int]$Part = 1,
    [string]$Slot = '',               # which ISA8888 when there are several
    [switch]$DryRun
)
$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$vdma = Join-Path $here '..\drivers\windows\win10-kmdf\it8888vdma'
$ctl  = Join-Path $vdma 'dist\Debug_x64\it8888ctl.exe'
. (Join-Path (Join-Path $vdma 'tests') 'card_pick.ps1')

function Quit([string]$why) { Write-Host $why; Write-Host 'NOT RUN'; exit 2 }
# This start of Windows: its time (the boot mark) and type.  Changes with every sleep that is a hibernation.
function Get-Boot {
    $ev = Get-WinEvent -FilterHashtable @{LogName='System'; ProviderName='Microsoft-Windows-Kernel-Boot'; Id=27} -MaxEvents 1 -ErrorAction SilentlyContinue
    if ($ev) { return $ev.TimeCreated.ToString('o'), [int]$ev.Properties[0].Value }
    return (Get-CimInstance Win32_OperatingSystem).LastBootUpTime.ToString('o'), -1
}
$runDir = $null; $isa = $null; $boot = ''
if (-not $DryRun) {
    if (-not (Test-Path $ctl)) { Quit "MISSING: $ctl" }
    $ctl = (Resolve-Path $ctl).Path
    $me = New-Object Security.Principal.WindowsPrincipal([Security.Principal.WindowsIdentity]::GetCurrent())
    if (-not $me.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) { Quit 'Run this in an elevated PowerShell (Run as administrator).' }
    if (Get-Process dosbox-x, it8888ctl -ErrorAction SilentlyContinue) { Quit 'Close DOSBox-X and it8888ctl first.' }
    if (-not (Select-String -Path $ctl -SimpleMatch -Quiet 'recover [yes [force]]')) { Quit "This it8888ctl.exe is older than this script: rebuild it8888ctl and copy it to dist\Debug_x64 (docs\isa8888\testbed.md). With driver 0.6 already installed, no driver install and no power-off is needed." }
    $isa = Select-IsaCard $ctl $Slot; if (-not $isa.Ok) { Quit $isa.Why }
    $boot, $bootType = Get-Boot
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
$script:kind = $(if ($DryRun) { "" } else { Get-IsaMark $isa $boot })      # what this boot was set up for: the setup after the reset is the same kind
$script:failed = 0; $script:reset = $false; $script:kept = $false
function Result([string]$name, [bool]$ok, [string]$detail) {
    if ($DryRun) { return }
    if (-not $ok) { $script:failed++ }
    Log ('{0} {1,-26} {2}' -f $(if ($ok) { 'PASS ' } else { 'FAIL ' }), $name, $detail)
}
function Finish([int]$code, [string]$text) { Log $text; if ($runDir) { Log "logs: $runDir" }; exit $code }

# Recovery only.  The boot mark goes first: from here on the old setup is gone.
function Recover([switch]$Force) {
    if (-not $DryRun) { Set-IsaMark $isa $boot 'failed' }
    $r = Ctl $(if ($Force) { @('recover', 'yes', 'force') } else { @('recover', 'yes') })
    if ($DryRun) { return $r }
    if ($r.Exit -eq 0) { $script:reset = $true; Remove-IsaMark $isa; Start-Sleep -Seconds 2 }   # the cards start up after the ISA reset
    return $r
}
# The card setup; returns the cards that answer as one text, $null = it failed.
function Setup {
    $script:kept = $false
    $u = Use-IsaSetup $ctl $isa $boot @() { param($s) Log $s; if ($s -match 'SETUP: ALREADY') { $script:kept = $true } } $runDir -DryRun:$DryRun -Scsi:($script:kind -eq "all") -Disks:($script:kind -eq "all-disks") -Low:($script:kind -eq "all-low")
    if (-not $u.Ok) { Log $u.Why; return $null }
    if ($script:reset -and $script:kept) { Set-IsaMark $isa $boot 'failed'; Log 'The IT8888 still had its old setup: it was not reset.'; return $null }
    return "$(@($u.Fitted) -join ', ')"
}

# After an access that timed out (ASM1083).  A reset of the PCIe link alone, the
# first step of a recovery, is safe then; the steps behind the bridge are not.
# It leaves the ASM1083 with bus numbers 0, so nothing, Windows included, reaches
# the stuck IT8888.  Sleep then takes the slot's power away, as the wall switch
# does, and after that the normal recovery works.  Passed on the M93p 2026-12-24.
function Confirm-Sleep {
    if ($isa.Slot -notmatch '^\d+:\d+\.\d+$') { Log "The root port above the card is not known ($($isa.Slot))."; return $false }
    Write-Host ''
    Write-Host 'This puts the PC to sleep, and it CAN FREEZE THE PC. Save your work and close everything else, also HWiNFO and other hardware tools.' -ForegroundColor Yellow
    return ((Read-Host 'Type yes to go on') -eq 'yes')
}
function Recover-BySleep {
    $rp = @('0', '28', '1')
    if (-not $DryRun) { $null = $isa.Slot -match '^(\d+):(\d+)\.(\d+)$'; $rp = $Matches[1], $Matches[2], $Matches[3]; Set-IsaMark $isa $boot 'failed' }
    $r = Ctl @('safety', 'slow=record', 'clear=latch')      # the driver's stop would refuse the root port too
    if ($r.Exit -ne 0) { Finish 1 "RESULT: FAIL: the driver did not lift its stop (exit $($r.Exit)). $off" }
    $q = Ctl (@('pci-cfgread') + $rp + @('0x18', '4'))
    $w = Ctl (@('pci-cfgread') + $rp + @('0x3c', '4'))
    $bus = '2'; $bc = 0
    if (-not $DryRun) {
        if ($q.Text -notmatch 'value=0x([0-9a-f]{8})') { Finish 1 "RESULT: FAIL: the root port was not read. $off" }
        $bus = "$(([Convert]::ToUInt32($Matches[1], 16) -shr 8) -band 255)"
        if ($w.Text -notmatch 'value=0x([0-9a-f]{8})') { Finish 1 "RESULT: FAIL: the root port was not read. $off" }
        $bc = ([Convert]::ToUInt32($Matches[1], 16) -shr 16) -band 0xFBBF     # without the reset bit and the write-1-to-clear bit
    }
    Log 'next: reset of the PCIe link only, from the root port'
    $on  = Ctl (@('pci-cfgwrite') + $rp + @('0x3e', '2', ('0x{0:x4}' -f ($bc -bor 0x40))))
    if (-not $DryRun) { Start-Sleep -Milliseconds 100 }
    $end = Ctl (@('pci-cfgwrite') + $rp + @('0x3e', '2', ('0x{0:x4}' -f $bc)))
    if ($on.Exit -ne 0 -or $end.Exit -ne 0) { Finish 1 "RESULT: FAIL: the root port was not written. $off" }
    if (-not $DryRun) { Start-Sleep -Seconds 1 }
    Log 'next: is the ASM1083 back, with bus numbers 0?'
    $i = Ctl @('pci-cfgread', $bus, '0', '0', '0x00', '4')
    if (-not $DryRun -and $i.Text -notmatch 'value=0x10801b21') { Finish 1 "RESULT: FAIL: the ASM1083 did not come back. $off" }
    $n = Ctl @('pci-cfgread', $bus, '0', '0', '0x18', '4')
    if (-not $DryRun -and $n.Text -notmatch 'value=0x..000000') { Finish 1 "RESULT: FAIL: the ASM1083 kept its bus numbers. $off" }
    Result 'bridge closed' $true 'the ASM1083 answers and passes nothing on'
    if (-not $DryRun) {
        Write-Host ''
        Write-Host 'Next the PC goes to sleep. Leave it asleep for at least 30 seconds, then wake it.' -ForegroundColor Yellow
        $null = Read-Host 'Press Enter to sleep'
    }
    Log 'next: sleep. A freeze here means: Windows still reaches the stuck card on the way down or up'
    if (-not $DryRun) {
        $t0 = Get-Date
        Add-Type -AssemblyName System.Windows.Forms
        $slept = [System.Windows.Forms.Application]::SetSuspendState('Suspend', $false, $false)
        Start-Sleep -Seconds 10
        $script:boot, $script:bootType = Get-Boot
        Log "awake: sleep call $slept, $([int]((Get-Date) - $t0).TotalSeconds) s in all, boot type $($script:bootType)"
    }
    $s = Ctl @('state')
    if (-not $DryRun -and $s.Exit -ne 7) { Finish 1 "RESULT: FAIL: the driver did not see the power go (state exit $($s.Exit)). $off" }
    Log 'next: the recovery. A freeze here means: sleep did not clear the stuck card'
    $r = Recover -Force
    Result 'recovered by sleep' ($r.Exit -eq 0) $(if ($r.Exit -eq 0) { 'the IT8888 answers' } else { "recover exit $($r.Exit)" })
    if ($r.Exit -ne 0) { Finish 1 "RESULT: FAIL: the PC kept running, but the card needs a power-off. $off" }
}

Log "=== recovery without a power-off$(if ($Test) { ' (test)' })$(if ($DryRun) { ' (DRY RUN)' }) $(Get-Date -Format 'yyyy-MM-dd HH:mm:ss') ==="
if (-not $DryRun -and $isa.Text) { Log $isa.Text }
$s = Ctl @('state')
$timedOut = $s.Exit -eq 6 -or $s.Text -match 'slowest [^)]*\), slow [1-9]'
if ($timedOut -and $s.Exit -ne 7 -and -not $Test -and $isa.Bridge -eq 'asm1083') {
    Log 'why: a card access timed out. The way back goes through sleep, which cuts the power of the slot'
    if (-not (Confirm-Sleep)) { Finish 2 "NOT RUN. Or the sure way: $off" }
    Recover-BySleep
    $f = Setup
    if ($null -eq $f) { Finish 1 "RESULT: the card setup failed after the recovery. $off" }
    Finish 0 "RESULT: OK, set up again. Cards that answer: $(if ($f) { $f } else { 'none' })"
}
$p = Ctl @('recover')
if ($p.Exit -ne 0) { Finish 2 'NOT RUN: a recovery is not possible here (see the line above).' }

if (-not $Test) {
    if (-not $DryRun) {
        Log $(switch ($s.Exit) { 7 { 'why: the driver noticed that the PC slept' } 5 { 'why: DMA was left running' } default { 'why: asked for; the driver sees nothing wrong' } })
    }
    $r = Recover
    if ($r.Exit -ne 0) { Finish 1 "RESULT: the card did not come back. $off" }
    $f = Setup
    if ($null -eq $f) { Finish 1 "RESULT: the card setup failed after the recovery. $off" }
    Finish 0 $(if ($DryRun) { '(dry run: nothing was run)' } else { "RESULT: OK, set up again. Cards that answer: $(if ($f) { $f } else { 'none' })" })
}

# ---- test ----
function Prepare-TimeOut([string]$slow) {
    # A clean IT8888, and only one window on it, with the fast decoding that made
    # the ASM1083 time out on 2026-12-17 (docs/isa8888/asm1083.md).
    $r = Recover
    if ($r.Exit -ne 0) { Result 'clean start' $false "recover exit $($r.Exit)"; Finish 1 "RESULT: FAIL. $off" }
    if (-not $DryRun) { Set-IsaMark $isa $boot 'started' }
    foreach ($a in @('init'), @('bridge-open'), @('safety', "slow=$slow"), @('cfgwrite', '0x5c', '4', '0xE5008300', 'fast')) {
        $r = Ctl $a
        if ($r.Exit -ne 0) { Result 'fast window' $false "$($a[0]) exit $($r.Exit)"; Finish 1 "RESULT: FAIL. $off" }
    }
}
if ($s.Exit -ne 0) { Finish 2 "NOT RUN: the test starts from a healthy card (state exit $($s.Exit)). Run .\recover.ps1 first, or power off." }
$want = Setup
if ($null -eq $want) { Finish 2 'NOT RUN: the card setup failed.' }
if (-not $DryRun) { Log "cards before: $(if ($want) { $want } else { 'none' })" }
if ($Part -eq 1) {
    Log '--- part 1: recover a healthy card, three times'
    for ($i = 1; $i -le $(if ($DryRun) { 1 } else { 3 }); $i++) {
        $r = Recover
        if ($r.Exit -ne 0) { Result "healthy, time $i" $false "recover exit $($r.Exit)"; Finish 1 "RESULT: FAIL. $off" }
        $f = Setup
        if ($null -eq $f) { Result "healthy, time $i" $false 'the setup failed'; Finish 1 "RESULT: FAIL. $off" }
        Result "healthy, time $i" ($f -eq $want) "cards: $f"
    }
}
if ($Part -eq 2) {
    Log '--- part 2: an access that times out, then the recovery'
    if (-not $DryRun -and $isa.Bridge -ne 'asm1083') { Finish $(if ($script:failed) { 1 } else { 0 }) 'part 2 needs the ASM1083 adapter: skipped' }
    if (-not $DryRun) {
        Write-Host ''
        Write-Host 'THIS PART FREEZES THE PC (the M93p, 2026-12-24). Save your work and close everything else, also HWiNFO and other hardware tools.' -ForegroundColor Yellow
        if ((Read-Host 'Type yes to go on') -ne 'yes') { Finish $(if ($script:failed) { 1 } else { 0 }) 'part 2 was not run' }
    }
    Prepare-TimeOut 'latch'
    $null = Ctl @('in', '0x8300', '1')
    Log 'next: the config read that should time out. A freeze here means: the time-out itself froze the PC'
    $r = Ctl @('alive')
    $s = Ctl @('state')
    if (-not $DryRun -and $s.Exit -ne 6) {
        Result 'time-out' $false "the read did not time out (alive exit $($r.Exit), state exit $($s.Exit)): nothing to recover from"
    } else {
        Log 'next: the recovery. A freeze here means: a reset does not help once an access has timed out'
        $r = Recover -Force
        Result 'recovered from a time-out' ($r.Exit -eq 0) $(if ($r.Exit -eq 0) { 'the IT8888 answers' } else { "recover exit $($r.Exit)" })
        if ($r.Exit -ne 0) { Finish 1 "RESULT: FAIL: the PC kept running, but the card needs a power-off. $off" }
    }
    if ($s.Exit -ne 6 -and -not $DryRun) { $r = Recover; if ($r.Exit -ne 0) { Finish 1 "RESULT: FAIL. $off" } }
    $f = Setup
    if ($null -eq $f) { Result 'cards after it' $false 'the setup failed'; Finish 1 "RESULT: FAIL. $off" }
    Result 'cards after it' ($f -eq $want) "cards: $f"
}
if ($Part -eq 3) {
    Log '--- part 3: an access that times out, then the way back through sleep'
    if (-not $DryRun -and $isa.Bridge -ne 'asm1083') { Finish 2 'NOT RUN: part 3 needs the ASM1083 adapter' }
    if (-not $DryRun -and -not (Confirm-Sleep)) { Finish 2 'part 3 was not run' }
    Prepare-TimeOut 'latch'
    $null = Ctl @('in', '0x8300', '1')
    Log 'next: the config read that should time out. A freeze here means: the time-out itself froze the PC'
    $r = Ctl @('alive')
    $s = Ctl @('state')
    if (-not $DryRun -and $s.Exit -ne 6) { Finish 1 "RESULT: FAIL: the read did not time out (alive exit $($r.Exit), state exit $($s.Exit)): nothing to recover from. $off" }
    Recover-BySleep
    $f = Setup
    if ($null -eq $f) { Result 'cards after it' $false 'the setup failed'; Finish 1 "RESULT: FAIL. $off" }
    Result 'cards after it' ($f -eq $want) "cards: $f"
}
if ($DryRun) { Finish 0 '(dry run: nothing was run)' }
if ($script:failed) { Finish 1 "RESULT: FAIL ($script:failed)" }
Finish 0 'RESULT: PASS'
