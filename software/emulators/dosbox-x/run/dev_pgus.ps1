# dev_pgus.ps1: DOS games in DOSBox-X on a PicoGUS's other parts: Tandy 3-voice,
# CMS/Game Blaster, AdLib, MIDI, the joystick and the CD-ROM drive.  Its GUS has dev_gus_doom.ps1
# (-Joy adds the joystick there), its Sound Blaster dev_sb.ps1.
#
#   .\dev_pgus.ps1 psg                    # a test program: Tandy, CMS, then the joystick
#   .\dev_pgus.ps1 adlib                  # Doom with its music on the AdLib, its effects on the PC speaker
#   .\dev_pgus.ps1 adlib -Joy             # and played with the gamepad
#   .\dev_pgus.ps1 midi                   # Doom with its music out of the MIDI jack (needs a synthesizer)
#   .\dev_pgus.ps1 psg -Dir D:\GAMES\MI -Run MONKEY           # your own game: D: in DOSBox-X is that folder
#   .\dev_pgus.ps1 psg -Dir D:\GAMES\KQ -Run KQ4 -Machine tandy   # a game with Tandy graphics
#   .\dev_pgus.ps1 adlib -Dir D:\GAMES\KEEN -Run KEEN4E -Speaker   # with the PC speaker for a game that uses it
#   .\dev_pgus.ps1 adlib -Test            # the test program instead of Doom
#   .\dev_pgus.ps1 usb                    # the CD-ROM drive: D: is the disc on the USB stick in the PicoGUS
#   .\dev_pgus.ps1 usb -Run SETUP         # and starts a program on it; C: is software\testbed\hdd\cd
#   .\dev_pgus.ps1 usb -Dir D:\GAMES\X -Run X   # an installed game that wants its CD: C: is that folder, D: the disc
#   .\dev_pgus.ps1 psg -DryRun            # print what would run, touch nothing
#
# What each mode gives a game:
#   psg    Tandy at C0h, 1E0h and 2C0h, CMS at 220h, MIDI at 330h, joystick at 201h
#   adlib  AdLib at 388h, MIDI, joystick
#   midi   MIDI, joystick
#   usb    CD-ROM drive, MIDI, joystick.  The disc is an .iso, or a .bin with its .cue,
#          in the top folder of a FAT32 USB stick in the PicoGUS (the first by name).
#          CD music comes out of the PicoGUS's jack.
#
# No mode here plays recorded sounds of a game, so Doom's effects are the PC speaker's, as on
# an AdLib PC: DOSBox-X plays them on Windows' own sound output, not the card's jack.
#
# The PicoGUS is switched to the mode first if it is in another one (about 15 s,
# no power-off).  The gamepad goes into the PicoGUS's own USB socket.
# Elevated, DOSBox-X closed.  Report: software\testbed\hdd\last-report.txt, and on
# the clipboard.
#
# Works in Windows PowerShell 5.1 and PowerShell 7.

param(
    [Parameter(Mandatory = $true, Position = 0)][ValidateSet("psg", "adlib", "midi", "usb")][string]$Mode,
    [string]$Dir = "",       # a folder on this PC with a DOS program: D: in the guest, C: in usb mode
    [string]$Run = "",       # what to type there; without it you get the prompt
    [switch]$Test,           # PGPLAY, the test program
    [switch]$Joy,            # Doom: play with the gamepad (it asks you to centre it first)
    [switch]$Speaker,        # -Dir: DOSBox-X's PC speaker on, out of Windows' sound output (Doom always has it)
    [string]$Machine = "",   # DOSBox-X's machine, e.g. tandy, ega, cga
    [string]$Cycles = "30000",
    [ValidateRange(0, 15)][int]$MusicVol = 12,   # Doom's
    [string]$Slot = "",      # which ISA8888, when there are several
    [switch]$KeepAspm,
    [switch]$DryRun
)
$ErrorActionPreference = "Stop"
$here   = Split-Path -Parent $MyInvocation.MyCommand.Path
. (Join-Path $here "..\..\..\drivers\windows\win10-kmdf\it8888vdma\tests\card_pick.ps1")
$ctl    = Join-Path $here "..\..\..\drivers\windows\win10-kmdf\it8888vdma\dist\Debug_x64\it8888ctl.exe"
$dosbox = Join-Path $here "..\upstream\bin\x64\Release SDL2\dosbox-x.exe"
$conf   = Join-Path $here "..\conf\pgus.conf"
$bed    = Join-Path $here "..\..\..\testbed"
$t      = Join-Path $bed "hdd"
$trace  = Join-Path $t "trace.txt"
$log    = Join-Path $t "isa8888.log"
$report = Join-Path $t "last-report.txt"
$doom   = Join-Path $t "doom"
$patternHash = "096CDFD3AD8669810FD1CACADF68077ACA89B5662E472D95F008A6ADD1444B3D"   # PATTERN.BIN on PGTEST.ISO
$fw     = @{ psg = "psg"; adlib = "adlib"; midi = "mpu401"; usb = "usb" }[$Mode]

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

