# One-click GUS Doom test: card setup (once per boot) -> DOSBox-X -> report.
# GUS mode only.  Double-click dev_gus_doom.bat (it elevates and runs this).
#
#   .\dev_gus_doom.ps1                   # Doom, GUS sound and music, uploads by DDMA (PIO fallback), no limit
#   .\dev_gus_doom.ps1 -Upload pio       # uploads by PIO, never arms DMA
#   .\dev_gus_doom.ps1 -MaxUploads 20    # stop uploading after 20
#   .\dev_gus_doom.ps1 -UploadWait      # DOSBox-X waits for each DDMA upload (before 2026-12-23), to compare
#   .\dev_gus_doom.ps1 -NoMusic          # sound effects only (music needs a Gravis
#                                        # patch set, see below; without one the run
#                                        # falls back to sound effects only)
#   .\dev_gus_doom.ps1 -Emulated         # same Doom + patches on DOSBox-X's own
#                                        # emulated GUS: no card, no bridge (A/B)
#   .\dev_gus_doom.ps1 -NoSkip -Verify   # write every byte; read small uploads back
#   .\dev_gus_doom.ps1 -IrqTrace         # trace every GUS IRQ, 8Fh read, timer ack, voice register
#   .\dev_gus_doom.ps1 -IrqPoll 250       # also read the card IRQ status every 250 us (emulated)
#   .\dev_gus_doom.ps1 -HwIrq             # the cards' real interrupts instead of polling, with -Net and -FloppySlot too (irq_try.ps1 -On once)
#   .\dev_gus_doom.ps1 -VoiceWatch 5      # read streaming voice positions every 5 ms, log run-aways
#   .\dev_gus_doom.ps1 -App st3          # Scream Tracker 3.21 instead of Doom (see apps\st3)
#   .\dev_gus_doom.ps1 -App secondreality # Future Crew's Second Reality demo
#   .\dev_gus_doom.ps1 -App duke3d       # Duke Nukem 3D shareware 1.3D (GUS sound by DMA, music)
#   .\dev_gus_doom.ps1 -App rott         # Rise of the Triad shareware 1.3 (GUS sound by DMA, music)
#   .\dev_gus_doom.ps1 -Slot it8893 -FloppySlot asm1083   # and the real floppy as A:, on a second ISA8888
#   .\dev_gus_doom.ps1 -Slot asm1083 -FloppySlot asm1083  # the same with both cards on ONE ISA8888 (a backplane)
#   .\dev_gus_doom.ps1 -App gusflop -Slot asm1083 -FloppySlot asm1083  # test: sound DMA while a 360K disk is read (a minute or two, closes by itself)
#   .\dev_gus_doom.ps1 -App gusflop -Net -Slot asm1083 -FloppySlot asm1083  # the same test with network traffic too: an NE2000 on the same backplane, its cable in
#   .\dev_gus_doom.ps1 -Net -Slot asm1083 -FloppySlot asm1083  # Doom or -App, with that NE2000 and its packet driver (INT 60h, IRQ 3)
#   .\dev_gus_doom.ps1 -Video vga -Slot asm1083   # the picture on a video card on the same backplane, sound on the PicoGUS (add -Net, -FloppySlot, -App as above)
#   .\dev_gus_doom.ps1 -Video cga -NoDoom         # another card type: a SerdaVision is switched to it first (-NoSwitch: leave the card as it is)
#   .\dev_gus_doom.ps1 -PicoGfx          # the picture on a PicoGFX's own monitor, on the same backplane, sound on the PicoGUS (add -App, -Net, -FloppySlot as above)
#   .\dev_gus_doom.ps1 -Joy              # with the PicoGUS's joystick port (201h): a gamepad in its own USB socket; Doom asks you to centre it
#   .\dev_gus_doom.ps1 -Midi             # Doom's music out of the PicoGUS's MIDI jack (a synthesizer on it), its effects on the GUS
#   .\dev_gus_doom.ps1 -NoDoom           # stop at the C:\> prompt
#   .\dev_gus_doom.ps1 -SkipSetup        # never run the card setup
#   .\dev_gus_doom.ps1 -NoPioWord        # PIO with byte address writes (3 per byte, 63% speed)
#   .\dev_gus_doom.ps1 -SetupOnly        # only the card setup (once per boot) and ASPM off; no DOSBox-X (regress.ps1)
#   .\dev_gus_doom.ps1 -Silence          # only quiet the card (stop voices, GF1 reset)
#   .\dev_gus_doom.ps1 -KeepAspm         # leave the root port's link power management (ASPM) as it is
#   .\dev_gus_doom.ps1 -DryRun           # print what would run, touch nothing
#
# The card setup runs only once per boot: a second init/bridge-iowin in the
# same boot froze the PC on 2026-12-11.  The boot is recognised by its start
# time, kept in %TEMP%\isa8888-setup-boot.txt, written after setup succeeds.
#
# ASPM: every real-card run turns off L0s/L1 on the card's PCIe root port
# (0:28.3, Link Control bits 1:0 only; `it8888ctl aspm off`).  Windows' power
# setting does not reach this link: the BIOS leaves ASPM on.  Measured
# 2026-12-12: every port access about twice as fast (8-bit 7.0 -> 3.5 us,
# 32-bit upload write 9.5 -> 6.1 us).  It lasts until reboot; the step is
# idempotent, so it runs every time.  -KeepAspm skips it.
param(
    [ValidateSet("pio", "ddma")][string]$Upload = "ddma",  # ddma falls back to pio by itself (driver without DDMA settle, failed upload)
    [int]$MaxUploads = 0,    # 0 = no limit
    [string]$Cycles = "60000",  # a number = fixed; or any DOSBox-X cycles value, e.g. "max" or "auto limit 80000"
    [switch]$NoDoom,
    [ValidateSet("", "st3", "secondreality", "duke3d", "rott", "gusflop")][string]$App = "",  # a DOS program from hdd\apps instead of Doom
    [switch]$NoMusic,       # Doom music is on by default (needs a Gravis patch set)
    [switch]$Emulated,      # bridge off, DOSBox-X's emulated GUS on (no card access)
    [switch]$IrqTrace,      # isa8888 gus irq trace=true
    [int]$RegGap = -1,      # gus reg write gap us (default 50)
    [int]$IrqPoll = 0,      # gus irq poll us (0 = off: only the 2 ms status poll)
    [switch]$HwIrq,         # hardware irq=true: the interrupt board on the ISA8888; a card is read when its interrupt fires
    [int]$VoiceWatch = 0,   # gus voice watch ms (0 = off): log streaming voices that run past their end
    [switch]$UploadWait,    # gus upload background=false: all of DOSBox-X waits for each DDMA upload
    [switch]$NoPioDword,    # gus pio dword=off: 16-bit address + data write per byte (old path)
    [switch]$NoBatch,       # gus batch=off: one driver call per port write (old path)
    [switch]$NoSkip,        # gus pio skip=false: write every upload byte
    [switch]$Verify,        # gus pio verify=true: read 3 bytes of each small upload back
    [switch]$ReadAfterWrite, # gus read after write=true: read base+6 after a card write before each DDMA arm and at exit (driver rule 6)
    [switch]$SkipSetup,
    [switch]$SetupOnly,     # stop after the card setup and ASPM off
    [switch]$Silence,
    [switch]$PioWord,       # accepted, no effect: 16-bit address writes are the default
    [switch]$NoPioWord,     # gus pio word=false: two byte writes per DRAM address
    [string]$Slot = "",        # which ISA8888 when there are several: number, root port (28.3) or adapter (asm1083, it8893)
    [string]$FloppySlot = "",  # also the real floppy as A:, on this ISA8888 (e.g. asm1083): another one, or the same as -Slot when both cards are on its backplane
    [switch]$Net,           # with -FloppySlot the same as -Slot: also an NE2000 at 300h on that backplane, packet driver loaded
    [ValidateSet("", "vga", "svga", "vgaxt", "ega", "egaxt", "cga", "colorplus", "pc1", "tandy", "hercules", "incolor", "mda")][string]$Video = "",  # a video card on the PicoGUS's ISA8888
    [switch]$PicoGfx,       # a PicoGFX (2A0h) on the PicoGUS's ISA8888 shows the picture too
    [switch]$Joy,           # the joystick port of the PicoGUS, with a gamepad in its USB socket (needs it8888ctl pgus-set)
    [switch]$Midi,          # the MIDI port of the PicoGUS (330h); Doom's music goes there instead of the GUS
    [switch]$NoSwitch,      # -Video: do not run the SerdaVision's SVSET
    [switch]$KeepAspm,      # do not turn the root port's ASPM off
    [switch]$KeepGameConfig, # -App duke3d/rott: leave the game's sound config as it is (default: set it to UltraSound)
    [switch]$ReportOnly,    # only write the report from the existing isa8888.log and trace.txt (runs nothing)
    [switch]$DryRun
)
$ErrorActionPreference = "Stop"
# The -App programs ran at ~60-67% speed at 60000 cycles even on DOSBox-X's own emulated GUS
# (2026-12-11): this PC can't emulate them that fast.  30000 is plenty for them (a fast 486).
if ($App -in @("st3", "secondreality", "gusflop") -and -not $PSBoundParameters.ContainsKey('Cycles')) { $Cycles = "30000" }

