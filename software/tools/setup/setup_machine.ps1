# Sets up a fresh Windows machine to run the ISA8888 card in DOSBox-X:
# toolchain, repo, driver, DOSBox-X and the test programs, in one go.
#
# Download and run it from an elevated PowerShell (no Git needed yet):
#
#   Set-ExecutionPolicy -Scope Process Bypass -Force
#   iwr https://raw.githubusercontent.com/dartfrogtek/isa8888/main/software/tools/setup/setup_machine.ps1 -OutFile $env:TEMP\setup_machine.ps1
#   & $env:TEMP\setup_machine.ps1
#
# Steps (each is skipped when it is already done, so run it again after the
# reboot it may ask for):
#   1. checks: elevated, x64, Secure Boot off, test-signing on (-EnableTestSigning turns it on)
#   2. toolchain: Git, Visual Studio 2022 (C++ desktop, Spectre libs, WDK
#      extension), Windows SDK and WDK 10.0.26100
#   3. repo: clone into -Dest, or pull if it is already there
#   4. driver: build, test-sign, install it8888vdma (needs test-signing on)
#   5. DOSBox-X: software\emulators\dosbox-x\build.ps1
#   6. test programs: software\testbed\fetch.ps1
#
# -SkipTools, -SkipDriver, -SkipDosbox, -SkipFetch leave a step out.
# Everything printed is also saved to setup_machine.log next to the repo.
param(
    [string]$Dest = "C:\ISA8888\isa8888",
    [string]$Repo = "https://github.com/dartfrogtek/isa8888.git",
    [string]$Branch = "main",
    [switch]$EnableTestSigning,
    [switch]$SkipTools,
    [switch]$SkipDriver,
    [switch]$SkipDosbox,
    [switch]$SkipFetch
)
$ErrorActionPreference = "Stop"
$ProgressPreference = "SilentlyContinue"
if ($PSVersionTable.PSEdition -ne 'Core') {
    [Net.ServicePointManager]::SecurityProtocol = [Net.ServicePointManager]::SecurityProtocol -bor [Net.SecurityProtocolType]::Tls12
}

function Say($m)  { Write-Host "[setup] $m" }
function Warn($m) { Write-Host "[setup] $m" -ForegroundColor Yellow }
function Stop-Setup($m) { Write-Host "[setup] STOP: $m" -ForegroundColor Red; Stop-Transcript | Out-Null; exit 1 }

$logDir = Split-Path -Parent $Dest
New-Item -ItemType Directory -Force $logDir | Out-Null
$log = Join-Path $logDir "setup_machine.log"
Start-Transcript -Path $log -Append | Out-Null

function Update-Path {
    $env:Path = [Environment]::GetEnvironmentVariable("Path", "Machine") + ";" +
                [Environment]::GetEnvironmentVariable("Path", "User")
}

# ---------------------------------------------------------------- 1. checks
$admin = ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole(
    [Security.Principal.WindowsBuiltInRole]::Administrator)
if (-not $admin) { Stop-Setup "run this from an elevated PowerShell (Run as administrator)" }
if (-not [Environment]::Is64BitOperatingSystem) { Stop-Setup "needs 64-bit Windows" }

$os = Get-CimInstance Win32_OperatingSystem
$cs = Get-CimInstance Win32_ComputerSystem
Say "$($os.Caption) build $($os.BuildNumber) on $($cs.Manufacturer) $($cs.Model)"

$secureBoot = $null
try { $secureBoot = Confirm-SecureBootUEFI } catch { $secureBoot = $null }  # throws on legacy BIOS boot
if ($secureBoot -eq $true) {
    Warn "Secure Boot is ON. A test-signed driver will not load while it is on."
    if ($cs.Manufacturer -match "HPE|Hewlett") {
        Warn "HPE: reboot, F9 System Utilities > System Configuration > BIOS/Platform Configuration (RBSU) >"
        Warn "     Server Security > Secure Boot Settings > Secure Boot Enforcement = Disabled, F10 save."
    } else {
        Warn "Turn it off in the firmware setup, then run this script again."
    }
}

