# dev_ide.ps1: a CompactFlash card (in a CF-to-IDE adapter) or a hard disk on the IDE
# port of a sound card, such as a Sound Blaster CT2940, as C: in DOSBox-X.
#
#   .\dev_ide.ps1                                    # C: is the disk, then the prompt
#   .\dev_ide.ps1 -Format                            # the same for a blank disk: makes a DOS partition on it first
#   .\dev_ide.ps1 -Format -Erase                     # ... also if there is something on it: ALL OF IT IS LOST
#   .\dev_ide.ps1 -Dir D:\GAMES\KEEN                 # D: is that folder of this PC, to copy from (XCOPY D:\ C:\KEEN\ /S)
#   .\dev_ide.ps1 -Dir D:\GAMES\KEEN -CopyTo KEEN    # and copies all of it to C:\KEEN
#   .\dev_ide.ps1 -Run KEEN\KEEN4E                   # starts a program on the disk
#   .\dev_ide.ps1 -ReadOnly                          # nothing is written to the disk
#   .\dev_ide.ps1 -DryRun                            # print what would run, touch nothing
#
# The card needs all 16 data lines.  This script does the card setup in a fresh boot;
# a boot that was set up for a SCSI card (`setup scsi`) has the IDE ports closed: power
# off at the wall for 30 s first.  Other cards may stay in; DOSBox-X does not use them here.
#
# What DOS writes is on the disk within half a second, and is read back and compared.
# The partition is FAT16, 2 GB at most; the rest of a bigger card stays unused.
# Sound is DOSBox-X's own, out of Windows' sound output.
# In DOSBox-X: ISAIDE /? for the rest (a slave drive, counters).
#
# Elevated, DOSBox-X closed.  Report: software\testbed\hdd\last-report.txt, and on
# the clipboard.  Works in Windows PowerShell 5.1 and PowerShell 7.

