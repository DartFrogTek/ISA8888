# dev_picomem.ps1: a real PicoMEM on the ISA8888, in DOSBox-X.
#
# The card's own BIOS runs at start (press S for its setup), then DOSBox-X's own
# DOS starts, with the PicoMEM's memory for programs that want expanded memory.
# The picture is in the DOSBox-X window.
#
# The first time, in its setup: Memory, EMS Port 2A8, EMS Addr E000, then Esc.
# Put PMEMM.EXE and PM2000.COM (from the PicoMEM's downloads) in
# software\testbed\byo\picomem: PMEMM is then loaded at every start, and -Net
# loads PM2000, the packet driver for its WiFi network card.
#
# Once per boot, after a full power-off, with only the PicoMEM fitted:
#   cd <repo>\software\testbed
#   .\card_memory.ps1 -PicoMem
#
# Then, elevated, from this folder:
#   .\dev_picomem.ps1                      # DOSBox-X's DOS with the PicoMEM's memory
#   .\dev_picomem.ps1 -Net                 # and its network card (WiFi)
#   .\dev_picomem.ps1 -Boot                # boot from the disk images on the card
#   .\dev_picomem.ps1 -Irq 5               # the IRQ jumper on the card (default 7)
#   .\dev_picomem.ps1 -Slot asm1083        # which ISA8888, when there are several
#   .\dev_picomem.ps1 -Sim <bios.bin> [-Floppy <image>]   # a simulated card: no card, no driver
#
# C: in the guest is software\testbed\hdd, P: is software\testbed\byo\picomem.
# Log: run\picomem\dosbox-picomem.log
#
# Works in Windows PowerShell 5.1 and PowerShell 7.

param(
    [string]$Slot = "",
    [ValidateSet(3, 5, 6, 7)][int]$Irq = 7,
    [switch]$Boot,
    [switch]$Net,
    [string]$Sim = "",
    [string]$Floppy = ""
)
$ErrorActionPreference = "Stop"
$here   = Split-Path -Parent $MyInvocation.MyCommand.Path
. (Join-Path $here "..\..\..\drivers\windows\win10-kmdf\it8888vdma\tests\card_pick.ps1")
$repo   = (Resolve-Path (Join-Path $here "..\..\..\..")).Path
$ctl    = Join-Path $repo "software\drivers\windows\win10-kmdf\it8888vdma\dist\Debug_x64\it8888ctl.exe"
$dosbox = Join-Path $here "..\upstream\bin\x64\Release SDL2\dosbox-x.exe"
$conf   = Join-Path $here "..\conf\picomem.conf"
$hdd    = Join-Path $repo "software\testbed\hdd"
$tools  = Join-Path $repo "software\testbed\byo\picomem"
$outDir = Join-Path $here "picomem"

if (-not (Test-Path $dosbox)) { throw "DOSBox-X not found at $dosbox (build it with software\emulators\dosbox-x\build.ps1)" }
if (Get-Process dosbox-x, it8888ctl -ErrorAction SilentlyContinue) { throw "close DOSBox-X and it8888ctl first (the driver allows one user at a time)" }
New-Item -ItemType Directory -Force $outDir | Out-Null
$outDir = (Resolve-Path $outDir).Path
$log = Join-Path $outDir "dosbox-picomem.log"
if (Test-Path $log) { Remove-Item $log }
$dbArgs = @("-conf", (Resolve-Path $conf).Path, "-defaultdir", $outDir, "-set", "log logfile=$log", "-set", "isa8888 irq=$Irq")
if ($Boot) { $dbArgs += @("-set", "isa8888 boot card=true") }
if ($Sim) {
    if (-not (Test-Path $Sim)) { throw "BIOS file not found: $Sim" }
    $dbArgs += @("-set", "isa8888 backend=sim", "-set", "isa8888 sim picomem bios=$((Resolve-Path $Sim).Path)",
                 "-set", "isa8888 sim picomem config=$(Join-Path $outDir 'sim-picomem.cfg')")
    if ($Floppy) {
        if (-not (Test-Path $Floppy)) { throw "floppy image not found: $Floppy" }
        $dbArgs += @("-set", "isa8888 sim picomem floppy=$((Resolve-Path $Floppy).Path)")
    }
    Write-Host "SIMULATED PicoMEM with $Sim (no card, no driver)."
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
    $what = Get-IsaMark $isa $boot
    if ($what -ne "memory+picomem") {
        Write-Host "This boot is not set up for a PicoMEM$(if ($what) { " (it was set up for '$what')" }). After a full power-off, run this first:"
        Write-Host "  cd $repo\software\testbed"
        Write-Host "  .\card_memory.ps1 -PicoMem$(if ($Slot) { " -Slot $Slot" })"
        exit 1
    }
}
if (-not $Boot) {
    if (Test-Path $hdd) { $dbArgs += @("-c", "mount c `"$((Resolve-Path $hdd).Path)`"") }
    if (Test-Path $tools) {
        $dbArgs += @("-c", "mount p `"$((Resolve-Path $tools).Path)`"")
        if (Test-Path (Join-Path $tools "PMEMM.EXE")) { $dbArgs += @("-c", "device p:\pmemm.exe /n") }
        if ($Net) {
            if (-not (Test-Path (Join-Path $tools "PM2000.COM"))) { throw "PM2000.COM is not in $tools (it comes with the PicoMEM's downloads)" }
            $dbArgs += @("-c", "p:\pm2000 0x60")
        }
    } elseif ($Net) { throw "-Net needs PM2000.COM in $tools (it comes with the PicoMEM's downloads)" }
    if (-not (Test-Path (Join-Path $tools "PMEMM.EXE"))) { Write-Host "No PMEMM.EXE in $tools`: programs will not see the PicoMEM's memory. It comes with the PicoMEM's downloads." }
    if (Test-Path $hdd) { $dbArgs += @("-c", "c:") }
}

# each argument quoted that needs it (Windows PowerShell 5.1 drops embedded quotes on a plain native command line)
$quoted = $dbArgs | ForEach-Object { if ($_ -match '[\s=]') { "`"$($_ -replace '"', '\"')`"" } else { $_ } }
$p = Start-Process -FilePath $dosbox -ArgumentList $quoted -WorkingDirectory $outDir -PassThru
$p.WaitForExit()
Write-Host "DOSBox-X exited (code $($p.ExitCode))."
if (Test-Path $log) { Select-String -Path $log -Pattern 'ISA8888: ' | ForEach-Object { $_.Line } | Select-Object -Last 12 }
Write-Host "log: $log"
