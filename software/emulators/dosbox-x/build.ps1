# Sets up DOSBox-X with the ISA8888 bridge, from a fresh clone of this repo.
#
#   .\software\emulators\dosbox-x\build.ps1
#   .\software\emulators\dosbox-x\build.ps1 -SimOnly   # simulator build, no driver code
#   .\software\emulators\dosbox-x\build.ps1 -NoBuild   # patch and copy only
#
# Steps (each is safe to run again):
#   1. upstream\ submodule at the pinned commit (added on first run if missing)
#   2. apply patches\dosbox-x-hooks.patch (4 small hooks) unless already applied
#   3. copy the bridge into dosbox-x\src\hardware:
#        glue\isa8888.cpp, _fdc, _cd, _scsi        GPL glue (DOSBox-X side)
#        software\core\cards, software\core\backends   MIT core and backends
#        driver public.h -> it8888_public.h        the driver's IOCTL contract
#   4. build with Visual Studio 2022 (msbuild, x64)
#
# Result: upstream\bin\x64\Release SDL2\dosbox-x.exe (or bin\x64\SimOnly\ with -SimOnly).
# The runners in software\emulators\dosbox-x\run look for it there.
# Everything printed is also saved to software\emulators\dosbox-x\build.log.
param(
    [switch]$SimOnly,
    [switch]$NoBuild,
    [string]$Configuration = "Release SDL2"
)
$ErrorActionPreference = "Stop"
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$repo = (Resolve-Path (Join-Path $here "..\..\..")).Path
$dbx  = Join-Path $here "upstream"
$hw   = Join-Path $dbx "src\hardware"
$core = Join-Path $repo "software\core"
$drv  = Join-Path $repo "software\drivers\windows\win10-kmdf\it8888vdma\driver"

function Say($m) { Write-Host "[setup] $m" }

$log = Join-Path $here "build.log"
Start-Transcript -Path $log -Force | Out-Null
trap {
    Write-Host "[setup] FAILED: $_" -ForegroundColor Red
    Write-Host "[setup] log: $log"
    Stop-Transcript | Out-Null
    exit 1
}

# 1. submodule: upstream DOSBox-X at the pinned commit
$pin     = "05b0cfa68f9a95aacc0d462e96e3911cd597c98d"
$sub     = "software/emulators/dosbox-x/upstream"
$origin  = "https://github.com/joncampbell123/dosbox-x.git"
Push-Location $repo
try {
    $known = git config -f .gitmodules --get "submodule.$sub.path" 2>$null
    if (-not $known) {
        Say "adding the DOSBox-X submodule (first run)"
        git submodule add $origin $sub
        if ($LASTEXITCODE -ne 0) { throw "git submodule add failed" }
        git -C $sub checkout --quiet $pin
        if ($LASTEXITCODE -ne 0) { throw "could not check out $pin" }
        git add .gitmodules $sub
        Say "submodule added at $pin; commit .gitmodules and $sub"
    } elseif (-not (git ls-files --stage -- $sub) -and (Test-Path (Join-Path $dbx "src\dosbox.cpp"))) {
        # The tree is there but git's index has no entry for it (after a
        # reset or a fresh index): submodule update would fail with "pathspec
        # did not match".  Use the tree as it is.
        $head = git -C $dbx rev-parse HEAD 2>$null
        Say "upstream is not in git's index; using the tree as it is (HEAD $head)"
        if ($head -ne $pin) { Say "WARNING: upstream HEAD is not the pin $pin" }
        Say "to record it: git update-index --add --cacheinfo 160000,$pin,$sub"
    } else {
        git submodule update --init $sub
        if ($LASTEXITCODE -ne 0) { throw "git submodule update failed" }
    }
} finally { Pop-Location }
if (-not (Test-Path (Join-Path $dbx "src\dosbox.cpp"))) { throw "not a DOSBox-X tree: $dbx" }

