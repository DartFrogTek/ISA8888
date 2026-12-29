# Build it8dos.exe with Open Watcom, from Windows PowerShell 5.1 or PowerShell 7.
#
#   .\build.ps1                    asks for the Open Watcom folder the first time
#   .\build.ps1 -Watcom D:\ow      uses that folder
#   .\build.ps1 -Clean             removes build output first
#
# The folder is asked for once and kept in build\watcom-path.txt.  Press Enter
# at the question for <repo>\tools\watcom (ignored by git).  If the folder
# has no Open Watcom, the script offers to download the current Open Watcom
# 2.0 snapshot (about 150 MB) from github.com/open-watcom/open-watcom-v2 and
# unpack it there.  The output is dist\it8dos.exe and dist\fd8888.exe, and
# ..\gus8888\dist\gus8888.exe.
param(
    [string]$Watcom,
    [switch]$Clean
)
$ErrorActionPreference = "Stop"
$here = $PSScriptRoot
$repo = (Resolve-Path (Join-Path $here "..\..\..\..")).Path
$defaultDir = Join-Path $repo "tools\watcom"
$saved = Join-Path $here "build\watcom-path.txt"
$snapshotUrl = "https://github.com/open-watcom/open-watcom-v2/releases/download/Current-build/ow-snapshot.tar.xz"

function Test-Watcom([string]$dir) {
    return $dir -and (Test-Path (Join-Path $dir "binnt\wcl.exe")) -and (Test-Path (Join-Path $dir "h\stdio.h"))
}

function Install-Watcom([string]$dir) {
    Write-Host "No Open Watcom in $dir."
    $a = Read-Host "Download the Open Watcom 2.0 snapshot (about 150 MB) and unpack it there? [Y/n]"
    if ($a -and $a -notmatch '^[Yy]') { throw "No Open Watcom: install it, then run .\build.ps1 -Watcom <folder>" }
    New-Item -ItemType Directory -Force $dir | Out-Null
    $tmp = Join-Path $env:TEMP "ow-snapshot.tar.xz"
    Write-Host "Downloading $snapshotUrl ..."
    [Net.ServicePointManager]::SecurityProtocol = [Net.ServicePointManager]::SecurityProtocol -bor [Net.SecurityProtocolType]::Tls12
    $old = $ProgressPreference
    $ProgressPreference = "SilentlyContinue"   # the progress bar makes 5.1 downloads crawl
    try { Invoke-WebRequest -Uri $snapshotUrl -OutFile $tmp -UseBasicParsing } finally { $ProgressPreference = $old }
    Write-Host ("Downloaded {0:N0} bytes, SHA-256 {1}" -f (Get-Item $tmp).Length, (Get-FileHash $tmp -Algorithm SHA256).Hash)
    Write-Host "Unpacking to $dir ..."
    # Windows 10/11 have tar.exe (bsdtar); 7-Zip is the fall-back.
    $ok = $false
    $tar = Get-Command tar.exe -ErrorAction SilentlyContinue
    if ($tar) {
        & $tar.Source -xf $tmp -C $dir
        $ok = ($LASTEXITCODE -eq 0) -and (Test-Watcom $dir)
    }
    if (-not $ok) {
        Write-Host "tar.exe cannot unpack .xz on this Windows; using 7-Zip."
        $7z = @("$env:ProgramFiles\7-Zip\7z.exe", "${env:ProgramFiles(x86)}\7-Zip\7z.exe") | Where-Object { Test-Path $_ } | Select-Object -First 1
        if (-not $7z) { throw "Could not unpack $tmp (tar.exe failed and 7-Zip is not installed). Unpack it into $dir by hand, then run .\build.ps1 again." }
        $tarFile = Join-Path $env:TEMP "ow-snapshot.tar"
        & $7z x -y "-o$env:TEMP" $tmp | Out-Null
        & $7z x -y "-o$dir" $tarFile | Out-Null
        Remove-Item $tarFile -ErrorAction SilentlyContinue
    }
    Remove-Item $tmp -ErrorAction SilentlyContinue
    if (-not (Test-Watcom $dir)) { throw "Unpacked, but $dir\binnt\wcl.exe is missing." }
    Write-Host "Open Watcom is in $dir"
}

# Which folder: -Watcom, else the saved one, else ask.
if (-not $Watcom -and (Test-Path $saved)) {
    # Switching the PC off right after a build can leave this file empty or
    # full of zero bytes: ask again then.
    $line = [string](Get-Content $saved -TotalCount 1)
    if ($line.Trim() -and $line -notmatch '[\x00-\x1f]') { $Watcom = $line.Trim() }
    else { Write-Host "The saved Open Watcom folder in $saved is damaged." }
}
if (-not $Watcom) {
    $Watcom = Read-Host "Open Watcom folder (Enter = $defaultDir)"
    if (-not $Watcom) { $Watcom = $defaultDir }
}
$Watcom = $Watcom.Trim('"')
if (-not (Test-Watcom $Watcom)) { Install-Watcom $Watcom }
$Watcom = (Resolve-Path $Watcom).Path
New-Item -ItemType Directory -Force (Split-Path $saved) | Out-Null
Set-Content -Path $saved -Value $Watcom -Encoding ASCII

# The environment build_watcom.bat needs (start_watcom_here.bat sets the same
# for C:\WATCOM).  binnt64 first when the snapshot has it.
# Only for this build: put back the caller's environment afterwards, or
# Open Watcom's own cl.exe would shadow MSVC's in this PowerShell window.
$saveEnv = @{}
foreach ($n in "WATCOM", "PATH", "INCLUDE", "EDPATH") { $saveEnv[$n] = [Environment]::GetEnvironmentVariable($n, "Process") }
Write-Host "Open Watcom: $Watcom"

Push-Location $here
try {
    $env:WATCOM = $Watcom
    $bins = @("binnt64", "binnt") | ForEach-Object { Join-Path $Watcom $_ } | Where-Object { Test-Path $_ }
    $env:PATH = (($bins + @($env:PATH)) -join ";")
    $env:INCLUDE = (Join-Path $Watcom "h")
    $env:EDPATH = (Join-Path $Watcom "eddat")
    if ($Clean) { & cmd /c build_watcom.bat clean; if ($LASTEXITCODE -ne 0) { throw "clean failed" } }
    & cmd /c build_watcom.bat
    if ($LASTEXITCODE -ne 0) { throw "build failed: see build\err" }
    & cmd /c ..\gus8888\build_watcom.bat
    if ($LASTEXITCODE -ne 0) { throw "gus8888: build failed" }
} finally {
    Pop-Location
    foreach ($n in $saveEnv.Keys) { [Environment]::SetEnvironmentVariable($n, $saveEnv[$n], "Process") }
}
