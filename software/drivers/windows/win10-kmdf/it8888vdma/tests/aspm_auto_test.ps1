# aspm_auto_test.ps1 (2026-12-23): automatic ASPM on the real card (docs/isa8888/aspm.md).
#
# Run after the GUS card setup of this boot, with DOSBox-X closed:
#   ..\..\..\..\..\emulators\dosbox-x\run\dev_gus_doom.ps1 -SetupOnly -KeepAspm
#   .\aspm_auto_test.ps1                 # about 1 minute
#   .\aspm_auto_test.ps1 -Cycles 2000    # the switching part longer
#
# Port reads and writes on the GUS ports (io-timing, in) and the root port's two
# ASPM bits, switched by the driver.  No DMA.  Stops at the first failed command
# or slow access.  Ends with automatic mode off and ASPM as it was found.
param(
    [string]$Exe = (Join-Path $PSScriptRoot "..\dist\Debug_x64\it8888ctl.exe"),
    [int]$Cycles = 300,
    [int]$Ops = 4000
)
$ErrorActionPreference = "Stop"
$log = Join-Path $PSScriptRoot ("aspm-auto-test-{0:yyyyMMdd-HHmmss}.log" -f (Get-Date))
$bad = 0

function Say([string]$s) { Write-Host $s; Add-Content -Path $log -Value $s }
function Ctl {
    $ErrorActionPreference = "Continue"
    $o = (& $Exe @args 2>&1 | ForEach-Object { "$_" }) -join "`n"
    Add-Content -Path $log -Value "> $($args -join ' ')`n$o"
    if ($LASTEXITCODE -ne 0) { throw "it8888ctl $($args -join ' ') failed (exit $LASTEXITCODE):`n$o" }
    $o
}
function Num([string]$text, [string]$pattern) {
    if ($text -notmatch $pattern) { throw "not found in the output: $pattern`n$text" }
    [double]::Parse($Matches[1], [Globalization.CultureInfo]::InvariantCulture)
}
# us per batched 8-bit read, then one card read, so no card write is left pending
function ReadUs {
    $t = Num (Ctl io-timing $Ops) 'read  0x8246 \(IRQ status\)\s+([0-9.]+) us/op'
    [void](Ctl in 0x8246 1)
    $t
}
function LinkBits { [int](Num (Ctl aspm show) 'link control @\w+ = \w+: ASPM=(\d)') }
function Check([bool]$ok, [string]$what) {
    Say ("{0}  {1}" -f $(if ($ok) { "ok  " } else { "FAIL" }), $what)
    if (-not $ok) { $script:bad++ }
}

$on = $false
Push-Location $PSScriptRoot
try {
    [void](Ctl aspm auto off clear=counts)
    $base = LinkBits
    if ($base -eq 0) { throw "ASPM is off on the root port now. Run the setup with -KeepAspm after a reboot, or 'it8888ctl aspm restore' first." }
    $slowBefore = Num (Ctl safety) 'slow (\d+)[ ,(]'
    $slow = ReadUs
    Say ("ASPM {0}, automatic mode off: {1:N2} us per read" -f $base, $slow)

    $on = $true
    [void](Ctl aspm auto busy=0 idle=1000 writes=wait)
    $fast = ReadUs
    Check ($fast -lt $slow * 0.75) ("off before the first access (busy=0): {0:N2} us per read" -f $fast)
    Start-Sleep -Milliseconds 1500
    Check ((LinkBits) -eq $base) "back on after 1 s quiet"

    [void](Ctl aspm auto busy=600000 idle=1000)
    $t = ReadUs
    Check ($t -gt $slow * 0.75) ("not off yet (busy=600000): {0:N2} us per read" -f $t)

    [void](Ctl aspm auto busy=300 idle=5000)
    $until = (Get-Date).AddMilliseconds(1000)
    while ((Get-Date) -lt $until) { [void](Ctl in 0x8246 1) }
    $t = ReadUs
    Check ($t -lt $slow * 0.75) ("off after 0.3 s of use (busy=300): {0:N2} us per read" -f $t)
    Start-Sleep -Milliseconds 1000
    Check ((LinkBits) -eq 0) "still off 1 s later (idle=5000)"

    [void](Ctl aspm auto busy=0 idle=20)
    Start-Sleep -Milliseconds 300
    [void](Ctl aspm auto clear=counts)
    Say "$Cycles times off and on ..."
    for ($i = 0; $i -lt $Cycles; $i++) { [void](Ctl in 0x8246 1); Start-Sleep -Milliseconds 60 }
    $s = Ctl aspm auto show
    $n = Num $s 'turned off (\d+)'
    Check ($n -ge $Cycles * 0.9) "switched off $n times"
    Check ((Num $s 'failed (\d+)') -eq 0) "no switch failed; the slowest took $(Num $s 'worst (\d+)') us"

    [void](Ctl aspm auto off)
    $on = $false
    Start-Sleep -Milliseconds 200
    Check ((LinkBits) -eq $base) "automatic mode off: ASPM $base as before"
    Check ((Num (Ctl safety) 'slow (\d+)[ ,(]') -eq $slowBefore) "no slow access"
} catch {
    $bad++
    Say "STOPPED: $_"
    if ($on) { Say "automatic mode may still be on: 'it8888ctl aspm auto off', or reboot" }
} finally {
    Pop-Location
}
Say $(if ($bad) { "RESULT: $bad FAILED" } else { "RESULT: all passed" })
Say "log $log"
exit $(if ($bad) { 1 } else { 0 })