$here   = Split-Path -Parent $MyInvocation.MyCommand.Path
. (Join-Path $here "..\..\..\drivers\windows\win10-kmdf\it8888vdma\tests\card_pick.ps1")
$ctl    = Join-Path $here "..\..\..\drivers\windows\win10-kmdf\it8888vdma\dist\Debug_x64\it8888ctl.exe"
# `aspm` is newer than the dist build: use dist if it has it, else the dev build.
$ctlDev = Join-Path $here "..\..\..\drivers\windows\win10-kmdf\it8888vdma\dist\Debug_x64\it8888ctl.exe"   # the same tool; the old repo kept a second copy named it8888ctl_dev.exe
$dosbox = Join-Path $here "..\upstream\bin\x64\Release SDL2\dosbox-x.exe"
$t      = Join-Path $here "..\..\..\testbed\hdd"
$conf   = Join-Path $here "..\conf\gus-doom.conf"
$trace  = Join-Path $t "trace.txt"
$log    = Join-Path $t "isa8888.log"
$report = Join-Path $t $(if ($ReportOnly -or $SetupOnly) { "report-only.txt" } else { "last-report.txt" })  # -ReportOnly and -SetupOnly never replace the last run's report
$doomDir = Join-Path $t "doom"            # mounted as C: in the guest
$netDir = Join-Path $t "net"               # -Net: N: in the guest
$ultra  = Join-Path $doomDir "ULTRASND"    # C:\ULTRASND in the guest

