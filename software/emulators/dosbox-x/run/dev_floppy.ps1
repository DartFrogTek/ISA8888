# dev_floppy.ps1: the real floppy in DOSBox-X as drive A:.
#
# Default (live): DOSBox-X reads the disk in the ISA8888's floppy drive
# while it runs.  [isa8888] card = fdc: every sector DOS asks for comes from
# the disk at that moment, over the proven DDMA channel 2 path, one track at
# a time.  A: is read only.  The program waits while the card reads: about 4 s
# for the first read (motor spin-up, recalibrate), then about 0.3 s per new
# track.  Swap disks, then type ISAFLOP to read the new one.  ISAFLOP /S
# shows the read counters.
#
# -Snapshot: the older way.  it8888ctl fdc-image reads the whole disk into an
# image first, and plain DOSBox-X mounts that image (no card access in
# DOSBox-X).  Sectors that stay bad are listed before DOSBox-X starts.
#
# Before the first run in a boot (DTK PII-101 fitted, channel 2 allowed with
# it8888vdma\tests\set_channel_mask.ps1 -Mask 0x0E, then a full power-off):
#   cd <repo>\software\drivers\windows\win10-kmdf\it8888vdma\tests
#   .\dev_fdc_readid.ps1
#
# Then, elevated, from this folder:
#   .\dev_floppy.ps1                    # live A: (geometry found by itself: 360K or 1.2 MB, 320K from the boot sector)
#   .\dev_floppy.ps1 -Geom 360k-250     # live, a 360 KB drive (also 360k, 320k, 320k-250, 1200k)
#   .\dev_floppy.ps1 -Snapshot          # read the whole disk to run\floppy\*.img first, then open the image
#   .\dev_floppy.ps1 -Image <file.img>  # open an image read before, no card access
#   .\dev_floppy.ps1 -Last              # open the newest image in run\floppy, no card access
#   .\dev_floppy.ps1 -Sim <file.img>    # live path with a simulated FDC holding the image: no card, no driver
#
# Works in Windows PowerShell 5.1 and PowerShell 7.

param(
    [ValidateSet("auto", "360k", "360k-250", "320k", "320k-250", "1200k")][string]$Geom = "auto",
    [ValidateRange(1, 50)][int]$Retries = 5,
    [switch]$Snapshot,
    [string]$Image = "",
    [switch]$Last,
    [string]$Sim = "",
    [string]$Slot = ""         # which ISA8888 when there are several: number, root port (28.3) or adapter (asm1083, it8893)
)
$ErrorActionPreference = "Stop"
$here   = Split-Path -Parent $MyInvocation.MyCommand.Path
. (Join-Path $here "..\..\..\drivers\windows\win10-kmdf\it8888vdma\tests\card_pick.ps1")
$repo   = (Resolve-Path (Join-Path $here "..\..\..\..")).Path
$ctl    = Join-Path $repo "software\drivers\windows\win10-kmdf\it8888vdma\dist\Debug_x64\it8888ctl.exe"
$dosbox = Join-Path $here "..\upstream\bin\x64\Release SDL2\dosbox-x.exe"
$conf   = Join-Path $here "..\conf\fdc-live.conf"
$outDir = Join-Path $here "floppy"
New-Item -ItemType Directory -Force $outDir | Out-Null

if (-not (Test-Path $dosbox)) { throw "DOSBox-X not found at $dosbox (build it with software\emulators\dosbox-x\build.ps1)" }

function Assert-Elevated($why) {
    $id = [Security.Principal.WindowsIdentity]::GetCurrent()
    if (-not (New-Object Security.Principal.WindowsPrincipal($id)).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
        throw "run this from an elevated PowerShell ($why)"
    }
}

# The floppy decode window must be set this boot (dev_fdc_readid.ps1 does it once).
function Assert-FdcBoot {
    $bootEv = Get-WinEvent -FilterHashtable @{LogName='System'; ProviderName='Microsoft-Windows-Kernel-Boot'; Id=27} -MaxEvents 1 -ErrorAction SilentlyContinue
    $boot = if ($bootEv) { $bootEv.TimeCreated.ToString("o") } else { (Get-CimInstance Win32_OperatingSystem).LastBootUpTime.ToString("o") }
    if ((Get-IsaMark $script:isa $boot) -ne "fdc") {
        Write-Host "This boot is not set up for the floppy yet. Run this first (once per boot):"
        Write-Host "  cd $repo\software\drivers\windows\win10-kmdf\it8888vdma\tests"
        Write-Host "  .\dev_fdc_readid.ps1$(if ($Slot) { " -Slot $Slot" })"
        exit 1
    }
}

# The card, before anything opens the driver.
function Select-Card {
    $script:isa = Select-IsaCard $ctl $Slot
    if (-not $isa.Ok) { throw $isa.Why }
    if ($isa.Text) { Write-Host $isa.Text }
    $no = Protect-IsaCard $ctl $isa
    if ($no) { throw $no }
}