if ($Run -and -not $Dir -and ($Mode -ne "usb" -or $Test)) { Write-Host "-Run needs -Dir, the folder the program is in." -ForegroundColor Red; exit 2 }
if ($Test -and $Dir) { Write-Host "-Test or -Dir, not both." -ForegroundColor Red; exit 2 }
if ($Run -match '"') { Write-Host "-Run: no quotation marks." -ForegroundColor Red; exit 2 }
if ($Dir) {
    if (-not (Test-Path $Dir -PathType Container)) { Write-Host "No folder $Dir" -ForegroundColor Red; exit 2 }
    $Dir = (Resolve-Path $Dir).Path
    if ($Dir -match '^[A-Za-z]:\\?$') { Write-Host "-Dir: name a folder, not a whole drive." -ForegroundColor Red; exit 2 }
}
$isCd = $Mode -eq "usb" -and -not $Test
$isDoom = -not $Dir -and -not $Test -and $Mode -in "adlib", "midi"
if ($Joy -and -not $isDoom) { Write-Host "-Joy is for Doom. The joystick port is there for every program: choose joystick in the program." -ForegroundColor Red; exit 2 }

Say "=== PicoGUS in $Mode mode in DOSBox-X, $(Get-Date -Format 'yyyy-MM-dd HH:mm:ss')$(if ($DryRun) { ' (DRY RUN)' }) ==="
if ($isDoom -and -not $DryRun -and -not (Test-Path (Join-Path $doom "DOOM.EXE"))) { Say "No DOOM.EXE in $doom (software\testbed\fetch.ps1). -Test runs the test program."; Finish }
$alias = 0x8000
if (-not $DryRun) {
    foreach ($p in @($ctl, $dosbox, $conf)) { if (-not (Test-Path $p)) { Say "MISSING: $p"; Finish } }
    $ctl = (Resolve-Path $ctl).Path
    $me = New-Object Security.Principal.WindowsPrincipal([Security.Principal.WindowsIdentity]::GetCurrent())
    if (-not $me.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) { Say "Run this in an elevated PowerShell (Run as administrator)."; Finish }
    if (Get-Process dosbox-x, it8888ctl -ErrorAction SilentlyContinue) { Say "Close DOSBox-X and it8888ctl first (the driver allows one user at a time)."; Finish }
    if (-not (Select-String -Path $ctl -SimpleMatch -Quiet "pgus-set [joy")) { Say "This it8888ctl.exe has no pgus-set yet: build it (docs\isa8888\testbed.md)."; Finish }

    $isa = Select-IsaCard $ctl $Slot
    if (-not $isa.Ok) { Say $isa.Why; Finish }
    if ($isa.Text) { Say $isa.Text }
    $no = Protect-IsaCard $ctl $isa
    if ($no) { Say $no; Finish }
    $which = $(if ($isa.Slot) { $isa.Slot } else { "$($isa.Number)" })
    $ev = Get-WinEvent -FilterHashtable @{LogName='System'; ProviderName='Microsoft-Windows-Kernel-Boot'; Id=27} -MaxEvents 1 -ErrorAction SilentlyContinue
    $boot = if ($ev) { $ev.TimeCreated.ToString("o") } else { (Get-CimInstance Win32_OperatingSystem).LastBootUpTime.ToString("o") }
    $u = Use-IsaSetup $ctl $isa $boot @("pgus") { param($x) Say $x }
    if (-not $u.Ok) { Say $u.Why; Finish }

    # the mode it is in, and the joystick port on (off after each start of the card)
    $get = { @(Ctl @("card=$which", "pgus-set", "joy=1")) }
    $s = & $get
    if ("$($s -match '^PicoGUS: ')" -notmatch "picogus-$fw") {
        $was = "$($s -match '^PicoGUS: ')" -replace '^PicoGUS: .*, (.*)$', '$1'
        if (-not $was) { $s | ForEach-Object { Say "  $_" }; Say "No PicoGUS answers. Not started."; Finish }
        Say "The PicoGUS is in ${was}: switching it, about 15 s"
        & (Join-Path $bed "picogus_mode.ps1") $Mode -Slot $(if ($isa.Slot -or $isa.Count -gt 1) { $which } else { "" }) | Out-Null
        if ($LASTEXITCODE -ne 0) { Say "The PicoGUS was not switched: run software\testbed\picogus_mode.ps1 $Mode to see why. Not started."; Finish }
        $s = & $get
    }
    if ($s -notcontains "RESULT: OK" -or "$($s -match '^PicoGUS: ')" -notmatch "picogus-$fw") { $s | ForEach-Object { Say "  $_" }; Say "The PicoGUS did not take the joystick setting. Not started."; Finish }
    Say "$($s -match '^PicoGUS: ')"
    if ("$(Ctl @("card=$which", "alias"))" -match "0x([1-9a-fA-F]000)") { $alias = [Convert]::ToInt32($Matches[1], 16) }
    if (-not $KeepAspm) { $null = Ctl @("card=$which", "aspm", "off") }   # port accesses twice as fast; until the next boot
}

