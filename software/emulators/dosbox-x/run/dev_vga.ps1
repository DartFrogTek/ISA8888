# dev_vga.ps1: a real video card on the ISA8888 as DOSBox-X's video card.
#
# The picture is on the monitor that is plugged into the card.  The DOSBox-X
# window only takes the keyboard.  A VGA or EGA card runs its own BIOS; a CGA,
# Hercules, MDA or Tandy card is driven by DOSBox-X's BIOS.
#
# On a boot after a full power-off, elevated, from this folder (the card setup
# runs first if no other card script did it in this boot; other cards may be fitted too):
#   .\dev_vga.ps1                       # a DOS prompt on the card
#   .\dev_vga.ps1 -Game doom           # the card type and the commands from video_games.psd1
#   .\dev_vga.ps1 -Type cga            # a SerdaVision: make it a CGA card first
#   .\dev_vga.ps1 -Type cga -Run "cd \games\x; x"   # and run these DOS commands, then close
#   .\dev_vga.ps1 -Type cga -NoSwitch  # a real CGA card: nothing to switch
#   .\dev_vga.ps1 -Type cga -SwitchOnly   # only change the SerdaVision's type (dev_gus_doom.ps1 -Video does this)
#   .\dev_vga.ps1 -Slot asm1083         # which ISA8888, when there are several
#   .\dev_vga.ps1 -Sim <bios.bin>       # a simulated card with that BIOS: no card, no driver, no picture
#   .\dev_vga.ps1 -Sim none -Type cga   # a simulated card with no BIOS (cga, hercules, mda, tandy)
#   .\dev_vga.ps1 -Sim none -Type cga -GusFlop   # and a simulated PicoGUS and floppy next to it: sound uploads while a disk is read (about 90 s)
#
# -Type runs the SerdaVision's own SVSET in a short first DOSBox-X run.  Put
# SVSET (SVSET.EXE or SVSET.COM) in software\testbed\byo\serdavision.  The card
# keeps the type until the PC is switched off.
#
# C: in the guest is software\testbed\hdd.  Log: run\vga\dosbox-vga.log
#
# Works in Windows PowerShell 5.1 and PowerShell 7.

param(
    [string]$Slot = "",
    [ValidateSet("", "vga", "svga", "vgaxt", "ega", "egaxt", "cga", "colorplus", "pc1", "tandy", "hercules", "incolor", "mda")][string]$Type = "",
    [string]$Game = "",
    [string]$Run = "",
    [switch]$NoSwitch,
    [switch]$SwitchOnly,
    [string]$Sim = "",
    [switch]$GusFlop
)
$ErrorActionPreference = "Stop"
$here   = Split-Path -Parent $MyInvocation.MyCommand.Path
. (Join-Path $here "..\..\..\drivers\windows\win10-kmdf\it8888vdma\tests\card_pick.ps1")
$repo   = (Resolve-Path (Join-Path $here "..\..\..\..")).Path
$ctl    = Join-Path $repo "software\drivers\windows\win10-kmdf\it8888vdma\dist\Debug_x64\it8888ctl.exe"
$dosbox = Join-Path $here "..\upstream\bin\x64\Release SDL2\dosbox-x.exe"
$conf   = Join-Path $here "..\conf\vga-card.conf"
$hdd    = Join-Path $repo "software\testbed\hdd"
$outDir = Join-Path $here "vga"

if (-not (Test-Path $dosbox)) { throw "DOSBox-X not found at $dosbox (build it with software\emulators\dosbox-x\build.ps1)" }
if (Get-Process dosbox-x, it8888ctl -ErrorAction SilentlyContinue) { throw "close DOSBox-X and it8888ctl first (the driver allows one user at a time)" }
New-Item -ItemType Directory -Force $outDir | Out-Null
$outDir = (Resolve-Path $outDir).Path
$log = Join-Path $outDir "dosbox-vga.log"