$bcd = (& bcdedit /enum "{current}") -join "`n"
$bootOpts = (Get-ItemProperty "HKLM:\SYSTEM\CurrentControlSet\Control" -Name SystemStartOptions).SystemStartOptions
$testSigning = $bootOpts -match "TESTSIGNING"          # what this boot is running with
$needReboot = $false
if (-not $testSigning -and $bcd -match "testsigning\s+Yes") {
    Warn "test-signing is set for the next boot but this boot started without it; reboot before the driver can load"
    $needReboot = $true
} elseif (-not $testSigning) {
    if ($EnableTestSigning) {
        if ($secureBoot -eq $true) { Stop-Setup "turn Secure Boot off first; bcdedit refuses test-signing while it is on" }
        & bcdedit /set testsigning on | Out-Host
        if ($LASTEXITCODE -ne 0) { Stop-Setup "bcdedit /set testsigning on failed" }
        Say "test-signing turned on; it takes effect after a reboot"
        $needReboot = $true
    } else {
        Warn "test-signing is OFF. Run again with -EnableTestSigning (then reboot) so the driver can load."
    }
} else {
    Say "test-signing is on"
}

# ---------------------------------------------------------------- 2. toolchain
$vswhere = Join-Path ${env:ProgramFiles(x86)} "Microsoft Visual Studio\Installer\vswhere.exe"
$kits    = "${env:ProgramFiles(x86)}\Windows Kits\10"

function Test-Git { Update-Path; [bool](Get-Command git -ErrorAction SilentlyContinue) }
function Test-VS {
    if (-not (Test-Path $vswhere)) { return $false }
    $p = & $vswhere -version "[17.0,18.0)" -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 `
         Microsoft.VisualStudio.Component.VC.Runtimes.x86.x64.Spectre Component.Microsoft.Windows.DriverKit -property installationPath
    return [bool]$p
}
function Test-WDK { [bool](Get-ChildItem "$kits\Include\*\km\ntddk.h" -ErrorAction SilentlyContinue) -and
                    [bool](Get-ChildItem "$kits\Include\wdf\kmdf\*\wdf.h" -ErrorAction SilentlyContinue) }
function Test-SDK { [bool](Get-ChildItem "$kits\Include\*\um\windows.h" -ErrorAction SilentlyContinue) }

$haveWinget = [bool](Get-Command winget -ErrorAction SilentlyContinue)

function Install-Winget([string]$id, [string[]]$extra = @()) {
    Say "winget install $id"
    & winget install --id $id -e --source winget --accept-package-agreements --accept-source-agreements --disable-interactivity @extra | Out-Host
    # 0 = installed; -1978335189 = already installed / no newer version
    if ($LASTEXITCODE -ne 0 -and $LASTEXITCODE -ne -1978335189) { Warn "winget $id exit code $LASTEXITCODE" }
}

$vsComponents = @(
    "Microsoft.VisualStudio.Workload.NativeDesktop",
    "Microsoft.VisualStudio.Component.VC.Tools.x86.x64",
    "Microsoft.VisualStudio.Component.VC.Runtimes.x86.x64.Spectre",
    "Microsoft.VisualStudio.Component.VC.ATL",
    "Microsoft.VisualStudio.Component.VC.ATL.Spectre",
    "Microsoft.VisualStudio.Component.Windows11SDK.26100",
    "Component.Microsoft.Windows.DriverKit"
)

if (-not $SkipTools) {
    if (-not $haveWinget) {
        Warn "winget is not on this machine (usual on Windows Server). Using direct downloads for Git and Visual Studio."
    }

    if (Test-Git) { Say "Git: present" }
    elseif ($haveWinget) { Install-Winget "Git.Git" }
    else {
        $rel = Invoke-RestMethod "https://api.github.com/repos/git-for-windows/git/releases/latest"
        $asset = $rel.assets | Where-Object { $_.name -match '^Git-.*-64-bit\.exe$' } | Select-Object -First 1
        $exe = Join-Path $env:TEMP $asset.name
        Say "downloading $($asset.name)"
        Invoke-WebRequest $asset.browser_download_url -OutFile $exe
        Start-Process $exe -ArgumentList "/VERYSILENT", "/NORESTART" -Wait
    }
    if (-not (Test-Git)) { Stop-Setup "Git did not install" }

    if (Test-VS) { Say "Visual Studio 2022 with C++, Spectre libs and the WDK extension: present" }
    else {
        # --wait is a bootstrapper option only; setup.exe modify refuses it (exit 87)
        $vsArgs = @("--passive", "--norestart") + ($vsComponents | ForEach-Object { "--add", $_ })
        $existing = if (Test-Path $vswhere) { & $vswhere -version "[17.0,18.0)" -products * -property installationPath | Select-Object -First 1 }
        if ($existing) {
            Say "adding components to Visual Studio 2022 at $existing"
            $installer = Join-Path ${env:ProgramFiles(x86)} "Microsoft Visual Studio\Installer\setup.exe"
            Start-Process $installer -ArgumentList (@("modify", "--installPath", "`"$existing`"") + $vsArgs) -Wait
            # setup.exe can hand off to another installer process; wait for it too
            while (Get-Process -Name setup, vs_installer, vs_installershell -ErrorAction SilentlyContinue |
                   Where-Object { $_.Path -like "*Microsoft Visual Studio\Installer*" }) { Start-Sleep 5 }
        } else {
            $boot = Join-Path $env:TEMP "vs_community_2022.exe"
            Say "downloading the Visual Studio 2022 Community installer"
            Invoke-WebRequest "https://aka.ms/vs/17/release/vs_community.exe" -OutFile $boot
            Say "installing Visual Studio 2022 (this takes a while; the installer window shows progress)"
            Start-Process $boot -ArgumentList ($vsArgs + "--wait") -Wait
        }
        if (-not (Test-VS)) { Stop-Setup "Visual Studio 2022 is still missing a component. Open the Visual Studio Installer, Modify, and add: $($vsComponents -join ', ')" }
    }

    if (Test-SDK) { Say "Windows SDK: present" } elseif ($haveWinget) { Install-Winget "Microsoft.WindowsSDK.10.0.26100" }
    if (Test-WDK) { Say "WDK: present" }
    elseif ($haveWinget) { Install-Winget "Microsoft.WindowsWDK.10.0.26100" }
    else {
        # WDK 10.0.26100.6584, the last WDK for Visual Studio 2022 ("Other WDK downloads" page)
        $wdk = Join-Path $env:TEMP "wdksetup.exe"
        Say "downloading the WDK 10.0.26100 installer"
        Invoke-WebRequest "https://go.microsoft.com/fwlink/?linkid=2335869" -OutFile $wdk
        Say "installing the WDK (a few minutes, no window)"
        $p = Start-Process $wdk -ArgumentList "/quiet", "/norestart" -Wait -PassThru
        if ($p.ExitCode -ne 0 -and $p.ExitCode -ne 3010) { Warn "WDK installer exit code $($p.ExitCode)" }
    }
    if (-not (Test-WDK)) {
        Stop-Setup ("the WDK is not installed. Install 'WDK for Windows 11, version 24H2' (10.0.26100) from " +
                    "https://learn.microsoft.com/windows-hardware/drivers/download-the-wdk , then run this script again.")
    }
}

