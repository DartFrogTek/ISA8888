# Build and run the core tests.  Uses $env:CC, else cc/gcc/clang, else MSVC cl
# (run from a Developer PowerShell).  Works on Windows, Linux and macOS.
$ErrorActionPreference = "Stop"
$here = $PSScriptRoot
$core = Join-Path $here ".."
$out  = Join-Path $here "build"
New-Item -ItemType Directory -Force $out | Out-Null

# name -> sources (relative to core/), include dirs
$tests = @(
    @{ Name = "test_bridge";   Src = @("tests/test_bridge.c", "cards/isa8888_bridge.c"); Inc = @("cards") },
    @{ Name = "test_sb_lend";  Src = @("tests/test_sb_lend.c", "cards/isa8888_bridge.c"); Inc = @("cards") },
    @{ Name = "test_vdma8237"; Src = @("tests/test_vdma8237.c", "hw/vdma8237.c");        Inc = @() },
    @{ Name = "test_fdc";      Src = @("tests/test_fdc.c", "fdc/fdc.c");                Inc = @() },
    @{ Name = "test_floppy";   Src = @("tests/test_floppy.c", "cards/isa8888_floppy.c", "backends/sim/isa8888_fdc_sim.c", "fdc/fdc.c"); Inc = @() },
    @{ Name = "test_fdcgus";  Src = @("tests/test_fdcgus.c", "cards/isa8888_fdcgus.c", "cards/isa8888_floppy.c", "cards/isa8888_gf1.c", "backends/sim/isa8888_fdc_sim.c", "fdc/fdc.c"); Inc = @() },
    @{ Name = "test_share";   Src = @("tests/test_share.c", "cards/isa8888_share.c", "cards/isa8888_bridge.c", "cards/isa8888_floppy.c", "backends/sim/isa8888_fdc_sim.c", "fdc/fdc.c"); Inc = @(); Pthread = $true },
    @{ Name = "test_pair";    Src = @("tests/test_pair.c", "cards/isa8888_pair.c", "cards/isa8888_bridge.c", "backends/sim/isa8888_pair_sim.c", "backends/sim/isa8888_backend_sim.c", "backends/sim/isa8888_fdc_sim.c", "fdc/fdc.c"); Inc = @("cards") },
    @{ Name = "test_ddma";     Src = @("tests/test_ddma.c", "hw/ddma.c");               Inc = @() },
    @{ Name = "test_safety";   Src = @("tests/test_safety.c", "hw/safety.c");           Inc = @() },
    @{ Name = "test_it8888_cfg"; Src = @("tests/test_it8888_cfg.c", "hw/it8888_cfg.c");  Inc = @() },
    @{ Name = "test_pci_path"; Src = @("tests/test_pci_path.c", "hw/pci_path.c");      Inc = @() },
    @{ Name = "test_aspm_auto"; Src = @("tests/test_aspm_auto.c", "hw/aspm_auto.c");  Inc = @() },
    @{ Name = "test_gf1";      Src = @("tests/test_gf1.c", "cards/isa8888_gf1.c");      Inc = @("cards") },
    @{ Name = "test_service_hw"; Src = @("tests/test_service_hw.c", "hw/service_hw.c", "hw/ddma.c", "hw/it8888_cfg.c"); Inc = @() },
    @{ Name = "test_card_select"; Src = @("tests/test_card_select.c"); Inc = @("cards") },
    @{ Name = "test_mem"; Src = @("tests/test_mem.c", "cards/isa8888_mem.c", "hw/it8888_cfg.c", "hw/pci_path.c"); Inc = @() },
    @{ Name = "test_ne2k"; Src = @("tests/test_ne2k.c", "cards/isa8888_ne2k.c"); Inc = @() },
    @{ Name = "test_nic"; Src = @("tests/test_nic.c", "cards/isa8888_nic.c"); Inc = @() },
    @{ Name = "test_setup"; Src = @("tests/test_setup.c", "hw/setup.c", "hw/it8888_cfg.c"); Inc = @() },
    @{ Name = "test_find"; Src = @("tests/test_find.c", "cards/isa8888_find.c", "cards/isa8888_mem.c", "cards/isa8888_gf1.c", "hw/setup.c", "hw/it8888_cfg.c"); Inc = @() },
    @{ Name = "test_pnp"; Src = @("tests/test_pnp.c", "cards/isa8888_pnp.c", "cards/isa8888_find.c", "cards/isa8888_mem.c", "cards/isa8888_gf1.c", "hw/setup.c", "hw/it8888_cfg.c"); Inc = @() },
    @{ Name = "test_ortec"; Src = @("tests/test_ortec.c", "cards/isa8888_ortec.c", "cards/isa8888_pnp.c", "cards/isa8888_find.c", "cards/isa8888_mem.c", "cards/isa8888_gf1.c", "hw/setup.c", "hw/it8888_cfg.c"); Inc = @() },
    @{ Name = "test_scsi"; Src = @("tests/test_scsi.c", "cards/isa8888_scsi.c"); Inc = @() },
    @{ Name = "test_scsi_disk"; Src = @("tests/test_scsi_disk.c", "cards/isa8888_scsi_disk.c", "cards/isa8888_scsi.c"); Inc = @() },
    @{ Name = "test_ide"; Src = @("tests/test_ide.c", "cards/isa8888_ide.c"); Inc = @() },
    @{ Name = "test_ide_disk"; Src = @("tests/test_ide_disk.c", "cards/isa8888_ide_disk.c", "cards/isa8888_ide.c"); Inc = @() },
    @{ Name = "test_multi"; Src = @("tests/test_multi.c", "cards/isa8888_multi.c"); Inc = @() },
    @{ Name = "test_pgus"; Src = @("tests/test_pgus.c", "cards/isa8888_pgus.c", "cards/isa8888_mke.c", "cards/isa8888_gf1.c"); Inc = @() },
    @{ Name = "test_ports"; Src = @("tests/test_ports.c", "cards/isa8888_bridge.c"); Inc = @("cards") },
    @{ Name = "test_irq_route"; Src = @("tests/test_irq_route.c", "hw/irq_route.c"); Inc = @() },
    @{ Name = "test_irqline"; Src = @("tests/test_irqline.c"); Inc = @() },
    @{ Name = "test_irqwire"; Src = @("tests/test_irqwire.c"); Inc = @() },
    @{ Name = "test_recover"; Src = @("tests/test_recover.c", "hw/recover.c"); Inc = @() },
    @{ Name = "test_dosfront"; Src = @("tests/test_dosfront.c", "cards/isa8888_dosfront.c", "cards/isa8888_bridge.c", "hw/vdma8237.c"); Inc = @() },
    @{ Name = "test_dosfront_d16"; Src = @("tests/test_dosfront_d16.c", "cards/isa8888_dosfront.c", "cards/isa8888_bridge.c", "hw/vdma8237.c"); Inc = @("cards") },
    @{ Name = "test_dosfront_pair"; Src = @("tests/test_dosfront_pair.c", "cards/isa8888_dosfront.c", "cards/isa8888_pair.c", "cards/isa8888_bridge.c", "hw/vdma8237.c", "backends/sim/isa8888_pair_sim.c", "backends/sim/isa8888_backend_sim.c", "backends/sim/isa8888_fdc_sim.c", "fdc/fdc.c"); Inc = @("cards") }
)