# 2. hooks
$sdl = Join-Path $dbx "src\gui\sdlmain.cpp"
if (Select-String -Path $sdl -Pattern "ISA8888_Init" -Quiet) {
    Say "hooks already applied"
} else {
    Push-Location $dbx
    try {
        git apply --ignore-whitespace (Join-Path $here "patches\dosbox-x-hooks.patch")
        if ($LASTEXITCODE -ne 0) { throw "patches\dosbox-x-hooks.patch did not apply" }
    } finally { Pop-Location }
    Say "hooks applied"
}
# card = fdc (2026-12-16): four more compile units, for trees patched before
$vcx = Join-Path $dbx "vs\dosbox-x.vcxproj"
if (Select-String -Path $vcx -Pattern "isa8888_fdc.cpp" -SimpleMatch -Quiet) {
    Say "fdc build entries already applied"
} else {
    Push-Location $dbx
    try {
        git apply --ignore-whitespace (Join-Path $here "patches\dosbox-x-fdc.patch")
        if ($LASTEXITCODE -ne 0) { throw "patches\dosbox-x-fdc.patch did not apply" }
    } finally { Pop-Location }
    Say "fdc build entries applied"
}
# core config values (2026-12-20): core hw/it8888_cfg.c as its own compile unit
if (Select-String -Path $vcx -Pattern "it8888_cfg.c" -SimpleMatch -Quiet) {
    Say "core build entries already applied"
} else {
    Push-Location $dbx
    try {
        git apply --ignore-whitespace (Join-Path $here "patches\dosbox-x-core.patch")
        if ($LASTEXITCODE -ne 0) { throw "patches\dosbox-x-core.patch did not apply" }
    } finally { Pop-Location }
    Say "core build entries applied"
}
# a PicoGUS and the floppy on one ISA8888 (2026-12-23): core isa8888_share.c
if (Select-String -Path $vcx -Pattern "isa8888_share.c" -SimpleMatch -Quiet) {
    Say "share build entries already applied"
} else {
    Push-Location $dbx
    try {
        git apply --ignore-whitespace (Join-Path $here "patches\dosbox-x-share.patch")
        if ($LASTEXITCODE -ne 0) { throw "patches\dosbox-x-share.patch did not apply" }
    } finally { Pop-Location }
    Say "share build entries applied"
}
# two sound cards on one ISA8888 (2026-12-26): core isa8888_pair.c
if (Select-String -Path $vcx -Pattern "isa8888_pair.c" -SimpleMatch -Quiet) {
    Say "pair build entries already applied"
} else {
    Push-Location $dbx
    try {
        git apply --ignore-whitespace (Join-Path $here "patches\dosbox-x-pair.patch")
        if ($LASTEXITCODE -ne 0) { throw "patches\dosbox-x-pair.patch did not apply" }
    } finally { Pop-Location }
    Say "pair build entries applied"
}
# boot card = true (2026-12-24): one hook in the BIOS, to boot from a card
if (Select-String -Path (Join-Path $dbx "src\ints\bios.cpp") -Pattern "ISA8888_BootCard" -SimpleMatch -Quiet) {
    Say "boot card hook already applied"
} else {
    Push-Location $dbx
    try {
        git apply --ignore-whitespace (Join-Path $here "patches\dosbox-x-bootcard.patch")
        if ($LASTEXITCODE -ne 0) { throw "patches\dosbox-x-bootcard.patch did not apply" }
    } finally { Pop-Location }
    Say "boot card hook applied"
}
# a PicoMEM with DOSBox-X's own DOS (2026-12-24): its boot code comes back here
if (Select-String -Path (Join-Path $dbx "src\ints\bios.cpp") -Pattern "ISA8888_LegacyBoot" -SimpleMatch -Quiet) {
    Say "legacy boot hook already applied"
} else {
    Push-Location $dbx
    try {
        git apply --ignore-whitespace (Join-Path $here "patches\dosbox-x-legacyboot.patch")
        if ($LASTEXITCODE -ne 0) { throw "patches\dosbox-x-legacyboot.patch did not apply" }
    } finally { Pop-Location }
    Say "legacy boot hook applied"
}
# the CD-ROM drive on a PicoGUS (2026-12-27): IMGMOUNT takes ISA8888-CD
if (Select-String -Path $vcx -Pattern "isa8888_cd.cpp" -SimpleMatch -Quiet) {
    Say "CD-ROM hooks already applied"
} else {
    Push-Location $dbx
    try {
        git apply --ignore-whitespace (Join-Path $here "patches\dosbox-x-cdrom.patch")
        if ($LASTEXITCODE -ne 0) { throw "patches\dosbox-x-cdrom.patch did not apply" }
    } finally { Pop-Location }
    Say "CD-ROM hooks applied"
}
# the disk on a SCSI card (2026-12-27): ISASCSI.COM
if (Select-String -Path $vcx -Pattern "isa8888_scsi.cpp" -SimpleMatch -Quiet) {
    Say "SCSI build entries already applied"
} else {
    Push-Location $dbx
    try {
        git apply --ignore-whitespace (Join-Path $here "patches\dosbox-x-scsi.patch")
        if ($LASTEXITCODE -ne 0) { throw "patches\dosbox-x-scsi.patch did not apply" }
    } finally { Pop-Location }
    Say "SCSI build entries applied"
}
# the PicoGFX as a second monitor (2026-12-27): one hook after each picture
if (Select-String -Path $vcx -Pattern "isa8888_picogfx.cpp" -SimpleMatch -Quiet) {
    Say "screen hook already applied"
} else {
    Push-Location $dbx
    try {
        git apply --ignore-whitespace (Join-Path $here "patches\dosbox-x-screen.patch")
        if ($LASTEXITCODE -ne 0) { throw "patches\dosbox-x-screen.patch did not apply" }
    } finally { Pop-Location }
    Say "screen hook applied"
}
# isa8888_scsi.cpp and isa8888_scsi.c both made isa8888_scsi.obj, and one of them
# was missing at the link: trees patched on 2026-12-27 before that was found
$text = [IO.File]::ReadAllText($vcx)
$old  = '<ClCompile Include="..\src\hardware\isa8888_scsi.cpp" />'
if ($text.Contains($old)) {
    $bom = [IO.File]::ReadAllBytes($vcx)[0] -eq 0xEF
    $new = '<ClCompile Include="..\src\hardware\isa8888_scsi.cpp"><ObjectFileName>$(IntDir)isa8888_scsi_glue.obj</ObjectFileName></ClCompile>'
    [IO.File]::WriteAllText($vcx, $text.Replace($old, $new), (New-Object Text.UTF8Encoding($bom)))
    Say "SCSI build entries corrected (two files had the same object name)"
}

