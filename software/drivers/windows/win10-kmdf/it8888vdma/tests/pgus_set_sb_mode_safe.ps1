# pgus_set_sb_mode_safe.ps1
# Set the PicoGUS boot mode to Sound Blaster (5) and save it (2026-12-12).
#
# Bridge side: the one sequence recorded working on this machine (2026-12-11
# 08:37-08:44 and 08:52; transcript of that session).  On a fresh boot:
#
#   it8888ctl init
#   it8888ctl bridge-open   (8000-8FFF on every bridge above the IT8888)
#   it8888ctl cfgwrite 0x60 4 0xe20081d0          (PicoGUS control 1D0h at 81D0h)
#   it8888ctl pgus-fwstring 32  -> "picogus-gus v4.1.1"
#   it8888ctl pgus-write8 0x03 0x05; pgus-write8 0xE1 0xFF
#   (pgus-read8 0x03 -> 05; a cold power cycle -> "picogus-sb-dbopl3 v4.1.1")
#
# Differences from that record: the reads are it8888ctl_dev.exe pgus-check
# (timed, stops at 20 ms or more or all-FF); no CMD_REBOOT (E2h was sent on
# 12-11 and did not switch the firmware anyway); every step is logged to disk
# before it runs; 2 s of quiet after the save.  No restore_8888_8893_min.ps1:
# the boot ends in a power-off.
#
# Since 2026-12-26 the setup every card script shares (it8888ctl setup) opens
# the control port 1D0h too, at 85D0h.  So this runs in any boot, also after
# other cards and scripts were used, and needs no power-on of its own.  The new
# mode still starts only when the card loses its power.  DOSBox-X closed, from
# software\drivers\windows\win10-kmdf\it8888vdma\tests:
#
#   powershell -ExecutionPolicy Bypass -File .\pgus_set_sb_mode_safe.ps1 -WhatIf
#   powershell -ExecutionPolicy Bypass -File .\pgus_set_sb_mode_safe.ps1 -CheckOnly
#       (window setup + read-only check; nothing written to the card)
#   powershell -ExecutionPolicy Bypass -File .\pgus_set_sb_mode_safe.ps1 -WriteOnly
#       (checks again, then the two writes)
#
# Then shut down and power off at the wall or PSU switch for 30 s.  A run with
# neither switch does all of it at once.  -BackToGus does the same towards GUS, and
# -Mode takes any mode of the card: gus, sb, adlib, midi (MPU-401), psg (Tandy and
# CMS) or usb (CD-ROM, mouse).
# Until that power-off the card plays on in its old mode, and the other switch
# takes the change back.  30 s of sleep and then software\testbed\recover.ps1 do as
# well (M93p, 2026-12-26).  software\testbed\picogus_mode.ps1 does it all while the
# PC runs.
#
# Exit code: 0 done, 1 stopped, 2 wrong options, 3 the card already runs that mode,
# 4 that mode is saved already and waits for the card to start again.

param(
    [switch]$BackToGus,
    [ValidateSet("", "gus", "sb", "adlib", "midi", "psg", "usb")][string]$Mode = "",
    # -SbType N (2026-12-14): set the SB DSP type (CMD_SBTYPE 31h) on a card that
    # already runs the SB firmware in boot mode 5, then save.  v4.1.1 source
    # (sbdsp.cpp sbdsp_set_type): 1 = SB 1.x (DSP 1.05), 2 = SB Pro (3.00),
    # 3 = SB 2.0 (2.01, this card until now), 4 = SB Pro 2 (3.01), 5 = SB Pro 2
    # MCA (3.01), 6 = SB16 (4.05).  It only changes the DSP version reply (and
    # the speaker: always on for 6); every DSP command and the SB16 mixer work
    # in every type.  Live at once in the firmware; saved by E1h for later boots.
    [ValidateRange(0, 6)][int]$SbType = 0,
    [string]$Slot = "",        # which ISA8888 when there are several: number, root port (28.3) or adapter (asm1083, it8893)
    [switch]$CheckOnly,
    [switch]$WriteOnly,
    [switch]$WhatIf,
    [string]$CheckLogForTest = ""   # dry runs only: parse this pgus-check log instead of running it
)