# Guest port -> real port.  Real ports alias+380h-3FFh are the IT8888's own DMA
# registers and the setup opens some others 400h higher only (core setup.h); the
# card sees the low ten bits either way.
function At([int]$isaPort) { "{0:x4}" -f ($alias + $isaPort + $(if ($isaPort -ge 0x280) { 0x400 } else { 0 })) }
$ports = @("330-331:{0:x4}" -f ($alias + 0x330)) + @("201")
if ($Mode -eq "psg") { $ports += @("c0-c7:$(At 0x2C0)", "1e0-1e7:$(At 0x2C0)", "2c0-2c7:$(At 0x2C0)", "220-22f") }
if ($isCd) { $ports += "250-253" }
if ($Mode -eq "adlib") { $ports += "388-38b:$(At 0x388)" }

$dbArgs = @("-conf", $conf, "-set", "log logfile=$log", "-set", "isa8888 trace file=$trace",
            "-set", "cpu cycles=$(if ($Cycles -match '^\d+$') { "fixed $Cycles" } else { $Cycles })",
            "-set", ("isa8888 alias={0:x4}" -f $alias), "-set", "isa8888 ports=$($ports -join ',')")
if ($Slot) { $dbArgs += @("-set", "isa8888 slot=$which") }
if ($Machine) { $dbArgs += @("-set", "dosbox machine=$Machine") }

if ($isDoom -or $Speaker) { $dbArgs += @("-set", "mixer nosound=false", "-set", "speaker pcspeaker=true") }