# Start-Process with each argument quoted that needs it (Windows PowerShell
# 5.1 drops embedded quotes on a plain native command line).
function Start-DosBox([string[]]$dbArgs) {
    $quoted = $dbArgs | ForEach-Object { if ($_ -match '[\s=]') { "`"$_`"" } else { $_ } }
    Write-Host "> dosbox-x $($quoted -join ' ')"
    $p = Start-Process -FilePath $dosbox -ArgumentList $quoted -WorkingDirectory $outDir -PassThru
    $p.WaitForExit()
    Write-Host "DOSBox-X exited (code $($p.ExitCode))."
}

# ---- live: DOSBox-X reads the card (or the simulated FDC) ----
if (-not $Snapshot -and -not $Image -and -not $Last) {
    if (-not (Test-Path $conf)) { throw "missing $conf" }
    if (Get-Process dosbox-x, it8888ctl -ErrorAction SilentlyContinue) {
        throw "close DOSBox-X and it8888ctl first (the driver allows one user at a time)"
    }
    $log = Join-Path $outDir "dosbox-fdc-live.log"
    $dbArgs = @("-conf", $conf, "-defaultdir", $outDir,
                "-set", "log logfile=$log",
                "-set", "cpu cycles=max",
                "-set", "isa8888 fdc geometry=$Geom",
                "-set", "isa8888 fdc retries=$Retries")
    if ($Sim) {
        if (-not (Test-Path $Sim)) { throw "image not found: $Sim" }
        $Sim = (Resolve-Path $Sim).Path
        $len = (Get-Item $Sim).Length
        if ($len -notin @(327680, 368640, 1228800)) {
            throw "$Sim is $len bytes: not a 320K, 360K or 1.2 MB image (a failed fdc-image run leaves an empty one)"
        }
        $dbArgs += @("-set", "isa8888 backend=sim", "-set", "isa8888 fdc image=$Sim")
        Write-Host "SIMULATED FDC holding $Sim (no card, no driver)."
    } else {
        Assert-Elevated "DOSBox-X opens the it8888vdma driver"
        Select-Card
        if ($isa.Base -ne 0x8000) { $dbArgs += @("-set", ("isa8888 fdc base={0:x}" -f ($isa.Base + 0x7F0))) }
        if (Test-Path $ctl) {
            # the driver refuses a new user while a channel is left armed: say so before DOSBox-X starts
            $st = & $ctl state 2>&1 | Out-String
            $src = $LASTEXITCODE
            if ($src -eq 5 -or $src -eq 6) {
                # 5: a program exited with a channel armed; 6: the driver latched a slow access
                Write-Host $st
                Write-Host "The driver refuses card access until a power-off. Shut down from Start, switch off at the wall for 30 s, then run dev_fdc_readid.ps1 again."
                exit 1
            }
            if ($src -eq 4) { Write-Host $st; throw "the driver is in use by another program: close it first" }
        }
        Assert-FdcBoot
        Write-Host "Live A: on the real drive. The first read takes about 4 s."
    }
    $dbArgs += @("-c", "isaflop", "-c", "a:", "-c", "dir")
    Start-DosBox $dbArgs
    if (Test-Path $log) {
        Write-Host "--- floppy lines from $log :"
        Get-Content $log | Where-Object { $_ -match 'ISA8888 FDC' } | Select-Object -Last 40 | ForEach-Object { Write-Host $_ }
    }
    exit 0
}

# ---- snapshot / saved image ----
if ($Last) {
    $f = Get-ChildItem $outDir -Filter *.img | Where-Object { $_.Length -gt 0 } | Sort-Object LastWriteTime -Descending | Select-Object -First 1
    if (-not $f) { throw "no image in $outDir yet: run with -Snapshot first" }
    $Image = $f.FullName
}

if ($Image) {
    if (-not (Test-Path $Image)) { throw "image not found: $Image" }
    $Image = (Resolve-Path $Image).Path
    Write-Host "Opening $Image (no card access)."
} else {
    if (-not (Test-Path $ctl)) { throw "it8888ctl not found at $ctl (build it8888vdma first)" }
    Assert-Elevated "it8888ctl needs the driver"
    Select-Card
    Assert-FdcBoot
    $g = if ($Geom -eq "auto") { "360k" } else { $Geom }
    $Image = Join-Path $outDir ("floppy-{0}-{1}.img" -f $g, (Get-Date -Format "yyyyMMdd-HHmmss"))
    Write-Host "Reading the disk into $Image (about 35 s for 360K, longer with bad sectors) ..."
    Push-Location $outDir
    try {
        & $ctl fdc-image "geom=$g" "retries=$Retries" "out=$Image"
        $rc = $LASTEXITCODE
    } finally {
        Pop-Location
    }
    if ((Test-Path $Image) -and (Get-Item $Image).Length -eq 0) { Remove-Item $Image }
    if ($rc -eq 3 -or $rc -eq 6) {
        Write-Host "fdc-image stopped (exit $rc): see its RESULT line above. Not opening DOSBox-X."
        exit $rc
    }
    if (-not (Test-Path $Image)) { Write-Host "fdc-image wrote no image (exit $rc)."; exit 1 }
    if ($rc -eq 1) { Write-Host "Some sectors stayed bad (listed above): files that use them read with wrong bytes." }
}

# Plain DOSBox-X with no ISA8888 bridge: it only reads the image file.
if ($Image -match ' ') { throw "the image path has a space, which DOSBox-X's imgmount line cannot take here: $Image" }
Start-DosBox @("-defaultdir", $outDir,
               "-set", "cycles=max",
               "-c", "imgmount a $Image -t floppy -ro",
               "-c", "a:",
               "-c", "dir")
