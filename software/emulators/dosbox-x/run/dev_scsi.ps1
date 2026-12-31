# dev_scsi.ps1: the hard disk on a SCSI card (UMAX UDS-IS11, with a BlueSCSI or a
# real disk on its cable) as C: in DOSBox-X.
#
#   .\dev_scsi.ps1                                   # C: is the disk, then the prompt
#   .\dev_scsi.ps1 -Format                           # the same for a blank disk: makes a DOS partition on it first
#   .\dev_scsi.ps1 -Dir D:\GAMES\KEEN                # D: is that folder of this PC, to copy from (XCOPY D:\ C:\KEEN\ /S)
#   .\dev_scsi.ps1 -Dir D:\GAMES\KEEN -CopyTo KEEN   # and copies all of it to C:\KEEN
#   .\dev_scsi.ps1 -Run KEEN\KEEN4E                  # starts a program on the disk
#   .\dev_scsi.ps1 -ReadOnly                         # nothing is written to the disk
#   .\dev_scsi.ps1 -ScsiPort 0x320                  # the card at that ISA port: 0x280, 0x340, 0x220 or 0x320
#   .\dev_scsi.ps1 -DryRun                           # print what would run, touch nothing
#
# The card's wake-up port 779h is open only if this boot was set up for it: this
# script does that in a fresh boot (`it8888ctl setup scsi`).  In a boot that was
# set up without it, power off at the wall for 30 s first.  That setup closes the
# PicoGUS's control port, so the PicoGUS stays in the mode it is in.
#
# The card goes to the first of the ports 280h, 340h, 220h and 320h that no other card has,
# so a GUS and a Sound Blaster can stay in (since 2026-12-30).  At 320h it covers the MIDI port
# 330h: no MIDI on the PicoGUS or the Sound Blaster until the power was off.
#
# What DOS writes is on the disk within half a second, and is read back and
# compared.  A disk with anything in its first 64 KB is never formatted.
# Sound is DOSBox-X's own, out of Windows' sound output.
# In DOSBox-X: ISASCSI /? for the rest (another disk on the cable, counters).
#
# Elevated, DOSBox-X closed.  Report: software\testbed\hdd\last-report.txt, and on
# the clipboard.  Works in Windows PowerShell 5.1 and PowerShell 7.

param(
    [switch]$Format,         # a blank disk: one FAT16 partition, then C:
    [string]$Dir = "",       # a folder on this PC: D: in the guest
    [string]$CopyTo = "",    # -Dir: copy all of it to this folder of the disk
    [string]$Run = "",       # what to type at C:; "GAME\PLAY" goes into the folder GAME first
    [switch]$ReadOnly,
    [ValidateRange(-1, 6)][int]$Id = -1,   # the disk's SCSI ID; -1 = the first one
    [ValidateSet(0, 0x280, 0x220, 0x320, 0x340)][int]$ScsiPort = 0,   # the card's ISA port; 0 = a free one
    [switch]$Slow,           # every byte by hand, not through the chip's buffer
    [string]$Machine = "",   # DOSBox-X's machine, e.g. tandy, ega, cga
    [string]$Cycles = "30000",
    [string]$Slot = "",      # which ISA8888, when there are several
    [switch]$KeepAspm,
    [switch]$DryRun
)
$ErrorActionPreference = "Stop"
$here   = Split-Path -Parent $MyInvocation.MyCommand.Path
. (Join-Path $here "..\..\..\drivers\windows\win10-kmdf\it8888vdma\tests\card_pick.ps1")
$ctl    = Join-Path $here "..\..\..\drivers\windows\win10-kmdf\it8888vdma\dist\Debug_x64\it8888ctl.exe"
$dosbox = Join-Path $here "..\upstream\bin\x64\Release SDL2\dosbox-x.exe"
$conf   = Join-Path $here "..\conf\scsi.conf"
$t      = Join-Path $here "..\..\..\testbed\hdd"
$trace  = Join-Path $t "trace.txt"
$log    = Join-Path $t "isa8888.log"
$report = Join-Path $t "last-report.txt"

$out = New-Object System.Collections.Generic.List[string]
function Say([string]$s) { Write-Host $s; $out.Add($s) }
function Finish([int]$code = 1) {
    if ($DryRun) { Write-Host "`n(dry run: nothing was run, no report written)"; exit $code }
    $out | Set-Content -Encoding UTF8 $report
    try { ($out -join "`r`n") | Set-Clipboard } catch {}
    Write-Host "`nReport copied to clipboard, paste it to Claude.  (Also saved as $report)"
    exit $code
}
# it8888ctl, as text; its logs go to the temp folder.  Only the exit code decides:
# Windows PowerShell 5.1 makes an error record of each line on stderr.
function Ctl([string[]]$a) {
    $ErrorActionPreference = "Continue"
    Push-Location $env:TEMP
    try { return @(& $script:ctl @a 2>&1 | ForEach-Object { if ($_ -is [System.Management.Automation.ErrorRecord]) { $_.Exception.Message } else { "$_" } }) } finally { Pop-Location }
}