$out = New-Object System.Collections.Generic.List[string]
function Say([string]$s) { Write-Host $s; $out.Add($s) }
function Finish {
    if ($DryRun) { Write-Host "`n(dry run: nothing was run, no report written)"; exit }
    $out | Set-Content -Encoding UTF8 $report
    if (-not $ReportOnly -and -not $SetupOnly) { try { ($out -join "`r`n") | Set-Clipboard } catch {} }
    Write-Host ""
    Write-Host $(if ($ReportOnly -or $SetupOnly) { "Report saved as $report" } else { "Report copied to clipboard, paste it to Claude.  (Also saved as $report)" })
    exit
}
function Stamp([string]$path) { (Get-Item $path).LastWriteTime.ToString("yyyyMMdd-HHmmss") }
# The report: isa8888.log and trace.txt of the last run.
function Write-Report {
    Say ""
    Say "--- isa8888.log, ISA8888 lines:"
    if (Test-Path $log) { Select-String $log -Pattern "ISA8888" | ForEach-Object { Say $_.Line } }
    if (Test-Path $trace) {
        $tr = @(Get-Content $trace)
        Say ""
        Say "--- trace.txt: $($tr.Count) lines, $(@($tr | Select-String 'arming ch|GUS PIO #').Count) uploads. Warnings:"
        $tr | Select-String "large upload" | Select-Object -First 10 | ForEach-Object { Say $_.Line }
        $big = @($tr | Select-String "large upload done").Count
        if ($big -gt 10) { Say "... $big large uploads in all" }
        $vb = @($tr | Select-String " verify: ").Count
        if ($vb) { Say "VERIFY: $vb mismatches, first ones:"; $tr | Select-String " verify: " | Select-Object -First 8 | ForEach-Object { Say $_.Line } }
        elseif ($Verify) { Say "VERIFY: no mismatches" }
        # GUS DRAM read check: guest peeks that did not return what the guest put there
        # the count is the stats line in isa8888.log; the trace has the first 200 lines
        $dm = "?"
        if ((Test-Path $log) -and ((Get-Content $log -Raw) -match '(\d+) peeks gave a different value')) { $dm = $Matches[1] }
        $dl = @($tr | Select-String "GUS DRAM read ").Count
        Say "GUS DRAM read check: $dm peeks gave a different value ($dl logged in the trace), first ones:"
        $tr | Select-String "GUS DRAM read " | Select-Object -First 12 | ForEach-Object { Say $_.Line }
        # streaming voice watch (-VoiceWatch): voices found far past their end
        $vw = @($tr | Select-String "GUS voice watch: .*past its end")
        if ((Test-Path $log) -and ((Get-Content $log -Raw) -match 'GUS voice watch: (\d+) positions read, (\d+) found')) {
            Say "Streaming voice watch: $($Matches[1]) positions read, $($Matches[2]) found a voice over 1 KB past its end. First ones:"
            $vw | Select-Object -First 16 | ForEach-Object { Say $_.Line }
        }
        Say "GUS DRAM pokes and peeks at 256K boundaries (memory sizing), first ones:"
        $tr | Select-String "GUS DRAM (poke|peek) " | Select-Object -First 16 | ForEach-Object { Say $_.Line }
        $tr | Select-String "WARN|not started|slow to answer|no TC|NOT RESPONDING|retries=[1-9]|uploads stopped|refused" |
            Select-Object -First 15 | ForEach-Object { Say $_.Line }
        $dd = @($tr | Select-String "GUS DMA: (TC|no TC) ")
        if ($dd.Count) { Say "DDMA uploads: $($dd.Count), first ones:"; $dd | Select-Object -First 10 | ForEach-Object { Say $_.Line } }
        $pio = @($tr | ForEach-Object { if ($_ -match 'GUS PIO #\d+: (\d+) bytes.*: (\d+) changed, (\d+) port writes, (\d+) us') {
            [pscustomobject]@{ n = [int]$Matches[1]; c = [int]$Matches[2]; w = [int]$Matches[3]; us = [int]$Matches[4] } } })
        if ($pio.Count) {
            $m = $pio | Measure-Object us -Average -Maximum
            Say ("PIO: {0} uploads, {1:N0} us average, {2} us worst, {3:N0} of {4:N0} bytes changed, {5:N0} port writes per upload" -f $pio.Count, $m.Average, $m.Maximum, ($pio | Measure-Object c -Sum).Sum,
                ($pio | Measure-Object n -Sum).Sum, ($pio | Measure-Object w -Average).Average)
        }
        $lastT = $tr | Where-Object { $_ -match '^\s*([\d.]+) \[emu\s+([\d.]+)\]' } | Select-Object -Last 1
        if ($lastT -and $lastT -match '^\s*([\d.]+) \[emu\s+([\d.]+)\]') {
            $real = [double]$Matches[1] / 1000; $emu = [double]$Matches[2] / 1000
            if ($real -gt 0) {
                $up = @($tr | Select-String 'GUS PIO #|arming ch').Count
                Say ("Speed: {0:N1} s emulated in {1:N1} s real = {2:N0}%; {3:N0} uploads per emulated second" -f $emu, $real, (100 * $emu / $real), $(if ($emu -gt 0) { $up / $emu } else { 0 }))
            }
        }
        Say "16-bit address writes $(if ($Emulated) { 'n/a (emulated GUS)' } elseif ($NoPioWord) { 'OFF' } else { 'on' })"
        Say "--- trace.txt, last 40 lines (PIO upload lines left out):"
        $tr | Where-Object { $_ -notmatch 'GUS PIO #' } | Select-Object -Last 40 | ForEach-Object { Say $_ }
    }
}

Say "=== ISA8888 GUS Doom dev run $(Get-Date -Format 'yyyy-MM-dd HH:mm:ss')$(if ($DryRun) {' (DRY RUN)'}) ==="
foreach ($p in @($ctl, $dosbox, $conf)) {
    if (-not (Test-Path $p)) { Say "MISSING: $p"; Finish }
}
if ($ReportOnly) { Say "(-ReportOnly: report from the existing files, nothing was run)"; Write-Report; Finish }

# Previous run: a trace with no "bridge stopped" line never shut down cleanly.
if (Test-Path $trace) {
    $prev = @(Get-Content $trace)
    if ($prev.Count -gt 0 -and -not ($prev | Select-String -SimpleMatch "bridge stopped")) {
        Say ""
        Say "--- previous run ended in a lock (trace has no clean shutdown). Last 40 lines:"
        $prev | Select-Object -Last 40 | ForEach-Object { Say $_ }
    }
}
if (-not $DryRun -and (Get-Process dosbox-x, it8888ctl -ErrorAction SilentlyContinue)) {
    Say "Close DOSBox-X and it8888ctl first (the driver allows one user at a time)."; Finish
}
$isa = $(if ($DryRun -or $Emulated) { New-IsaCard } else { Select-IsaCard $ctl $Slot })
if (-not $isa.Ok) { Say $isa.Why; Finish }
if ($isa.Text) { Say $isa.Text }
$no = Protect-IsaCard $ctl $isa
if ($no) { Say $no; Finish }

if ($FloppySlot -and $Emulated) { Say "-FloppySlot needs the bridge: leave out -Emulated (dev_floppy.ps1 runs the floppy alone)."; Finish }
# Both cards on one ISA8888: the card setup opens a window for each.
$share = $false
if ($FloppySlot) { $share = $(if ($DryRun) { $FloppySlot -eq $Slot } else { Test-IsaSameCard $ctl $FloppySlot $isa }) }
if ($Video -and ($Emulated -or $SkipSetup)) { Say "-Video needs the bridge and its card setup: leave out -Emulated and -SkipSetup."; Finish }
if ($Video -and $FloppySlot -and -not $share) { Say "-Video with the floppy: both on the PicoGUS's ISA8888 (-FloppySlot the same as -Slot)."; Finish }
if ($PicoGfx -and ($Emulated -or $SkipSetup -or $Video)) { Say "-PicoGfx needs the bridge and its card setup, and is a monitor of its own: leave out -Emulated, -SkipSetup and -Video."; Finish }
if ($PicoGfx -and -not $DryRun -and -not (Select-String -Path $dosbox -Pattern "gfx ports" -SimpleMatch -Quiet)) { Say "This DOSBox-X does not know -PicoGfx yet. Build it: software\emulators\dosbox-x\build.ps1"; Finish }
if ($PicoGfx -and $FloppySlot -and -not $share) { Say "-PicoGfx with the floppy: both on the PicoGUS's ISA8888 (-FloppySlot the same as -Slot)."; Finish }
if ($Net) {
    if (-not $share -and -not $Video -and -not $PicoGfx) { Say "-Net is for all three cards on one ISA8888: name it twice, for example -Slot asm1083 -FloppySlot asm1083. Or with -Video or -PicoGfx."; Finish }
    $lack = @(@("NE2000.COM") + $(if ($App -eq "gusflop") { @("DHCP.EXE") } else { @() }) | Where-Object { -not (Test-Path (Join-Path $netDir $_)) })
    if ($lack.Count) { Say "-Net needs $($lack -join ' and ') in ${netDir}."; if (-not $DryRun) { Finish } }
}