$cmds = @(); $sets = @{}
if ($GusFlop -and (-not $Sim -or $Run -or $Game)) { throw "-GusFlop is for the simulated cards: with -Sim, without -Run and -Game (with real cards: dev_gus_doom.ps1 -App gusflop -Video)" }
if ($Run) { $cmds = @($Run.Split(";") | ForEach-Object { $_.Trim() } | Where-Object { $_ }) }
if ($Game) {
    $games = Import-PowerShellDataFile (Join-Path $here "video_games.psd1")
    if (-not $games.ContainsKey($Game)) { throw "no game '$Game' in run\video_games.psd1. There: $(($games.Keys | Sort-Object) -join ', ')" }
    $g = $games[$Game]
    if (-not $Type) { $Type = $g.Type }
    if (-not $cmds) { $cmds = @($g.Run) }
    if ($g.Set) { $sets = $g.Set }
}
# what the guest's PC BIOS has to be set to, like the video switches of a real PC
$machine = switch ($Type) { "hercules" { "hercules" } "incolor" { "hercules_incolor" } "mda" { "mda" } "tandy" { "tandy" } default { "cga" } }
$hasBios = $Type -in "", "vga", "svga", "vgaxt", "ega", "egaxt"

function Start-Dosbox([string[]]$a) {
    # each argument quoted that needs it (Windows PowerShell 5.1 drops embedded quotes on a plain native command line)
    $quoted = $a | ForEach-Object { if ($_ -match '[\s=]') { "`"$($_ -replace '"', '\"')`"" } else { $_ } }
    Start-Process -FilePath $dosbox -ArgumentList $quoted -WorkingDirectory $outDir -PassThru
}
# The text on the simulated card's screen, from its dump.
function Show-SimScreen([string]$file) {
    if (-not (Test-Path $file)) { return }
    $b = [IO.File]::ReadAllBytes($file)
    if ($b.Length -lt 4880) { return }
    Write-Host "--- the simulated card's screen, as text ---"
    for ($y = 0; $y -lt 25; $y++) {
        $s = -join (0..79 | ForEach-Object { $c = $b[880 + ($y * 80 + $_) * 2]; if ($c -ge 32 -and $c -lt 127) { [char]$c } else { " " } })
        if ($s.Trim()) { Write-Host $s.TrimEnd() }
    }
    Write-Host "---"
}
if (Test-Path $log) { Remove-Item $log }
$dbArgs = @("-conf", (Resolve-Path $conf).Path, "-defaultdir", $outDir, "-set", "log logfile=$log", "-set", "dosbox machine=$machine")
foreach ($k in $sets.Keys) { $dbArgs += @("-set", "$k=$($sets[$k])") }
if ($Sim) {
    $dump = Join-Path $outDir "sim-vga.dmp"
    if (Test-Path $dump) { Remove-Item $dump }
    $dbArgs += @("-set", "isa8888 backend=sim", "-set", "isa8888 sim vga dump=$dump")
    if ($hasBios) {
        if (-not (Test-Path $Sim)) { throw "BIOS file not found: $Sim" }
        $dbArgs += @("-set", "isa8888 sim vga bios=$((Resolve-Path $Sim).Path)")
        Write-Host "SIMULATED VGA card with $Sim (no card, no driver, no picture)."
    } else {
        $simType = switch ($Type) { "colorplus" { "cga" } "pc1" { "cga" } "incolor" { "hercules" } default { $Type } }
        $dbArgs += @("-set", "isa8888 sim vga type=$simType")
        Write-Host "SIMULATED $simType card (no card, no driver, no picture)."
    }
    if ($GusFlop) {
        $gf = (Resolve-Path (Join-Path $hdd "apps\gusflop\c")).Path
        $gfOut = Join-Path $gf "RESULT.TXT"
        if (Test-Path $gfOut) { Remove-Item $gfOut }
        $dbArgs += @("-set", "isa8888 card=gus", "-set", "isa8888 base=240", "-set", "isa8888 irq=5", "-set", "isa8888 dma=1",
                     "-set", "isa8888 video=true", "-set", "isa8888 floppy=true", "-set", "isa8888 fdc automount=true", "-set", "cpu cycles=fixed 30000",
                     "-c", "SET ULTRASND=240,1,1,5,5", "-c", "mount d `"$gf`"")
        $cmds = @("d:", "GUSFLOP")
        Write-Host "And a SIMULATED PicoGUS and floppy controller on the same ISA8888. GUSFLOP takes about 90 s."
    }
} else {
    $me = New-Object Security.Principal.WindowsPrincipal([Security.Principal.WindowsIdentity]::GetCurrent())
    if (-not $me.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) { throw "run this from an elevated PowerShell (the driver needs it)" }
    $isa = Select-IsaCard $ctl $Slot
    if (-not $isa.Ok) { throw $isa.Why }
    if ($isa.Text) { Write-Host $isa.Text }
    $no = Protect-IsaCard $ctl $isa
    if ($no) { throw $no }
    $ev = Get-WinEvent -FilterHashtable @{LogName='System'; ProviderName='Microsoft-Windows-Kernel-Boot'; Id=27} -MaxEvents 1 -ErrorAction SilentlyContinue
    $boot = if ($ev) { $ev.TimeCreated.ToString("o") } else { (Get-CimInstance Win32_OperatingSystem).LastBootUpTime.ToString("o") }
    $u = Use-IsaSetup $ctl $isa $boot @("video", "memory")
    if (-not $u.Ok) { Write-Host $u.Why; exit 1 }
    if ($Type -and -not $NoSwitch) {
        $sv = Join-Path $repo "software\testbed\byo\serdavision"
        $has = Get-ChildItem $sv -Filter "SVSET.*" -ErrorAction SilentlyContinue | Where-Object { $_.Extension -in ".exe", ".com" }
        if (-not $has -and $SwitchOnly) { Write-Host "No SVSET in ${sv}: the video card is used as it is."; exit 0 }
        if (-not $has) {
            throw "SVSET is not in $sv. Copy it there from the SerdaVision's disk or downloads, or use -NoSwitch when the card is a $Type card already."
        }
        # SVSET's own names
        $svName = switch ($Type) { "hercules" { "HGC" } default { $Type.ToUpper() } }
        $svOut = Join-Path $sv "SVTYPE.OUT"
        if (Test-Path $svOut) { Remove-Item $svOut }
        Write-Host "Making the card a $svName card (SVSET /M:$svName) ..."
        # the card's BIOS is read from the card here, not from a copy: it changes with the type
        $p = Start-Dosbox (@("-conf", (Resolve-Path $conf).Path, "-defaultdir", $outDir, "-set", "log logfile=$(Join-Path $outDir 'dosbox-switch.log')",
                             "-set", "dosbox machine=$machine", "-set", "isa8888 bios copy=false", "-c", "mount p `"$((Resolve-Path $sv).Path)`"",
                             "-c", "p:", "-c", "svset /M:$svName > SVTYPE.OUT", "-c", "exit"))
        if (-not $p.WaitForExit(90000)) { throw "SVSET did not end in 90 s. Close the DOSBox-X window. Its log: $(Join-Path $outDir 'dosbox-switch.log')" }
        $said = if (Test-Path $svOut) { (Get-Content $svOut | Where-Object { $_.Trim() }) -join "`n" } else { "" }
        Write-Host $(if ($said) { $said } else { "SVSET said nothing." })
        if ($said -match "no SerdaVision") { throw "SVSET did not find the card. With a card that is no SerdaVision, use -NoSwitch." }
    }
    if ($SwitchOnly) { exit 0 }
    Write-Host "The picture comes on the card's own monitor. Type in the DOSBox-X window; EXIT ends it."
}
if (Test-Path $hdd) { $dbArgs += @("-c", "mount c `"$((Resolve-Path $hdd).Path)`"", "-c", "c:") }
if ($cmds) {
    $cmds[-1] = "call $($cmds[-1])"    # so a batch file comes back for the exit
    foreach ($c in $cmds) { $dbArgs += @("-c", $c) }
    $dbArgs += @("-c", "exit")
}

$p = Start-Dosbox $dbArgs
$p.WaitForExit()
Write-Host "DOSBox-X exited (code $($p.ExitCode))."
if ($Sim) { Show-SimScreen $dump }
if ($GusFlop) { Write-Host $(if (Test-Path $gfOut) { (Get-Content $gfOut -Raw).Trim() } else { "GUSFLOP: no RESULT.TXT, it did not finish" }) }
if (Test-Path $log) { Select-String -Path $log -Pattern 'ISA8888: ' | ForEach-Object { $_.Line } | Where-Object { $_ -notmatch 'SIM watch' } | Select-Object -Last 12 }
Write-Host "log: $log"