if ("$Run$CopyTo" -match '"') { Write-Host "-Run and -CopyTo: no quotation marks." -ForegroundColor Red; exit 2 }
if ($CopyTo -and -not $Dir) { Write-Host "-CopyTo needs -Dir, the folder to copy." -ForegroundColor Red; exit 2 }
if ($CopyTo -and $CopyTo -notmatch '^[A-Za-z0-9_\-]{1,8}(\\[A-Za-z0-9_\-]{1,8})*$') { Write-Host "-CopyTo: a folder name DOS can have, such as KEEN or GAMES\KEEN." -ForegroundColor Red; exit 2 }
if ($ReadOnly -and ($Format -or $CopyTo)) { Write-Host "-ReadOnly does not go with -Format or -CopyTo." -ForegroundColor Red; exit 2 }
if ($Dir) {
    if (-not (Test-Path $Dir -PathType Container)) { Write-Host "No folder $Dir" -ForegroundColor Red; exit 2 }
    $Dir = (Resolve-Path $Dir).Path
    if ($Dir -match '^[A-Za-z]:\\?$') { Write-Host "-Dir: name a folder, not a whole drive." -ForegroundColor Red; exit 2 }
}

Say "=== SCSI disk in DOSBox-X, $(Get-Date -Format 'yyyy-MM-dd HH:mm:ss')$(if ($DryRun) { ' (DRY RUN)' }) ==="
$alias = 0x8000
$at = $(if ($ScsiPort) { $ScsiPort } else { 0x340 })      # where the card answers on the ISA bus
if (-not $DryRun) {
    foreach ($p in @($ctl, $dosbox, $conf)) { if (-not (Test-Path $p)) { Say "MISSING: $p"; Finish } }
    $ctl = (Resolve-Path $ctl).Path
    $me = New-Object Security.Principal.WindowsPrincipal([Security.Principal.WindowsIdentity]::GetCurrent())
    if (-not $me.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) { Say "Run this in an elevated PowerShell (Run as administrator)."; Finish }
    if (Get-Process dosbox-x, it8888ctl -ErrorAction SilentlyContinue) { Say "Close DOSBox-X and it8888ctl first (the driver allows one user at a time)."; Finish }
    if (-not (Select-String -Path $ctl -SimpleMatch -Quiet "the first of these that no other card has")) { Say "This it8888ctl.exe is older than the script: build it (docs\isa8888\testbed.md)."; Finish }

    $isa = Select-IsaCard $ctl $Slot
    if (-not $isa.Ok) { Say $isa.Why; Finish }
    if ($isa.Text) { Say $isa.Text }
    $no = Protect-IsaCard $ctl $isa
    if ($no) { Say $no; Finish }
    $which = $(if ($isa.Slot) { $isa.Slot } else { "$($isa.Number)" })
    $ev = Get-WinEvent -FilterHashtable @{LogName='System'; ProviderName='Microsoft-Windows-Kernel-Boot'; Id=27} -MaxEvents 1 -ErrorAction SilentlyContinue
    $boot = if ($ev) { $ev.TimeCreated.ToString("o") } else { (Get-CimInstance Win32_OperatingSystem).LastBootUpTime.ToString("o") }
    $u = Use-IsaSetup $ctl $isa $boot @() { param($x) Say $x } -Scsi
    if (-not $u.Ok) { Say $u.Why; Finish }
    if (-not $KeepAspm) { $null = Ctl @("card=$which", "aspm", "off") }   # port accesses twice as fast; until the next boot

    # wakes the card (once per boot is enough) and looks at the bus and every drive on it
    Say "> it8888ctl card=$which scsi-test     (wakes the card and looks at its drives, about 10 s)"
    $s = Ctl (@("card=$which", "scsi-test") + @(if ($ScsiPort) { "0x{0:x}" -f $ScsiPort }))
    $end = "$(@($s | Where-Object { $_ -match '^RESULT: ' }) | Select-Object -Last 1)"
    $s | Where-Object { $_ -match '^ID \d|blocks of|fast reading|^\s+\d+ small |^FAST MODE|^RESULT|is taken by|^card at' } | ForEach-Object { Say "  $_" }
    if ($end -notmatch '^RESULT: PASS') { $s | Where-Object { $_ -notmatch '^ID \d|blocks of|fast reading|^\s+\d+ small |^FAST MODE|^RESULT|is taken by|^card at' } | ForEach-Object { Say "  $_" }; Say "The SCSI card is not in order: see above. Not started."; Finish }
    if ($s -match '^FAST MODE: none') { $Slow = $true }      # it would only fail again
    $where = @($s | ForEach-Object { if ($_ -match '^card at ([0-9A-F]+)h .*: a 5380 at \+0') { $Matches[1] } }) | Select-Object -Last 1
    if ($where) { $at = [Convert]::ToInt32($where, 16) }
    if (-not ($s -match '^ID \d')) { Say "No drive answers on the SCSI cable. Not started."; Finish }
    if ("$(Ctl @("card=$which", "alias"))" -match "0x([1-9a-fA-F]000)") { $alias = [Convert]::ToInt32($Matches[1], 16) }
}