# ---------------------------------------------------------------- 3. repo
Update-Path
if (Test-Path (Join-Path $Dest ".git")) {
    Say "repo at ${Dest}: pulling $Branch"
    git -C $Dest fetch origin $Branch
    if ($LASTEXITCODE -ne 0) { Stop-Setup "git fetch failed" }
    git -C $Dest checkout $Branch
    git -C $Dest merge --ff-only "origin/$Branch"
    if ($LASTEXITCODE -ne 0) { Warn "could not fast-forward $Branch (local changes?); building what is there" }
} else {
    Say "cloning $Repo into $Dest"
    git clone --branch $Branch $Repo $Dest
    if ($LASTEXITCODE -ne 0) { Stop-Setup "git clone failed" }
}
$drvDir = Join-Path $Dest "software\drivers\windows\win10-kmdf\it8888vdma"
$dbxDir = Join-Path $Dest "software\emulators\dosbox-x"

# ---------------------------------------------------------------- 4. driver
# A driver built for a newer KMDF than Windows has fails DriverEntry (Code 37).
# Inbox KMDF: 1809/LTSC 2019 1.27, 1903-1909 1.29, 2004-22H2 1.31.
if (-not $env:IT8888_KMDF_VERSION) {
    $b = [int]$os.BuildNumber
    $env:IT8888_KMDF_VERSION = if ($b -lt 18362) { "1.27" } elseif ($b -lt 19041) { "1.29" } else { "1.31" }
}
Say "building for KMDF $env:IT8888_KMDF_VERSION (Windows build $($os.BuildNumber))"
$dev = Get-PnpDevice -PresentOnly -ErrorAction SilentlyContinue | Where-Object { $_.InstanceId -like "PCI\VEN_1283&DEV_8888*" }
if ($dev) { $dev | ForEach-Object { Say "IT8888 found: $($_.InstanceId) [$($_.Status)] $($_.FriendlyName)" } }
else { Warn "no IT8888 (PCI\VEN_1283&DEV_8888) on the PCI bus. Check the adapter and the ISA8888 are seated and powered." }
$asm = Get-PnpDevice -PresentOnly -ErrorAction SilentlyContinue | Where-Object { $_.InstanceId -like "PCI\VEN_1B21&DEV_1080*" }
if ($asm) { Say "ASM1083 bridge found: $($asm[0].InstanceId)" }