$cc = $env:CC
if (-not $cc) { foreach ($c in "cc", "gcc", "clang") { if (Get-Command $c -ErrorAction SilentlyContinue) { $cc = $c; break } } }
# MSVC: cl on PATH (Developer PowerShell), else find Visual Studio with vswhere
# and run cl through its vcvars64.bat, so a plain PowerShell works too.
$vcvars = $null
# Open Watcom ships a cl.exe too; only Microsoft's counts here.
$clCmd = Get-Command cl -ErrorAction SilentlyContinue
if ($clCmd -and $clCmd.Source -match '(?i)watcom') {
    Write-Host "ignoring Open Watcom's cl ($($clCmd.Source)); using Visual Studio"
    $clCmd = $null
}
if (-not $cc -and -not $clCmd) {
    $vswhere = Join-Path ${env:ProgramFiles(x86)} "Microsoft Visual Studio\Installer\vswhere.exe"
    if (Test-Path $vswhere) {
        $vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
        if ($vs) {
            $bat = Join-Path $vs "VC\Auxiliary\Build\vcvars64.bat"
            if (Test-Path $bat) { $vcvars = $bat }
        }
    }
    if (-not $vcvars) { throw "no C compiler found (set CC, install gcc/clang, or install Visual Studio with the C++ tools)" }
}

$failed = 0
foreach ($t in $tests) {
    if ($t.Pthread -and -not $cc) { Write-Host "$($t.Name): skipped, it needs pthreads (gcc or clang)"; continue }
    $src = @($t.Src | ForEach-Object { Join-Path $core $_ })
    $inc = $t.Inc | ForEach-Object { Join-Path $core $_ }
    if ($cc) {
        $exe = Join-Path $out $t.Name
        & $cc -std=c99 -O1 -g -Wall -Wextra ($inc | ForEach-Object { "-I$_" }) @src -o $exe $(if ($t.Pthread) { "-lpthread" })
    } else {
        $exe = Join-Path $out "$($t.Name).exe"
        $clArgs = @("/nologo", "/W4", "/external:anglebrackets", "/external:W3", "/O1") + ($inc | ForEach-Object { "/I`"$_`"" }) + ($src | ForEach-Object { "`"$_`"" }) +
                  @("/Fe:`"$exe`"", "/Fo:`"$out\\`"")
        # Through a small batch file: cmd's quoting rules make a one-line
        # "vcvars && cl" with quoted paths fragile.
        $bat = Join-Path $out "build_$($t.Name).cmd"
        $lines = @("@echo off")
        if ($vcvars) { $lines += "set INCLUDE="; $lines += "set LIB="; $lines += "call `"$vcvars`" >nul || exit /b 1" }
        $lines += "cl $($clArgs -join ' ')"
        $lines += "exit /b %errorlevel%"
        Set-Content -Path $bat -Value $lines -Encoding ASCII
        & cmd /c $bat
    }
    if ($LASTEXITCODE -ne 0) { throw "build of $($t.Name) failed" }
    & $exe
    if ($LASTEXITCODE -ne 0) { $failed++ }
}
exit $failed