if ($isCd) {
    # C: is a folder on this PC and D: the disc.  Without a program to run: the disc's
    # files, and PATTERN.BIN of the test disc is copied, to be compared below.
    $c = $(if ($Dir) { $Dir } else { Join-Path $t "cd" })
    $pattern = Join-Path $c "PATTERN.BIN"
    if (-not $Dir -and -not $DryRun) {
        $null = New-Item -ItemType Directory -Force $c
        if (-not $Run -and (Test-Path $pattern)) { Remove-Item $pattern -Force }      # the last test's copy
    }
    $dbArgs += @("-c", "mount c `"$c`"", "-c", "imgmount d ISA8888-CD -t iso")
    if ($Dir) { $dbArgs += @("-c", "c:") } else { $dbArgs += @("-c", "d:") }
    if ($Run) { $dbArgs += @("-c", $Run) } elseif (-not $Dir) { $dbArgs += @("-c", "dir", "-c", "if exist d:\pattern.bin copy /y d:\pattern.bin c:\pattern.bin") }
    Say "D: is the disc in the PicoGUS, C: is $c$(if ($Run) { ", running $Run" })"
    if (-not $Run -and -not $Dir) { Say "The test disc's big file is copied to C: first (4 MB, about 25 s). Then you have the prompt: DIR, TYPE README.TXT." }
} elseif ($Dir) {
    $dbArgs += @("-c", "mount d `"$Dir`"", "-c", "d:")
    if ($Run) { $dbArgs += @("-c", $Run) }
    Say "D: is $Dir$(if ($Run) { ", running $Run" })"
    Say "In the program's setup choose: $(@{ psg = 'Tandy 3-voice, or CMS / Game Blaster (220)'; adlib = 'AdLib'; midi = 'Roland MT-32, MPU-401 or General MIDI (330)' }[$Mode])."
} elseif ($isDoom) {
    $orig = Join-Path $doom "DEFAULT.ORG"
    if (-not (Test-Path $orig)) { $orig = Join-Path $doom "DEFAULT.CFG" }
    $dev = $(if ($Mode -eq "adlib") { 2 } else { 8 })      # Doom's numbers: 1 PC speaker, 2 AdLib, 8 General MIDI
    if (-not $DryRun) {
        (Get-Content $orig) -replace '^(snd_sfxdevice\s+)\d+', '${1}1' -replace '^(snd_musicdevice\s+)\d+', "`${1}$dev" `
            -replace '^(snd_mport\s+)-?\d+', '${1}816' -replace '^(music_volume\s+)\d+', "`${1}$MusicVol" `
            -replace '^(use_joystick\s+)\d+', "`${1}$([int][bool]$Joy)" -replace '^(joyb_use\s+)\d+', '${1}1' -replace '^(joyb_strafe\s+)\d+', '${1}3' | Set-Content -Encoding ascii (Join-Path $doom "DOOMPGUS.CFG")
    }
    $dbArgs += @("-c", "mount c `"$doom`"", "-c", "c:", "-c", "doom -config doompgus.cfg")
    Say "Doom: music on the PicoGUS's $(if ($Mode -eq 'adlib') { 'AdLib' } else { 'MIDI port' }), from the card."
    Say "Effects: the PC speaker's beeps, as on an AdLib PC. They come out of Windows' own sound output, not the PicoGUS's jack."
    if ($Joy) {
        Say "Doom asks for the joystick first: centre it and press A, then push it up left and press A, then down right and press A."
        Say "Buttons: A fires, B opens doors, hold X to run, hold Y to move sideways."
    }
} else {
    $what = @{ psg = "TCJ"; adlib = "AJ"; midi = "MIJ"; usb = "J" }[$Mode]
    $dbArgs += @("-c", "mount d `"$(Join-Path $t 'apps\pgplay\c')`"", "-c", "d:", "-c", "PGPLAY $what")
    Say "PGPLAY: $(@{ psg = 'C E G C on the Tandy chip, then on the CMS, then'; adlib = 'C E G C on the AdLib, then'; midi = 'C E G C out of the MIDI jack, then four chords that the card asks for by interrupt (it says PASS or FAIL), then'; usb = '' }[$Mode]) the joystick's numbers. Any key ends it."
}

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
if (-not ($l -match 'guest ports')) { Say "RESULT: FAIL, the ports did not reach the game (see above)"; Finish }
if ($l -match 'NO MORE CARD ACCESS|not answering|CARD ACCESS STOPPED') { Say "RESULT: FAIL, the card stopped answering. Save your work, shut down, power off at the wall for 30 s, and boot."; Finish }
if ($isCd) {
    if (-not ($l -match 'ISA8888: CD-ROM: ')) { Say "RESULT: FAIL, no CD-ROM drive: this DOSBox-X is older than the script. Rebuild it with software\emulators\dosbox-x\build.ps1."; Finish }
    if ($l -match 'CD-ROM: no Panasonic drive') { Say "RESULT: FAIL, the CD-ROM drive in the PicoGUS did not answer. To start the card again: software\testbed\picogus_mode.ps1 psg, then this script."; Finish }
    if (-not ($l -match 'CD-ROM: drive ')) { Say "RESULT: FAIL, no disc. The .iso goes in the top folder of a FAT32 USB stick, and the stick in the PicoGUS's USB socket."; Finish }
    if ($l -match 'CD-ROM: (a card access failed|sector \d+ cannot be read)') { Say "RESULT: FAIL, the disc could not be read (see above)"; Finish }
    if (-not $Run -and -not $Dir -and (Test-Path $pattern)) {
        if ((Get-FileHash -Algorithm SHA256 $pattern).Hash -ne $patternHash) { Say "RESULT: FAIL, PATTERN.BIN is not what is on the test disc. Was the window closed before it was copied?"; Finish }
        Say "PATTERN.BIN: all 4 MB as on the test disc."
        Say "RESULT: PASS, the CD-ROM drive works"
        Finish 0
    }
    Say "RESULT: the drive worked. Whether the program did, only you can tell."
    Finish 0
}
if (-not ($l -match 'joystick: measured') -and ($Joy -or -not ($Dir -or $isDoom))) { Say "The joystick was not steady: this DOSBox-X is older than the script. Rebuild it with software\emulators\dosbox-x\build.ps1." }
Say "RESULT: the ports worked. Whether it sounded right, only you can tell."
Finish 0