$ErrorActionPreference = "Stop"
$here   = Split-Path -Parent $MyInvocation.MyCommand.Path
. (Join-Path $here "card_pick.ps1")
$Ctl    = Join-Path $here "..\dist\Debug_x64\it8888ctl.exe"
$CtlDev = Join-Path $here "..\dist\Debug_x64\it8888ctl.exe"   # the same tool; the old repo kept a second copy named it8888ctl_dev.exe
$stamp  = Get-Date -Format "yyyyMMdd-HHmmss"
$logf   = Join-Path $here "pgus-mode-$stamp.log"
$chkLog = Join-Path $here "pgus-check-$stamp.log"
$dry    = $WhatIf -or $CheckLogForTest

# Firmware strings: "picogus-gus v4.1.1" read on 12-11 08:37; "picogus-sb-dbopl3
# v4.1.1" read on 12-11 08:44 after the switch (this card's SB firmware is the
# DBOPL3 build of the multifw bundle).
# The other modes: names from the v4.1.1 source.
$modes = @{
    gus   = @{ Number = 1; Name = "GUS";       Fw = "picogus-gus" }
    adlib = @{ Number = 2; Name = "AdLib";     Fw = "picogus-adlib" }
    midi  = @{ Number = 3; Name = "MPU-401";   Fw = "picogus-mpu401" }
    psg   = @{ Number = 4; Name = "Tandy/CMS"; Fw = "picogus-psg" }
    sb    = @{ Number = 5; Name = "SB";        Fw = "picogus-sb" }
    usb   = @{ Number = 6; Name = "USB";       Fw = "picogus-usb" }
}
if ($Mode -and $BackToGus -and $Mode -ne "gus") { Write-Host "Use -Mode or -BackToGus, not both."; exit 2 }
if (-not $Mode) { $Mode = $(if ($BackToGus) { "gus" } else { "sb" }) }
$toMode = $modes[$Mode].Number; $toName = $modes[$Mode].Name
$sbFw = $modes["sb"].Fw
# the mode a firmware string runs in, 0 = none of these
function Get-FwMode([string]$fw) {
    foreach ($m in $modes.Values) { if ($fw.StartsWith($m.Fw)) { return $m.Number } }
    return 0
}
$sbTypeNames = @{ 1 = "SB 1.x, DSP 1.05"; 2 = "SB Pro, DSP 3.00"; 3 = "SB 2.0, DSP 2.01"; 4 = "SB Pro 2, DSP 3.01"; 5 = "SB Pro 2 MCA, DSP 3.01"; 6 = "SB16, DSP 4.05" }
if ($SbType -and $Mode -ne "sb") { Write-Host "Use -SbType or another mode, not both."; exit 2 }

# Every line goes to the log file before the step it names runs (Add-Content
# opens, writes and closes the file each time, so it is on disk).
function Log([string]$s) {
    $line = "{0}  {1}" -f (Get-Date -Format "HH:mm:ss.fff"), $s
    Write-Host $line
    if (-not $dry) { Add-Content -Path $logf -Value $line -Encoding UTF8 }
}
# Run an it8888ctl program and return its output, stdout and stderr together.
# Windows PowerShell 5.1 turns each stderr line of a native program into an
# error record when 2>&1 is used; with $ErrorActionPreference = "Stop" that
# record ends the script at once, in the middle of a sequence (2026-12-14
# 23:34: the tool's rule 6 warning after pgus-write8 03h ended this script
# before CMD_SAVE).  Here stderr lines are plain text; $LASTEXITCODE is the
# program's own exit code.
function Invoke-Native([string]$exe, [string[]]$a) {
    $ErrorActionPreference = "Continue"
    $o = & $exe @a 2>&1 | ForEach-Object { if ($_ -is [System.Management.Automation.ErrorRecord]) { $_.Exception.Message } else { "$_" } }
    return (($o | Out-String).TrimEnd())
}
function Stop-Here([string]$why, [int]$code = 1) {
    Log "STOP: $why"
    Log "end: nothing more was sent to the card."
    exit $code
}
function Ctl([string]$exe, [string[]]$a) {
    Log "> $(Split-Path -Leaf $exe) $($a -join ' ')"
    if ($dry) { return "" }
    $sw = [Diagnostics.Stopwatch]::StartNew()
    $r = Invoke-Native $exe $a
    $sw.Stop()
    if ($r) { $r -split "`r?`n" | ForEach-Object { Log "    $_" } }
    Log ("    exit {0}, {1} ms (whole program run)" -f $LASTEXITCODE, $sw.ElapsedMilliseconds)
    if ($LASTEXITCODE -ne 0) { Stop-Here "it8888ctl failed: $($a -join ' ') exit=$LASTEXITCODE" }
    return $r
}