# The card's ports where no DOS program looks: guest 1340h-134Fh (1280h for 280h), and the glue uses them there.
# 1379h and 1779h are 379h and 779h, for the wake-up.
$guest = 0x1000 + $at
$dbArgs = @("-conf", $conf, "-set", "log logfile=$log", "-set", "isa8888 trace file=$trace",
            "-set", "cpu cycles=$(if ($Cycles -match '^\d+$') { "fixed $Cycles" } else { $Cycles })",
            "-set", ("isa8888 alias={0:x4}" -f $alias), "-set", ("isa8888 ports={0:x4}-{1:x4}:{2:x4},1379:{3:x4},1779:{4:x4}" -f $guest, ($guest + 15), ($alias + $at), ($alias + 0x379), ($alias + 0x779)), "-set", ("isa8888 scsi port={0:x4}" -f $guest), "-set", "isa8888 scsi wake=1779")
if ($Slow) { $dbArgs += @("-set", "isa8888 scsi fast=false") }
if ($Slot) { $dbArgs += @("-set", "isa8888 slot=$which") }
if ($Machine) { $dbArgs += @("-set", "dosbox machine=$Machine") }

if ($Dir) { $dbArgs += @("-c", "mount d `"$Dir`""); Say "D: is $Dir" }
$dbArgs += @("-c", "isascsi c$(if ($Id -ge 0) { " /id:$Id" })$(if ($Format) { ' /format' })$(if ($ReadOnly) { ' /r' })")
if ($CopyTo) { $dbArgs += @("-c", "if exist c:\nul xcopy d:\*.* c:\$CopyTo\ /s /e /i /y"); Say "All of D: is copied to C:\$CopyTo first (about 5 to 10 s for each MB)." }
$dbArgs += @("-c", "c:")
if ($Run) {
    if ($Run -match '^\\?([^\s]+)\\([^\\\s]+(\s.*)?)$') { $dbArgs += @("-c", "cd \$($Matches[1])", "-c", $Matches[2]) } else { $dbArgs += @("-c", $Run) }
}
Say "C: is the SCSI disk$(if ($Run) { ", running $Run" })"

foreach ($f in @($trace, $log)) {          # never overwrite an old one
    if (Test-Path $f) {
        $new = [IO.Path]::GetFileNameWithoutExtension($f) + "-" + (Get-Item $f).LastWriteTime.ToString("yyyyMMdd-HHmmss") + [IO.Path]::GetExtension($f)
        if (-not $DryRun) { Rename-Item $f $new -Force }
    }
}
$quoted = $dbArgs | ForEach-Object { if ($_ -match '[\s=]') { "`"$($_ -replace '"', '\"')`"" } else { $_ } }
Say "> dosbox-x $($quoted -join ' ')"
if ($DryRun) { Finish 0 }
Say "Close the DOSBox-X window when you are done."
$p = Start-Process -FilePath $dosbox -ArgumentList $quoted -WorkingDirectory $t -PassThru
$p.WaitForExit()
Say "DOSBox-X exited (code $($p.ExitCode))."
$l = @($(if (Test-Path $log) { Select-String -Path $log -Pattern 'ISA8888: ' | ForEach-Object { $_.Line } }))
$l | Select-Object -Last 25 | ForEach-Object { Say $_ }
if (-not ($l -match 'guest ports')) { Say "RESULT: FAIL, the ports did not reach DOSBox-X (see above)"; Finish }
if ($l -match 'NO MORE CARD ACCESS|not answering|CARD ACCESS STOPPED|SCSI: a card access failed') { Say "RESULT: FAIL, the card stopped answering. Save your work, shut down, power off at the wall for 30 s, and boot."; Finish }
if (-not ($l -match 'ISA8888: SCSI: ')) { Say "RESULT: FAIL, this DOSBox-X is older than the script. Rebuild it with software\emulators\dosbox-x\build.ps1."; Finish }
if ($l -match 'SCSI: not mounted: this disk is blank') { Say "RESULT: the disk is blank. Run this again with -Format to make a DOS partition on it."; Finish }
if (-not ($l -match 'SCSI: [C-Y]: is the SCSI disk')) { Say "RESULT: FAIL, the disk did not become a drive: $("$($l -match 'SCSI: not mounted: ' | Select-Object -Last 1)" -replace '^.*not mounted: ', '')"; Finish }
if ($l -match 'could not be written|was not written|cannot be read') { Say "RESULT: FAIL, part of the disk could not be read or written (see above)"; Finish }
if ($l -match 'came back different|goes on by hand') { Say "RESULT: the disk works, but not through the chip's buffer all the time (see above); nothing was lost."; Finish 0 }
Say "RESULT: PASS, the SCSI disk works as a drive"
Finish 0