# 3. bridge files
$files = @(
    @{ Src = Join-Path $here "glue\isa8888.cpp";                              Dst = "isa8888.cpp" },
    @{ Src = Join-Path $here "glue\isa8888_fdc.cpp";                          Dst = "isa8888_fdc.cpp" },
    @{ Src = Join-Path $here "glue\isa8888_cd.cpp";                           Dst = "isa8888_cd.cpp" },
    @{ Src = Join-Path $here "glue\isa8888_scsi.cpp";                         Dst = "isa8888_scsi.cpp" },
    @{ Src = Join-Path $here "glue\isa8888_picogfx.cpp";                      Dst = "isa8888_picogfx.cpp" },
    @{ Src = Join-Path $here "glue\picogfx\pgfx_pack.h";                      Dst = "picogfx\pgfx_pack.h" },
    @{ Src = Join-Path $here "glue\picogfx\pgfx_code.h";                      Dst = "picogfx\pgfx_code.h" },
    @{ Src = Join-Path $here "glue\picogfx\pgfx_protocol.h";                  Dst = "picogfx\pgfx_protocol.h" },
    @{ Src = Join-Path $core "cards\isa8888_bridge.c";                       Dst = "isa8888_bridge.c" },
    @{ Src = Join-Path $core "cards\isa8888_bridge.h";                       Dst = "isa8888_bridge.h" },
    @{ Src = Join-Path $core "cards\isa8888_gf1.h";                          Dst = "isa8888_gf1.h" },
    @{ Src = Join-Path $core "backends\win32\isa8888_backend_win32.c";        Dst = "isa8888_backend_win32.c" },
    @{ Src = Join-Path $core "backends\win32\isa8888_backend_win32.h";        Dst = "isa8888_backend_win32.h" },
    @{ Src = Join-Path $core "backends\sim\isa8888_backend_sim.c";            Dst = "isa8888_backend_sim.c" },
    @{ Src = Join-Path $core "backends\sim\isa8888_backend_sim.h";            Dst = "isa8888_backend_sim.h" },
    @{ Src = Join-Path $core "backends\sim\isa8888_crt.h";                    Dst = "isa8888_crt.h" },
    @{ Src = Join-Path $core "backends\sim\isa8888_vga_sim.c";            Dst = "isa8888_vga_sim.c" },
    @{ Src = Join-Path $core "backends\sim\isa8888_vga_sim.h";            Dst = "isa8888_vga_sim.h" },
    @{ Src = Join-Path $core "backends\sim\isa8888_picomem_sim.c";            Dst = "isa8888_picomem_sim.c" },
    @{ Src = Join-Path $core "backends\sim\isa8888_picomem_sim.h";            Dst = "isa8888_picomem_sim.h" },
    @{ Src = Join-Path $drv  "public.h";                                      Dst = "it8888_public.h" },
    # the floppy core keeps its folder layout (its includes are relative)
    @{ Src = Join-Path $core "cards\isa8888_floppy.c";                       Dst = "isa8888core\cards\isa8888_floppy.c" },
    @{ Src = Join-Path $core "cards\isa8888_floppy.h";                       Dst = "isa8888core\cards\isa8888_floppy.h" },
    @{ Src = Join-Path $core "cards\isa8888_bridge.h";                       Dst = "isa8888core\cards\isa8888_bridge.h" },
    @{ Src = Join-Path $core "cards\isa8888_share.c";                        Dst = "isa8888core\cards\isa8888_share.c" },
    @{ Src = Join-Path $core "cards\isa8888_share.h";                        Dst = "isa8888core\cards\isa8888_share.h" },
    @{ Src = Join-Path $core "cards\isa8888_pair.c";                            Dst = "isa8888core\cards\isa8888_pair.c" },
    @{ Src = Join-Path $core "cards\isa8888_pair.h";                            Dst = "isa8888core\cards\isa8888_pair.h" },
    @{ Src = Join-Path $core "backends\sim\isa8888_pair_sim.c";                 Dst = "isa8888core\backends\sim\isa8888_pair_sim.c" },
    @{ Src = Join-Path $core "backends\sim\isa8888_pair_sim.h";                 Dst = "isa8888core\backends\sim\isa8888_pair_sim.h" },
    @{ Src = Join-Path $core "cards\isa8888_mke.c";                             Dst = "isa8888core\cards\isa8888_mke.c" },
    @{ Src = Join-Path $core "cards\isa8888_mke.h";                             Dst = "isa8888core\cards\isa8888_mke.h" },
    @{ Src = Join-Path $core "cards\isa8888_scsi.c";                            Dst = "isa8888core\cards\isa8888_scsi.c" },
    @{ Src = Join-Path $core "cards\isa8888_scsi.h";                            Dst = "isa8888core\cards\isa8888_scsi.h" },
    @{ Src = Join-Path $core "cards\isa8888_ide.c"; Dst = "isa8888core\cards\isa8888_ide.c" },
    @{ Src = Join-Path $core "cards\isa8888_ide.h"; Dst = "isa8888core\cards\isa8888_ide.h" },
    @{ Src = Join-Path $core "cards\isa8888_ide_disk.c"; Dst = "isa8888core\cards\isa8888_ide_disk.c" },
    @{ Src = Join-Path $core "cards\isa8888_ide_disk.h"; Dst = "isa8888core\cards\isa8888_ide_disk.h" },
    @{ Src = Join-Path $core "cards\isa8888_fat16.h"; Dst = "isa8888core\cards\isa8888_fat16.h" },
    @{ Src = Join-Path $core "cards\isa8888_irqline.h";                      Dst = "isa8888core\cards\isa8888_irqline.h" },
    @{ Src = Join-Path $core "cards\isa8888_irqwire.h";                      Dst = "isa8888core\cards\isa8888_irqwire.h" },
    @{ Src = Join-Path $core "fdc\fdc.c";                                    Dst = "isa8888core\fdc\fdc.c" },
    @{ Src = Join-Path $core "include\isa8888\fdc.h";                        Dst = "isa8888core\include\isa8888\fdc.h" },
    @{ Src = Join-Path $core "include\isa8888\types.h";                      Dst = "isa8888core\include\isa8888\types.h" },
    @{ Src = Join-Path $core "backends\sim\isa8888_fdc_sim.c";              Dst = "isa8888core\backends\sim\isa8888_fdc_sim.c" },
    @{ Src = Join-Path $core "backends\sim\isa8888_fdc_sim.h";              Dst = "isa8888core\backends\sim\isa8888_fdc_sim.h" },
    @{ Src = Join-Path $core "backends\sim\isa8888_crt.h";                  Dst = "isa8888core\backends\sim\isa8888_crt.h" },
    # IT8888 config values (window words and the match the glue checks them with)
    @{ Src = Join-Path $core "hw\it8888_cfg.c";                              Dst = "isa8888core\hw\it8888_cfg.c" },
    @{ Src = Join-Path $core "include\isa8888\it8888_cfg.h";                Dst = "isa8888core\include\isa8888\it8888_cfg.h" }
)
foreach ($f in $files) {
    $dst = Join-Path $hw $f.Dst
    $dir = Split-Path -Parent $dst
    if (-not (Test-Path $dir)) { New-Item -ItemType Directory -Force $dir | Out-Null }
    Copy-Item -Force $f.Src $dst
}
Say "copied $($files.Count) bridge files into src\hardware"