if ($CheckOnly -and $WriteOnly) { Write-Host "Use -CheckOnly or -WriteOnly, not both."; exit 2 }
$what = $(if ($CheckOnly) { "check only, nothing written" } elseif ($WriteOnly) { "write step" } else { "check and write" })
Log "pgus_set_sb_mode_safe: $(if ($SbType) { "SB type $SbType ($($sbTypeNames[$SbType])) on the SB firmware" } else { "boot mode $toName ($toMode)" }), $what$(if ($WhatIf) { ' (-WhatIf: nothing is run)' })$(if ($CheckLogForTest) { ' (test: parsing ' + $CheckLogForTest + ')' })"
if (-not $dry) { Log "log: $logf" }

# --- checks before anything touches the hardware ---------------------------
foreach ($p in @($Ctl, $CtlDev)) { if (-not (Test-Path $p)) { Stop-Here "missing $p" } }
if (-not $dry -and (Get-Process dosbox-x, it8888ctl, it8888ctl_dev -ErrorAction SilentlyContinue)) {
    Stop-Here "close DOSBox-X and it8888ctl first (the driver allows one user at a time)"
}
$isa = $(if ($dry) { New-IsaCard } else { Select-IsaCard $Ctl $Slot })
if (-not $isa.Ok) { Stop-Here $isa.Why }
if ($isa.Text) { Log $isa.Text }
$no = Protect-IsaCard $Ctl $isa
if ($no) { Stop-Here $no }
# Power-on identity (2026-12-12): the newest Kernel-Boot event 27, written at
# every power-on, including a Windows Fast Startup resume, where LastBootUpTime
# does NOT change (Shut down with Fast Startup on hibernates the kernel; the
# card and the IT8888 lose power, Windows and the it8888vdma driver keep their
# state).  BootType 0 = full boot, 1 = Fast Startup boot, 2 = hibernate resume.
# ISA8888_TEST_BOOT="<id>|<type>" overrides it, for dry runs only.
$bootEv = Get-WinEvent -FilterHashtable @{LogName='System'; ProviderName='Microsoft-Windows-Kernel-Boot'; Id=27} -MaxEvents 1 -ErrorAction SilentlyContinue
if ($bootEv) { $boot = $bootEv.TimeCreated.ToString("o"); $bootType = [int]$bootEv.Properties[0].Value }
else { $boot = (Get-CimInstance Win32_OperatingSystem).LastBootUpTime.ToString("o"); $bootType = -1 }
if ($env:ISA8888_TEST_BOOT) { $tb = $env:ISA8888_TEST_BOOT -split '\|'; $boot = $tb[0]; $bootType = [int]$tb[1] }
if (-not $dry) { $no = Test-IsaResume $Ctl $isa $bootType; if ($no) { Stop-Here $no } }

# --- 1. bridge side, once per boot -------------------------------------------
Log "step 1-2: the card setup of this boot (it8888ctl setup), and the PicoGUS control port 1D0h at 85D0h"
$u = Use-IsaSetup $Ctl $isa $boot @("pgus") { param($s) Log $s } $here -DryRun:$dry
if (-not $u.Ok) { Stop-Here $u.Why }
if (-not $u.Fresh) { Log "the card setup already ran this boot" }
$ctrl = "0x85D0"
if ((Get-IsaMark $isa $boot) -eq "pgus-mode") { $ctrl = "0x81D0" }      # a boot set up by this script before 2026-12-24