# Card setup, once per boot.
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
if (-not $DryRun -and -not $Emulated) { $no = Test-IsaResume $ctl $isa $bootType; if ($no) { Say $no; Say "(-Emulated still works.)"; Finish } }
# One card setup per boot, shared by every card script (it8888ctl setup, card_pick.ps1).
$markWhat = Get-IsaMark $isa $boot
$done = ($markWhat -ne "")
# Was the it8888vdma driver (re)installed after this boot started?  The setup
# cannot be repeated in the same boot (a second init froze the PC), and PnP
# never re-runs `init` on a driver restart.  PIO kept working after such a
# reinstall (2026-12-11), but a DDMA arm in that state ended in a WHEA blue
# screen the same day: no DDMA until a reboot.
if (-not $Emulated) {
    $dev = Get-IsaPnpDevice $isa
    if ($dev) {
        $inst = (Get-PnpDeviceProperty -InstanceId $dev.InstanceId -KeyName DEVPKEY_Device_InstallDate -ErrorAction SilentlyContinue).Data
        $bootT = (Get-CimInstance Win32_OperatingSystem).LastBootUpTime
        if ($inst -and $inst -gt $bootT) {
            Say "NOTE: the it8888vdma driver was (re)installed at $inst, after this boot started ($bootT)."
            if ($Upload -eq "ddma") { Say "Using PIO uploads on this boot: no DDMA after a reinstall until a reboot (it blue-screened on 2026-12-11)."; $Upload = "pio" }
            if ($share) { Say "The floppy needs DDMA too: reboot, then run this again."; Finish }
            Say "PIO is known to keep working after a reinstall; reboot before any DDMA test."
        }
    }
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
function Ctl([string[]]$a, [switch]$Quiet) {
    if (-not $Quiet) { Say "> it8888ctl $($a -join ' ')" }
    if ($DryRun) { return "" }
    $r = Invoke-Native $ctl $a
    if ($r -and -not $Quiet) { Say $r }
    if ($LASTEXITCODE -eq 4) { if ($Quiet) { Say "> it8888ctl $($a -join ' ')"; Say $r }; Say "BUSY (exit 4): the it8888vdma driver is in use by another program; nothing was sent. Close it and run this again. Not a wedge."; Finish }
    if ($LASTEXITCODE -eq 6) { if ($Quiet) { Say "> it8888ctl $($a -join ' ')"; Say $r }; Say "STOPPED (exit 6): the driver measured a slow card access and stopped all card access; nothing was sent. Power off at the wall for 30 s, boot, then run this again."; Finish }
    if ($LASTEXITCODE -ne 0) { if ($Quiet) { Say "> it8888ctl $($a -join ' ')"; Say $r }; Say "FAILED (exit $LASTEXITCODE). Stopping. Reboot before trying again."; Finish }
    return $r
}
# The alias block (2026-12-18): card port P is real port P + alias.  8000h
# unless `init` moved it: a server's PCIe roots each own a slice of the I/O
# space (DL380 Gen10: the slot's root owns A000-BFFF), and init picks a block
# the slot's root owns.  An it8888ctl without the alias command: 8000h.
$script:Alias = 0x8000
function Get-Alias {
    if ($DryRun -or -not (Select-String -Path $ctl -SimpleMatch -Quiet "alias auto")) { return }
    $r = Ctl @("alias") -Quiet
    if ($r -match "0x([0-9a-fA-F]{4})") { $script:Alias = [Convert]::ToInt32($Matches[1], 16) }
}
function P([int]$off) { "0x{0:X4}" -f ($script:Alias + $off) }
function Win([string]$hi, [int]$off) { "0x{0}00{1:x4}" -f $hi, ($script:Alias + $off) }   # IT8888 decode window: e3 + base
# Driver state (2026-12-14, drivers with GET_STATE/GET_SAFETY; no bus cycle):
# who owns the driver, an abandoned arm, the slow stop, and the driver's own
# rule 6 / timing counters (cumulative since the driver started).  Exit 4:
# another program has it; 5: a program left a DMA channel armed; 6: the slow
# stop is latched.  Older drivers/tools: printed, not a stop.
function Show-DriverState([string]$when, [switch]$StopOnBad) {
    if ($DryRun -or $Emulated -or -not (Test-Path $ctlDev)) { return }
    $sr = Invoke-Native $ctlDev @("state")
    $sc = $LASTEXITCODE
    Say ""
    Say "--- driver state $when (it8888ctl_dev state, no bus cycle):"
    if ($sr) { $sr -split "`r?`n" | Where-Object { $_ -notmatch 'SIMULATED' } | ForEach-Object { Say "  $_" } }
    if (-not $StopOnBad) { return }
    if ($sc -eq 4) { Say "BUSY: another program has the it8888vdma driver (pid above). Close it and run this again. Not started; not a wedge."; Finish }
    if ($sc -eq 5) { Say "A program exited with a DMA channel still armed (above): power off at the wall for 30 s, boot, then run this again. Not started."; Finish }
    if ($sc -eq 6) { Say "The driver measured a slow card access earlier and stopped all card access (above): power off at the wall for 30 s, boot, then run this again. Not started."; Finish }
}
Show-DriverState "before the run" -StopOnBad
if ($HwIrq -and -not $Emulated -and -not $DryRun -and -not $SetupOnly -and -not $Silence) {
    Say ""
    Say "--- the cards' real interrupt (it8888ctl irq, no card access):"
    $no = Enable-IsaIrq $ctl $isa { param($x) Say $x }
    if ($no) { Say $no; Finish }
}
Say ""
if ($Emulated) {
    Say "EMULATED GUS (A/B reference): the bridge is off, the card is not touched, no setup."
} elseif ($SkipSetup) {
    Say "Setup skipped (-SkipSetup)."
} else {
    # every card's ports at once; the cards this run uses have to answer
    $need = @("gus") + $(if ($share) { "fdc" }) + $(if ($Net) { "ne2k-300" }) + $(if ($Video) { "video" }) + $(if ($PicoGfx) { "picogfx" }) | Where-Object { $_ }
    $u = Use-IsaSetup $ctl $isa $boot $need { param($x) Say $x } $t -DryRun:$DryRun -PicoGus gus
    if (-not $u.Ok) { Say $u.Why; Say "Not started. (-Emulated still works.)"; Finish }
    if (-not $u.Fresh) { Say "Card setup already ran this boot ($boot), skipping it." }
}
if ($share -and -not $DryRun) { $no = Test-IsaBothChannels $ctl $isa; if ($no) { Say $no; Finish } }

if (-not $Emulated) { Get-Alias }
if ($Joy -and -not $Emulated -and -not $DryRun) {
    # the PicoGUS starts with its joystick port off
    Push-Location $env:TEMP
    $jr = Invoke-Native $ctl @("card=$(if ($isa.Slot) { $isa.Slot } else { $isa.Number })", "pgus-set", "joy=1")
    Pop-Location
    if ($jr -notmatch "RESULT: OK") { Say $jr; Say "-Joy: the PicoGUS did not switch its joystick port on (above). Not started."; Finish }
}

# Root port ASPM off (see the header).  Reads, then writes Link Control bits
# 1:0 only if they are not 0 already.
if (-not $Emulated -and -not $KeepAspm) {
    $aspmExe = $null
    if (Select-String -Path $ctl -SimpleMatch -Quiet "aspm show|off|restore") { $aspmExe = $ctl }
    elseif (Test-Path $ctlDev) { $aspmExe = $ctlDev }
    Say ""
    if (-not $aspmExe) {
        Say "ASPM: skipped, no it8888ctl with the aspm command (build tools\it8888ctl\x64\Debug\it8888ctl_dev.exe)."
    } else {
        Say "> $(Split-Path -Leaf $aspmExe) aspm off"
        if (-not $DryRun) {
            Push-Location $t
            $r = Invoke-Native $aspmExe @("aspm", "off")
            Pop-Location
            $r -split "`r?`n" | Where-Object { $_ -match 'link control|writing|read back|already|refus|fail|cannot' } |
                ForEach-Object { Say ($_ -replace '^\s*[0-9.]+ ms\s+', '  ') }
        }
    }
}

if ($SetupOnly) { Say ""; Say "Card setup done (-SetupOnly)."; Finish }

# -Silence: the same writes the bridge makes when DOSBox-X closes, and nothing
# else: for each of the 32 voices, voice select (base+102h), reg 00h = 03h
# (voice stop) and reg 0Dh = 03h (volume ramp stop), as it8888ctl
# gus-voice-stop does; then reg 4Ch = 00h (GF1 master reset).  Real ports
# 8342/8343/8345 only.
if ($Silence -and -not $Emulated) {
    Say ""
    Say "Quieting the card: 32 x (out $(P 0x342) 1 <voice>; out $(P 0x343) 1 0x00; out $(P 0x345) 1 0x03; out $(P 0x343) 1 0x0D; out $(P 0x345) 1 0x03), then out $(P 0x343) 1 0x4C; out $(P 0x345) 1 0x00"
    for ($v = 0; $v -lt 32; $v++) {
        Ctl @("out", (P 0x342), "1", ("0x{0:X2}" -f $v)) -Quiet | Out-Null
        Ctl @("out", (P 0x343), "1", "0x00") -Quiet | Out-Null
        Ctl @("out", (P 0x345), "1", "0x03") -Quiet | Out-Null
        Ctl @("out", (P 0x343), "1", "0x0D") -Quiet | Out-Null
        Ctl @("out", (P 0x345), "1", "0x03") -Quiet | Out-Null
    }
    Ctl @("out", (P 0x343), "1", "0x4C") | Out-Null
    Ctl @("out", (P 0x345), "1", "0x00") | Out-Null
    Say "Card quiet (all voices stopped, GF1 held in reset)."
    Finish
}
# Music (default; -NoMusic turns it off): Doom plays music on the GUS itself (DMX), which loads instrument
# patches from %ULTRADIR%\MIDI\*.PAT at startup.  Doom 1.9 device numbers:
# 0 none, 1 PC speaker, 2 AdLib, 3 Sound Blaster, 4 PAS, 5 GUS (the working
# DOOMGUS.CFG already uses sfx device 5).
$doomCfg = "doomgus.cfg"
$Music = -not $NoMusic -and -not $Midi
if ($Music) {
    $pats = @(Get-ChildItem (Join-Path $ultra "MIDI") -Filter *.pat -ErrorAction SilentlyContinue)
    if ($pats.Count -eq 0) {
        Say ""
        Say "No music this run: it needs a Gravis UltraSound patch set, and there is none yet. Sound effects only."
        Say "For music, put the set here (the folder Doom sees as C:\ULTRASND), or run software\testbed\fetch.ps1 -Id ultrasnd:"
        Say "    $ultra\MIDI\*.PAT    (the instrument patches, e.g. ACPIANO.PAT)"
        Say "    $ultra\ULTRASND.INI  (if your set has one)"
        Say "From an UltraSound driver/install disk you own. -NoMusic hides this note."
        $Music = $false
    }
}
if ($Music) {
    Say ""
    Say "Music on the GUS: $($pats.Count) patches in $ultra\MIDI, ULTRADIR=C:\ULTRASND."
    Say "Doom loads the instruments into the card at startup (by $(if ($Upload -eq 'ddma') { 'DDMA, about 8 ms per KB' } else { 'PIO' }): expect a few seconds with the window frozen)."
    # the stock config: DEFAULT.ORG if the disk has one, else DEFAULT.CFG (2026-12-16: the testbed doom folder has only DEFAULT.CFG)
    $orig = Join-Path $doomDir "DEFAULT.ORG"
    if (-not (Test-Path $orig)) { $orig = Join-Path $doomDir "DEFAULT.CFG" }
    $cfgPath = Join-Path $doomDir "DOOMGUSM.CFG"
    if (-not $DryRun) {
        (Get-Content $orig) -replace '^(snd_musicdevice\s+)\d+', '${1}5' -replace '^(snd_sfxdevice\s+)\d+', '${1}5' |
            Set-Content -Encoding ascii $cfgPath
    }
    Say "Wrote $cfgPath (snd_sfxdevice 5, snd_musicdevice 5)."
    $doomCfg = "doomgusm.cfg"
}
# Never overwrite an old trace or log.
foreach ($f in @($trace, $log)) {
    if (Test-Path $f) {
        $new = [IO.Path]::GetFileNameWithoutExtension($f) + "-" + (Stamp $f) + [IO.Path]::GetExtension($f)
        Say "Keeping old $(Split-Path -Leaf $f) as $new"
        if (-not $DryRun) { Rename-Item $f $new -Force }
    }
}

# The floppy: on the other ISA8888 (its own once-per-boot setup) or next to the PicoGUS.
$floppyArgs = @()
if ($FloppySlot -and -not $DryRun) {
    $fl = Select-IsaFloppy $ctl $FloppySlot $isa $boot -Share
    if (-not $fl.Ok) { Say $fl.Why; Finish }
    Say $fl.Text
    Say "A program waits for the floppy (about 4 s for the first read, 0.3 s per track); its sound goes on."
    if ($share) { Say "Both cards on one ISA8888: DMA runs in turn. A sound upload during a floppy track waits for the track's end (up to 0.4 s)$(if ($UploadWait) { ', and DOSBox-X with it' } else { '; the game runs on' })." }
    $floppyArgs = $fl.Args
}

# The video card's type, in a DOSBox-X run of its own.
if ($Video -and -not $NoSwitch) {
    Say "> dev_vga.ps1 -Type $Video -SwitchOnly"
    if (-not $DryRun) {
        try { & (Join-Path $here "dev_vga.ps1") -Type $Video -SwitchOnly -Slot $Slot } catch { Say "$($_.Exception.Message)"; Finish }
        if ($LASTEXITCODE -ne 0) { Say "The card's type was not changed (above). Not started."; Finish }
    }
}

# DOSBox-X.
$dbArgs = @("-conf", $conf,
            "-set", "log logfile=$log",
            "-set", "cpu cycles=$(if ($Cycles -match '^\d+$') { "fixed $Cycles" } else { $Cycles })",
            "-set", "isa8888 trace file=$trace",
            "-set", "isa8888 gus upload=$Upload")
if (-not $Emulated) { $dbArgs += @("-set", ("isa8888 alias={0:x4}" -f $script:Alias)) }
if (($Joy -or $Midi) -and -not $Emulated) {
    $dbArgs += @("-set", "isa8888 ports=240-24f,340-347$(if ($Midi) { ',330-331' })$(if ($Joy) { ',201' })")
}
if ($Midi -and -not $Emulated) {
    $dbArgs += @("-set", "midi mpu401=none")
    Say "MIDI: the PicoGUS's MIDI jack, port 330h. The music comes out of the synthesizer on it."
    if (-not $App -and -not $NoDoom) {
        $orig = Join-Path $doomDir "DEFAULT.ORG"
        if (-not (Test-Path $orig)) { $orig = Join-Path $doomDir "DEFAULT.CFG" }
        if (-not $DryRun) {       # Doom's numbers: 5 GUS, 8 General MIDI; 816 = 330h
            (Get-Content $orig) -replace '^(snd_musicdevice\s+)\d+', '${1}8' -replace '^(snd_sfxdevice\s+)\d+', '${1}5' -replace '^(snd_mport\s+)-?\d+', '${1}816' |
                Set-Content -Encoding ascii (Join-Path $doomDir "DOOMGUSX.CFG")
        }
        $doomCfg = "doomgusx.cfg"
    } else { Say "Choose General MIDI or Roland, port 330, for the music in the program's own setup." }
}
if ($Joy -and -not $Emulated) {
    $dbArgs += @("-set", "joystick joysticktype=none")
    Say "Joystick: the gamepad in the PicoGUS's USB socket, port 201h."
    if (-not $App -and -not $NoDoom) {
        $jc = Join-Path $doomDir $doomCfg.ToUpper()
        if (-not $DryRun) { (Get-Content $jc) -replace '^(use_joystick\s+)\d+', '${1}1' -replace '^(joyb_use\s+)\d+', '${1}1' -replace '^(joyb_strafe\s+)\d+', '${1}3' | Set-Content -Encoding ascii (Join-Path $doomDir "DOOMGUSJ.CFG") }
        $doomCfg = "doomgusj.cfg"
        Say "Doom asks for the joystick first: centre it and press A, then push it up left and press A, then down right and press A."
        Say "Buttons: A fires, B opens doors, hold X to run, hold Y to move sideways."
    } else { Say "Choose joystick in the program's own setup." }
}
if ($Emulated) {
    $dbArgs += @("-set", "isa8888 enabled=false", "-set", "gus gus=true", "-set", "gus gusbase=240",
                 "-set", "gus gusirq=5", "-set", "gus gusdma=1", "-set", "gus ultradir=C:\ULTRASND")
}
if ($RegGap -ge 0 -and -not $Emulated) { $dbArgs += @("-set", "isa8888 gus reg write gap us=$RegGap"); Say "Voice register write gap: $RegGap us (-RegGap)" }
if ($UploadWait -and -not $Emulated) { $dbArgs += @("-set", "isa8888 gus upload background=false"); Say "DOSBox-X waits for each DDMA upload (-UploadWait)" }
if ($NoPioDword -and -not $Emulated) { $dbArgs += @("-set", "isa8888 gus pio dword=false"); Say "32-bit upload writes OFF (-NoPioDword)" }
if ($NoBatch -and -not $Emulated) { $dbArgs += @("-set", "isa8888 gus batch=off"); Say "Batched uploads OFF (-NoBatch)" }
if ($NoSkip -and -not $Emulated) { $dbArgs += @("-set", "isa8888 gus pio skip=false"); Say "Skip of unchanged bytes OFF (-NoSkip)" }
if ($Verify -and -not $Emulated) { $dbArgs += @("-set", "isa8888 gus pio verify=true"); Say "Upload readback verify ON (-Verify)" }
if ($ReadAfterWrite -and -not $Emulated) { $dbArgs += @("-set", "isa8888 gus read after write=true"); Say "Rule 6 read of base+6 after a card write, before each DDMA arm and at exit, ON (-ReadAfterWrite; needs the DOSBox-X build with 'gus read after write')" }
if ($VoiceWatch -gt 0 -and -not $Emulated) { $dbArgs += @("-set", "isa8888 gus voice watch ms=$VoiceWatch"); Say "Streaming voice positions read every $VoiceWatch ms (-VoiceWatch)" }
if ($IrqPoll -gt 0 -and -not $Emulated) { $dbArgs += @("-set", "isa8888 gus irq poll us=$IrqPoll"); Say "GUS IRQ status also read every $IrqPoll us (-IrqPoll)" }
if ($HwIrq -and -not $Emulated) { $dbArgs += @("-set", "isa8888 hardware irq=true"); Say "-HwIrq: the cards' real interrupts, no polling" }
if ($IrqTrace -and -not $Emulated) { $dbArgs += @("-set", "isa8888 gus irq trace=true"); Say "GUS IRQ trace on" }
if ($Emulated) {} elseif ($NoPioWord) { $dbArgs += @("-set", "isa8888 gus pio word=false"); Say "16-bit address writes OFF (-NoPioWord)" }
else { $dbArgs += @("-set", "isa8888 gus pio word=true"); Say "16-bit address writes on (default)" }
if ($MaxUploads -gt 0) { $dbArgs += @("-set", "isa8888 gus dma max uploads=$MaxUploads") }
$dbArgs += $floppyArgs
if ($Video) {
    # as in conf\vga-card.conf; machine: what the guest's BIOS has to be set to
    $machine = switch ($Video) { "hercules" { "hercules" } "incolor" { "hercules_incolor" } "mda" { "mda" } "tandy" { "tandy" } default { "cga" } }
    $dbArgs += @("-set", "isa8888 video=true", "-set", "dosbox machine=$machine", "-set", "dos umb=false", "-set", "dos ems=false",
                 "-set", "dos private area in umb=false")
    if (-not $floppyArgs) { $dbArgs += @("-set", "isa8888 slot=$(if ($isa.Slot) { $isa.Slot } else { $isa.Number })") }
    Say "The picture is on the video card's own monitor ($Video). The DOSBox-X window only takes the keyboard."
}
if ($PicoGfx) {
    # surface: without a driver for the PC's graphics chip Windows draws OpenGL with the processor
    $dbArgs += @("-set", "isa8888 gfx ports=2a0-2af:$('{0:x4}' -f ($script:Alias + 0x6A0))", "-set", "isa8888 screen=picogfx", "-set", "sdl output=surface")
    Say "The picture is on the PicoGFX's own monitor too, and the sound comes out of the PicoGUS. The DOSBox-X window takes the keyboard."
}
if ($Net) {
    # mTCP's config file.  DHCP.EXE rewrites it, and a power-off just after that can leave it as zero bytes.
    $mcfg = Join-Path $netDir "MTCP.CFG"
    if (-not $DryRun -and -not ((Test-Path $mcfg) -and (Select-String -Path $mcfg -Pattern '^\s*PACKETINT\s' -Quiet))) {
        [IO.File]::WriteAllText($mcfg, "PACKETINT 0x60`r`nHOSTNAME DOSBOX`r`n")
        Say "MTCP.CFG had no PACKETINT line (missing or damaged): wrote a new one."
    }
    # mTCP's PING never ends with the DOS idle API on (conf\ne2k.conf)
    $dbArgs += @("-set", "isa8888 net=true", "-set", "ne2000 ne2000=false", "-set", "dos dos idle api=false",
                 "-c", "mount n $netDir", "-c", "SET MTCPCFG=N:\MTCP.CFG", "-c", "N:\NE2000 0x60 3 0x300")
    Say "The NE2000 on the same ISA8888: 300h, IRQ 3, packet driver at INT 60h; N: = $netDir (mTCP)."
}
if ($Music) { $dbArgs += @("-c", "SET ULTRADIR=C:\ULTRASND") }
if ($App) {
    # The program's folder is D: (C: stays the Doom folder from gus-doom.conf).
    # ULTRASND=240,1,1,5,5 comes from gus-doom.conf.
    $appDir = Join-Path $t "apps\$App\c"
    if (-not (Test-Path $appDir)) { Say "No ${appDir}: the program is not there."; Finish }
    # The repo ships only the sound configs of the two shareware games: the games come from fetch.ps1 (byo).
    $need = @{ duke3d = @("DUKE3D\DUKE3D.EXE", "duke3d-sw"); rott = @("ROTT\ROTT.EXE", "rott-sw") }
    if ($need.ContainsKey($App) -and -not (Test-Path (Join-Path $appDir $need[$App][0]))) {
        Say "No $(Join-Path $appDir $need[$App][0]): the game is not installed yet. Copy your shareware folder to software\testbed\byo\$($need[$App][1])\ and run software\testbed\fetch.ps1 -Id $($need[$App][1])."
        Finish
    }
    switch ($App) {
        "gusflop" {
            if (-not $FloppySlot) { Say "-App gusflop reads the real floppy: name its ISA8888 with -FloppySlot."; Finish }
            $appCmd = @("GUSFLOP", "exit")
            if ($Net) { $appCmd = @("N:\DHCP > DHCP.TXT", "GUSFLOP N:\MTCP.CFG", "exit") }
            if (-not $DryRun) { "RESULT.TXT", "DHCP.TXT" | ForEach-Object { Remove-Item (Join-Path $appDir $_) -ErrorAction SilentlyContinue } }
            Say "GUSFLOP: reads a 360K disk in A: twice, the second time with DMA uploads to the GUS 91 times a second, and checks every track and upload."
            if ($Net) { Say "With -Net: DHCP first, then ten 1000-byte pings a second to the gateway during the second read, every byte compared." }
        }
        "st3" {
            $appCmd = "ST3 -s2 -a240"
            Say "Scream Tracker 3.21 (-s2 = Gravis UltraSound, -a240 = port 240)."
            Say "Inside: ESC, Enter (File), Enter (Load), Tab, Enter on ARMANI.S3M, then F5 = play, F8 = stop, Ctrl-Q = quit."
        }
        "secondreality" {
            $appCmd = "SECOND"
            Say "Second Reality. Its setup screen should say Soundcard: Gravis Ultrasound (left/right arrows change it); Enter starts."
            Say "Expect a pause at the start while it loads ~330 KB of samples into the card. ESC quits."
        }
        # Apogee Sound System games: digital sound streams into GUS DRAM by GF1 DMA
        # (about 60-120 DMA uploads a second in emulated runs, 2026-12-12); music
        # from the patch set in C:\ULTRASND (the Doom folder).
        "duke3d" {
            $appCmd = @("cd DUKE3D", "DUKE3D")
            $gcfg = Join-Path $appDir "DUKE3D\DUKE3D.CFG"
            if (-not $KeepGameConfig -and -not $DryRun) {
                # FXDevice/MusicDevice 9 = UltraSound (the shipped defaults are in DUKE3D.ORG)
                (Get-Content $gcfg) -replace '^(FXDevice\s*=\s*)\d+', '${1}9' -replace '^(MusicDevice\s*=\s*)\d+', '${1}9' |
                    Set-Content -Encoding ascii $gcfg
                # ULTRAMID.INI (Duke reads its own copy): the 1024K column uses the 768K patches.
                # The shipped column fills the 1 MB card (1,043,596 of 1,048,576 bytes written,
                # one 896-byte effects buffer left at FFC40, emulated 2026-12-12); the 768K one
                # writes 855,383 bytes and leaves ~188 KB.  Shipped file: ULTRAMID.ORG.
                $udir = Join-Path $appDir "DUKE3D"
                # (no ULTRAMID.ORG: the repo's ULTRAMID.INI has the 768K column already; the edit is the same either way)
                $usrc = Join-Path $udir "ULTRAMID.ORG"
                if (-not (Test-Path $usrc)) { $usrc = Join-Path $udir "ULTRAMID.INI" }
                $ini = Get-Content $usrc | ForEach-Object {
                    if ($_ -match '^\d') { $f = $_ -split ','; $f[4] = $f[3]; $f -join ',' } else { $_ } }
                $ini | Set-Content -Encoding ascii (Join-Path $udir "ULTRAMID.INI")
            }
            Say "Duke Nukem 3D shareware. DUKE3D.CFG$(if ($KeepGameConfig) { ' (kept as it is)' } else { ' (set to UltraSound)' }), 9 = UltraSound: $((Select-String $gcfg -Pattern '^(FX|Music)Device' | ForEach-Object { $_.Line.Trim() }) -join ', ')"
            if (-not $KeepGameConfig) { Say "ULTRAMID.INI: 1 MB uses the 768K patch choice, so the effects have card memory left (shipped file: ULTRAMID.ORG)." }
            Say "The title and demos play with sound and music. Space or Enter starts a game, Esc opens the menu, Quit there ends it."
        }
        "rott" {
            $appCmd = @("cd ROTT", "ROTT")
            $gdir = Join-Path $appDir "ROTT"
            $gcfg = Join-Path $gdir "SOUND.ROT"
            if (-not $KeepGameConfig -and -not $DryRun) {
                # SOUND.GUS: SNDSETUP's own file with FX and music on UltraSound (SOUND.SPK: PC speaker effects)
                Copy-Item (Join-Path $gdir "SOUND.GUS") $gcfg -Force
                # GUSMIDI.INI: the 1024K column uses the 768K patches.  With this patch set
                # the shipped 1024K column fills the card (1,040,081 bytes) and GUSWAVE
                # then has no room, on DOSBox-X's own GUS too (2026-12-12).  Shipped file: GUSMIDI.ORG.
                # (no GUSMIDI.ORG: the repo's GUSMIDI.INI has the 768K column already; the edit is the same either way)
                $gsrc = Join-Path $gdir "GUSMIDI.ORG"
                if (-not (Test-Path $gsrc)) { $gsrc = Join-Path $gdir "GUSMIDI.INI" }
                $ini = Get-Content $gsrc | ForEach-Object {
                    if ($_ -match '^\d') { $f = $_ -split ','; $f[4] = $f[3]; $f -join ',' } else { $_ } }
                $ini | Set-Content -Encoding ascii (Join-Path $gdir "GUSMIDI.INI")
            }
            Say "Rise of the Triad shareware. SOUND.ROT$(if ($KeepGameConfig) { ' (kept as it is)' } else { ' (set to UltraSound)' }), 1 = UltraSound, 10 = PC speaker: $((Select-String $gcfg -Pattern '^(FX|Music)Mode' | ForEach-Object { $_.Line -replace '\s+', ' ' }) -join ', ')"
            if (-not $KeepGameConfig) { Say "GUSMIDI.INI: 1 MB uses the 768K patch choice, so the effects have card memory left (shipped file: GUSMIDI.ORG)." }
            Say "The title and demos play with sound and music. Any key for the menu, Esc backs out, Quit ends it."
        }
    }
    $dbArgs += @("-c", "mount d $appDir", "-c", "d:")
    if ($App -in @("duke3d", "rott") -and -not $Music) { $dbArgs += @("-c", "SET ULTRADIR=C:\ULTRASND") }
    foreach ($ac in @($appCmd)) { $dbArgs += @("-c", $ac) }
} elseif (-not $NoDoom) { $dbArgs += @("-c", "doom -config $doomCfg") }
$quoted = $dbArgs | ForEach-Object { if ($_ -match '[\s=]') { "`"$_`"" } else { $_ } }
Say ""
Say "> dosbox-x $($quoted -join ' ')"
Say "GUS uploads by $Upload. Upload limit: $(if ($MaxUploads -gt 0) { $MaxUploads } else { 'none' }). Quit Doom, then close the DOSBox-X window."
if ($DryRun) { Finish }
$p = Start-Process -FilePath $dosbox -ArgumentList $quoted -WorkingDirectory $t -PassThru
$p.WaitForExit()
Say "DOSBox-X exited (code $($p.ExitCode))."
if ($App -eq "gusflop") {
    $res = Join-Path $appDir "RESULT.TXT"
    $rt = $(if (Test-Path $res) { "$(Get-Content $res -Raw)".Trim() } else { "GUSFLOP: no RESULT.TXT, it did not finish" })
    $lt = $(if (Test-Path $log) { "$(Get-Content $log -Raw)" } else { "" })
    $w = $(if ($lt -match '(\d+) uploads waited for the floppy') { [int]$Matches[1] } else { 0 })
    Say ""
    Say $rt
    if ($share) {
        Say "Uploads that came during a floppy DMA and waited for it: $w"
        if ($lt -match 'the game itself had to wait for (\d+) of them') { Say "  ... and the game with them: $($Matches[1])" }
    }
    if ($Net) {
        $dt = Join-Path $appDir "DHCP.TXT"
        if ($rt -notlike "GUSFLOP: PASS*" -and (Test-Path $dt)) { Say "DHCP said:"; Get-Content $dt | Where-Object { $_.Trim() } | ForEach-Object { Say "  $_" } }
        $nf = $(if ($lt -match '(\d+) of them while the floppy') { [int]$Matches[1] } else { 0 })
        Say "$(if ($Video) { 'Network and video' } else { 'Network' }) card accesses while the floppy's DMA ran: $nf"
        if ($nf -eq 0 -or $rt -notmatch ', pings [1-9]') { if ($rt -like "GUSFLOP: PASS*") { $rt = "no network traffic: $rt" } }
    }
    $ok = $rt -like "GUSFLOP: PASS*" -and $lt -notmatch 'CARD ACCESS STOPPED|bridge disabled' -and (-not $HwIrq -or $lt -match "hardware irq: the cards' real interrupt") -and (-not $share -or $w -gt 0)
    Say "RESULT: $(if ($ok) { 'PASS' } else { 'FAIL' })"
}
if ($HwIrq -and -not $Emulated) {
    Say ""
    if ((Test-Path $log) -and (Select-String -Path $log -Pattern "hardware irq: the cards' real interrupt" -SimpleMatch -Quiet)) {
        Select-String -Path $log -Pattern "interrupts on the wire|is polled from now on|are polled from now on" | ForEach-Object { Say "INTERRUPTS: $(($_.Line -replace '^.*ISA8888: ', ''))" }
    } else { Say "INTERRUPTS: NOT used in this run (see the 'hardware irq' line below, or rebuild with build.ps1)." }
}
# Automatic ASPM (2026-12-23): the bridge's last access is a card write (GF1
# reset), and the driver puts ASPM back only after a card read (rule 6).  One
# read of the IRQ status port, only while automatic mode waits for it.
if (-not $Emulated -and (Select-String -Path $ctl -SimpleMatch -Quiet "aspm auto")) {
    $as = Invoke-Native $ctl @("aspm", "auto", "show")
    $sr = Invoke-Native $ctl @("state")
    if ($LASTEXITCODE -eq 0 -and $as -match "ASPM held off|ASPM is still off") {
        Say "Automatic ASPM: one card read, so the driver can put ASPM back."
        Say "> it8888ctl in $(P 0x246) 1"
        Say (Invoke-Native $ctl @("in", (P 0x246), "1"))
    }
}
Show-DriverState "after the run"

Write-Report
Finish