if ($NoBuild) { Say "done (-NoBuild)"; Stop-Transcript | Out-Null; exit 0 }

# 4. build
$vswhere = Join-Path ${env:ProgramFiles(x86)} "Microsoft Visual Studio\Installer\vswhere.exe"
if (-not (Test-Path $vswhere)) { throw "Visual Studio 2022 not found (no vswhere.exe)" }
$vs = & $vswhere -latest -products * -requires Microsoft.Component.MSBuild -property installationPath
$msbuild = Join-Path $vs "MSBuild\Current\Bin\MSBuild.exe"
if (-not (Test-Path $msbuild)) { throw "MSBuild not found under $vs" }

$vsdir = Join-Path $dbx "vs"
$common = @("/m", "/nologo", "/v:m",
            "/p:Configuration=$Configuration", "/p:Platform=x64", "/p:PlatformToolset=v143")
function Invoke-MSBuild($what, [string[]]$extra) {
    Say "msbuild $what"
    & $msbuild $what @common @extra
    if ($LASTEXITCODE -ne 0) { throw "DOSBox-X build failed in $what (exit $LASTEXITCODE)" }
}
Push-Location $vsdir
try {
    # The solution builds the libraries dosbox-x.exe links against (pdcurses, zlib, png, ...).
    # Building dosbox-x.vcxproj on its own skips them and fails at link time.
    Invoke-MSBuild "dosbox-x.sln" @()
    if ($SimOnly) {
        # Second link of dosbox-x only, with the driver backend compiled out.
        $env:CL = "/DISA8888_NO_DRIVER"
        Invoke-MSBuild "dosbox-x.vcxproj" @("/p:SolutionDir=$vsdir\", "/p:BuildProjectReferences=false",
                                           "/p:OutDir=$dbx\bin\x64\SimOnly\", "/p:IntDir=$dbx\obj\dosbox-x-simonly\")
    }
} finally { Pop-Location; if ($SimOnly) { Remove-Item Env:\CL -ErrorAction SilentlyContinue } }
$out = if ($SimOnly) { "bin\x64\SimOnly\dosbox-x.exe" } else { "bin\x64\$Configuration\dosbox-x.exe" }
Say "built $(Join-Path $dbx $out)"
Stop-Transcript | Out-Null