if (-not $SkipDriver) {
    if ($needReboot) {
        # build now so a compile problem shows up before the reboot; install after it
        Say "building it8888vdma and it8888ctl (Debug x64); it is installed after the reboot"
        Push-Location $drvDir
        try {
            & cmd /c "build_all_direct.bat Debug x64"
            if ($LASTEXITCODE -ne 0) { Stop-Setup "driver build failed (see the output above)" }
        } finally { Pop-Location }
    } elseif (-not $testSigning) {
        Warn "skipping the driver: test-signing is off (run with -EnableTestSigning, reboot, run again)"
    } elseif ($secureBoot -eq $true) {
        Warn "skipping the driver: Secure Boot is on"
    } else {
        $svc = Get-Service it8888vdma -ErrorAction SilentlyContinue
        if ($svc -and $svc.Status -eq "Running") {
            Say "it8888vdma is installed and running; not reinstalling (run install_rebuild_it8888vdma_signed.bat to rebuild)"
        } else {
            Say "building, signing and installing it8888vdma (Debug x64)"
            Push-Location $drvDir
            try {
                & cmd /c "install_rebuild_it8888vdma_signed.bat Debug x64 -NoPause"
                $rc = $LASTEXITCODE
            } finally { Pop-Location }
            $inStore = (pnputil /enum-drivers | Out-String) -match "it8888vdma\.inf"
            $svc = Get-Service it8888vdma -ErrorAction SilentlyContinue
            if (-not ($svc -and $svc.Status -eq "Running")) {
                if ($inStore) {
                    Say "the driver is installed; Windows hands the device over to it at the next boot (pnputil 3010)."
                    Say "reboot once more (shutdown /r /t 0), then run this script again."
                    Stop-Transcript | Out-Null
                    exit 0
                }
                Stop-Setup "driver build/install failed (exit $rc, see the output above)"
            }
        }
        $ctl = Join-Path $drvDir "dist\Debug_x64\it8888ctl.exe"
        & $ctl info | Out-Host
        & $ctl bridge-path | Out-Host
    }
}

# ---------------------------------------------------------------- 5. DOSBox-X
if (-not $SkipDosbox) {
    if (Test-Path (Join-Path $dbxDir "upstream\bin\x64\Release SDL2\dosbox-x.exe")) {
        Say "DOSBox-X: already built (run software\emulators\dosbox-x\build.ps1 to rebuild)"
    } else {
        Say "building DOSBox-X with the bridge"
        & powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $dbxDir "build.ps1")
        if ($LASTEXITCODE -ne 0) { Stop-Setup "DOSBox-X build failed; log: $dbxDir\build.log" }
    }
}

# ---------------------------------------------------------------- 6. test programs
if (-not $SkipFetch) {
    Say "fetching the test programs"
    & powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $Dest "software\testbed\fetch.ps1")
    if ($LASTEXITCODE -ne 0) { Warn "fetch.ps1 reported a problem; the runners need its programs" }
}

if ($needReboot) {
    Say "reboot now (shutdown /r /t 0), then run this script again to install the driver:"
    Say "  powershell -ExecutionPolicy Bypass -File `"$PSCommandPath`""
    Stop-Transcript | Out-Null
    exit 0
}
Say "done. Next, from an elevated PowerShell:"
Say "  cd `"$dbxDir\run`""
Say "  .\dev_gus_doom.ps1      # PicoGUS in GUS mode"
Say "  .\dev_sb.ps1 -Game duke3d   # PicoGUS in Sound Blaster mode"
Say "log: $log"
Stop-Transcript | Out-Null