# --- 2. read-only check -----------------------------------------------------
Log "step 3: read-only check (timed; stops at the first access of 20 ms or more): protocol, firmware string, boot mode, SB settings"
if ($CheckLogForTest) { $chk = Get-Content $CheckLogForTest -Raw }
else {
    Log "> it8888ctl_dev.exe pgus-check ctrl=$ctrl log=$chkLog"
    $chk = ""
    if (-not $WhatIf) {
        $chk = Invoke-Native $CtlDev @("pgus-check", "ctrl=$ctrl", "log=$chkLog")
        $rc = $LASTEXITCODE
        $chk -split "`r?`n" | Where-Object { $_.Trim() } | ForEach-Object { Log "    $($_.Trim())" }
        if ($rc -ne 0) { Stop-Here "pgus-check exit $rc (1 = slow or refused access, 4 = no card answering). See $chkLog." }
    }
}
if (-not $WhatIf) {
    if ($chk -notmatch "end: pgus-check OK") {
        $why = $(if ($chk -match "end: pgus-check (.*)") { $Matches[1].Trim() } else { "no end line" })
        Stop-Here "pgus-check did not end OK: $why"
    }
    $v = @{}
    foreach ($k in "protocol", "fwstring", "bootmode", "sbport", "sbirq", "sbdma", "sbtype") {
        if ($chk -match "$k=([^\s(]+(?: v[0-9.]+)?)") { $v[$k] = $Matches[1] } else { Stop-Here "pgus-check gave no $k value" }
    }
    Log ("card: protocol {0}, firmware '{1}', boot mode {2}, SB port {3}h type {4} IRQ {5} DMA {6}" -f $v.protocol, $v.fwstring, $v.bootmode, $v.sbport, $v.sbtype, $v.sbirq, $v.sbdma)
    if ($v.protocol -ne "4") { Stop-Here "protocol $($v.protocol), expected 4 (PicoGUS v4.1.1)" }
    if ($SbType) {
        if (-not $v.fwstring.StartsWith($sbFw) -or $v.bootmode -ne "5") { Stop-Here "-SbType needs the card in SB mode ('$sbFw', boot mode 5); it runs '$($v.fwstring)' in mode $($v.bootmode). Switch to SB first (this script without -SbType), power off, then run this in a fresh boot." }
        if ($v.sbtype -eq "$SbType") { Stop-Here "SB type is already $SbType ($($sbTypeNames[$SbType])): nothing to write" }
    } else {
    $runs = Get-FwMode $v.fwstring
    if (-not $runs) { Stop-Here "firmware string '$($v.fwstring)' is none that this script knows" }
    if ($runs -eq $toMode -and $v.bootmode -eq "$toMode") { Stop-Here "the card already runs '$($v.fwstring)' in mode ${toMode}: nothing to do" 3 }
    if ($v.bootmode -eq "$toMode") { Stop-Here "boot mode $toMode is already saved (it takes effect at power-on): nothing to write. Shut down and power off at the wall or PSU switch for 30 s, or run software\testbed\picogus_mode.ps1." 4 }
    if ($runs -eq $toMode) { Log "the card runs '$($v.fwstring)', but mode $($v.bootmode) is saved for the next power-on: this takes that back" }
    elseif ($v.bootmode -ne "$runs") { Log "the card runs '$($v.fwstring)' and mode $($v.bootmode) is saved for the next power-on: mode $toMode takes its place" }
    }
    if ($Mode -eq "sb" -and ($v.sbport -ne "220" -or $v.sbirq -ne "5" -or $v.sbdma -ne "1")) {
        Stop-Here "SB settings are port $($v.sbport)h IRQ $($v.sbirq) DMA $($v.sbdma), not 220h / 5 / 1. Not changed: decide first."
    }
    Log "check OK"
}
if ($CheckOnly) {
    Log "end: check done, nothing written to the card, no freeze. The windows stay open for this boot: paste this output, then (same boot) run with -WriteOnly, or shut down."
    exit 0
}

# --- 3. the two writes: as on 12-11 ------------------------------------------
if ($SbType) {
    Log "step 4: WRITE CMD_SBTYPE (31h) = $SbType ($($sbTypeNames[$SbType])): knock CCh and select 31h at 1D0h, then $SbType at 1D2h (live at once: only the DSP version reply changes)"
    Ctl $Ctl @("pgus-write8", "0x31", ("0x{0:X2}" -f $SbType), $ctrl) | Out-Null
} else {
Log "step 4: WRITE CMD_BOOTMODE (03h) = $toMode ($toName): knock CCh and select 03h at 1D0h, then $toMode at 1D2h"
Ctl $Ctl @("pgus-write8", "0x03", ("0x{0:X2}" -f $toMode), $ctrl) | Out-Null
}
Log "step 5: WRITE CMD_SAVE (E1h) = FFh: the card stores its settings in flash"
Ctl $Ctl @("pgus-write8", "0xE1", "0xFF", $ctrl) | Out-Null
Log "step 6: 2 s with nothing on the bus (flash erase and write on the card); no CMD_REBOOT, no more card access"
if (-not $dry) { Start-Sleep -Seconds 2 }
Log "end: $(if ($SbType) { "SB type $SbType saved" } else { "boot mode $toName saved" }), no freeze. The card changes when it starts again: at the next power-off (at the wall or PSU switch, 30 s), or at once with software\testbed\picogus_mode.ps1."
exit 0