param(
    [switch]$Format,         # a blank disk: one FAT16 partition, then C:
    [switch]$Erase,          # -Format: whatever is on the disk is lost
    [string]$Dir = "",       # a folder on this PC: D: in the guest
    [string]$CopyTo = "",    # -Dir: copy all of it to this folder of the disk
    [string]$Run = "",       # what to type at C:; "GAME\PLAY" goes into the folder GAME first
    [switch]$ReadOnly,
    [switch]$Slave,          # the second drive on the cable; without it the first hard disk there is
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
$conf   = Join-Path $here "..\conf\ide.conf"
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
if ($Erase -and -not $Format) { Write-Host "-Erase goes with -Format." -ForegroundColor Red; exit 2 }
if ($Dir) {
    if (-not (Test-Path $Dir -PathType Container)) { Write-Host "No folder $Dir" -ForegroundColor Red; exit 2 }
    $Dir = (Resolve-Path $Dir).Path
    if ($Dir -match '^[A-Za-z]:\\?$') { Write-Host "-Dir: name a folder, not a whole drive." -ForegroundColor Red; exit 2 }
}

Say "=== IDE disk in DOSBox-X, $(Get-Date -Format 'yyyy-MM-dd HH:mm:ss')$(if ($DryRun) { ' (DRY RUN)' }) ==="
$alias = 0x8000; $port = 0x85E8; $ctlPort = 0x87EE
if (-not $DryRun) {
    foreach ($p in @($ctl, $dosbox, $conf)) { if (-not (Test-Path $p)) { Say "MISSING: $p"; Finish } }
    $ctl = (Resolve-Path $ctl).Path
    $me = New-Object Security.Principal.WindowsPrincipal([Security.Principal.WindowsIdentity]::GetCurrent())
    if (-not $me.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) { Say "Run this in an elevated PowerShell (Run as administrator)."; Finish }
    if (Get-Process dosbox-x, it8888ctl -ErrorAction SilentlyContinue) { Say "Close DOSBox-X and it8888ctl first (the driver allows one user at a time)."; Finish }
    if (-not (Select-String -Path $ctl -SimpleMatch -Quiet "ide-test [0x1E8|0x1F0]")) { Say "This it8888ctl.exe is older than the script: build it (docs\isa8888\testbed.md)."; Finish }

    $isa = Select-IsaCard $ctl $Slot
    if (-not $isa.Ok) { Say $isa.Why; Finish }
    if ($isa.Text) { Say $isa.Text }
    $no = Protect-IsaCard $ctl $isa
    if ($no) { Say $no; Finish }
    $which = $(if ($isa.Slot) { $isa.Slot } else { "$($isa.Number)" })
    $ev = Get-WinEvent -FilterHashtable @{LogName='System'; ProviderName='Microsoft-Windows-Kernel-Boot'; Id=27} -MaxEvents 1 -ErrorAction SilentlyContinue
    $boot = if ($ev) { $ev.TimeCreated.ToString("o") } else { (Get-CimInstance Win32_OperatingSystem).LastBootUpTime.ToString("o") }
    $u = Use-IsaSetup $ctl $isa $boot @() { param($x) Say $x }
    if (-not $u.Ok) { Say $u.Why; Finish }
    if (-not $KeepAspm) { $null = Ctl @("card=$which", "aspm", "off") }   # port accesses twice as fast; until the next boot

    # switches the IDE part of the card on (once per boot is enough) and reads from the drive
    Say "> it8888ctl card=$which ide-test     (switches the port on and looks at the drives)"
    $s = Ctl @("card=$which", "ide-test")
    $s | ForEach-Object { Say "  $_" }
    if ("$(@($s | Where-Object { $_ -match '^RESULT: ' }) | Select-Object -Last 1)" -notmatch '^RESULT: PASS') { Say "The IDE port is not in order: see above. Not started."; Finish }
    if (-not ($s -match '\(hard disk\)$')) { Say "No hard disk or CompactFlash card on the IDE cable. Not started."; Finish }
    # where the PC sees them: "[registers 85E8 87EE; ...", or "IDE at 1F0h (85F0): a drive answers"
    $l1 = @($s | Where-Object { $_ -match '^IDE part .*\[registers ' })
    $l2 = @($s | Where-Object { $_ -match '^IDE at 1[EF][08]h .*: a drive answers' })
    if ($l1 -and $l1[0] -match '\[registers ([0-9A-F]{4}) ([0-9A-F]{4});') { $port = [Convert]::ToInt32($Matches[1], 16); $ctlPort = [Convert]::ToInt32($Matches[2], 16) }
    elseif ($l2 -and $l2[0] -match '\(([0-9A-F]{4})\)') { $port = [Convert]::ToInt32($Matches[1], 16); $ctlPort = $port - ($port -band 0xFFF) + $(if (($port -band 0xF) -eq 0) { 0x7F6 } else { 0x7EE }) }
    else { Say "The IDE port's address is not in the lines above. Not started."; Finish }
    if ("$(Ctl @("card=$which", "alias"))" -match "0x([1-9a-fA-F]000)") { $alias = [Convert]::ToInt32($Matches[1], 16) }
}

# The card's ports where no DOS program looks: guest 1340h-1347h and 1348h, and the glue uses them there.
$dbArgs = @("-conf", $conf, "-set", "log logfile=$log", "-set", "isa8888 trace file=$trace",
            "-set", "cpu cycles=$(if ($Cycles -match '^\d+$') { "fixed $Cycles" } else { $Cycles })",
            "-set", ("isa8888 alias={0:x4}" -f $alias), "-set", ("isa8888 ports=1340-1347:{0:x4},1348:{1:x4}" -f $port, $ctlPort), "-set", "isa8888 ide port=1340", "-set", "isa8888 ide control=1348")
if ($Slot) { $dbArgs += @("-set", "isa8888 slot=$which") }
if ($Machine) { $dbArgs += @("-set", "dosbox machine=$Machine") }

if ($Dir) { $dbArgs += @("-c", "mount d `"$Dir`""); Say "D: is $Dir" }
$dbArgs += @("-c", "isaide c$(if ($Slave) { ' /slave' })$(if ($Format) { ' /format' })$(if ($Erase) { ' /erase' })$(if ($ReadOnly) { ' /r' })")
if ($CopyTo) { $dbArgs += @("-c", "if exist c:\nul xcopy d:\*.* c:\$CopyTo\ /s /e /i /y"); Say "All of D: is copied to C:\$CopyTo first (about 5 to 10 s for each MB)." }
$dbArgs += @("-c", "c:")
if ($Run) {
    if ($Run -match '^\\?([^\s]+)\\([^\\\s]+(\s.*)?)$') { $dbArgs += @("-c", "cd \$($Matches[1])", "-c", $Matches[2]) } else { $dbArgs += @("-c", $Run) }
}
Say "C: is the IDE disk$(if ($Run) { ", running $Run" })"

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
if ($l -match 'NO MORE CARD ACCESS|not answering|CARD ACCESS STOPPED|IDE: a card access failed') { Say "RESULT: FAIL, the card stopped answering. Save your work, shut down, power off at the wall for 30 s, and boot."; Finish }
if (-not ($l -match 'ISA8888: IDE: ')) { Say "RESULT: FAIL, this DOSBox-X is older than the script. Rebuild it with software\emulators\dosbox-x\build.ps1."; Finish }
if ($l -match 'IDE: not mounted: this disk is blank') { Say "RESULT: the disk is blank. Run this again with -Format to make a DOS partition on it."; Finish }
if ($l -match 'IDE: not mounted: this disk is not blank') { Say "RESULT: there is something on the disk, so it was not formatted. -Format -Erase does it all the same, and all on it is lost."; Finish }
if (-not ($l -match 'IDE: [C-Y]: is the IDE disk')) { Say "RESULT: FAIL, the disk did not become a drive: $("$($l -match 'IDE: not mounted: ' | Select-Object -Last 1)" -replace '^.*not mounted: ', '')"; Finish }
if ($l -match 'could not be written|was not written|cannot be read') { Say "RESULT: FAIL, part of the disk could not be read or written (see above)"; Finish }
if ($l -match 'came back different|it worked again') { Say "RESULT: the disk works, but some of it had to be sent twice (see above); nothing was lost."; Finish 0 }
Say "RESULT: PASS, the IDE disk works as a drive"
Finish 0
