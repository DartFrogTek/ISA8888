# irq_try.ps1: a real hardware interrupt from the ISA cards in Windows.
#
#   powershell -ExecutionPolicy Bypass -File .\irq_try.ps1            show only, changes nothing
#   powershell -ExecutionPolicy Bypass -File .\irq_try.ps1 -On        find the number and get it from Windows, through a small second device
#   powershell -ExecutionPolicy Bypass -File .\irq_try.ps1 -Test      card setup, then real interrupts from the cards, served by the driver, then as DOSBox-X does it
#   powershell -ExecutionPolicy Bypass -File .\irq_try.ps1 -Off       give it back and remove that device (administrator)
#
# SAVE YOUR WORK before -On and -Test.  If Windows stops with a blue screen
# during -On, the driver does not ask again by itself after the reboot.
param([switch]$On, [switch]$Test, [switch]$Off, [int]$Count = 1000)
$ErrorActionPreference = 'Stop'
if (@($On, $Test, $Off | Where-Object { $_ }).Count -gt 1) { throw 'one of -On, -Test, -Off' }
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$ctl = @("$here\..\dist\Debug_x64\it8888ctl.exe", "$here\it8888ctl.exe", "$here\..\it8888ctl.exe") |
    Where-Object { Test-Path -LiteralPath $_ } | Select-Object -First 1
if (-not $ctl) { throw 'it8888ctl.exe not found (dist\Debug_x64, or next to this script)' }
if ($On -or $Off) {
    $me = New-Object Security.Principal.WindowsPrincipal([Security.Principal.WindowsIdentity]::GetCurrent())
    if (-not $me.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) { throw 'run this as administrator' }
}
$log = Join-Path $here ("irq-try-{0:yyyyMMdd-HHmmss}.log" -f (Get-Date))
$script:rc = 0
function Say($t) { Write-Host $t; Add-Content -LiteralPath $log -Value $t }
function Invoke-Ctl([string[]]$a) {
    Say "> it8888ctl $($a -join ' ')"
    # stderr lines are text here, not errors
    $old = $ErrorActionPreference; $ErrorActionPreference = 'Continue'
    & $ctl @a 2>&1 | ForEach-Object { Say "$_" }
    $script:rc = $LASTEXITCODE
    $ErrorActionPreference = $old
}
# who has which interrupt line now: a shared line is allowed, but good to know
function Show-Lines {
    Say 'Interrupt lines in use (16 to 1023):'
    try {
        Get-CimInstance Win32_PnPAllocatedResource | ForEach-Object {
            $n = $_.Antecedent.IRQNumber
            if ($null -ne $n -and [uint32]$n -ge 16 -and [uint32]$n -lt 1024 -and $_.Dependent.DeviceID -notlike 'ACPI_HAL\*') {
                $id = $_.Dependent.DeviceID
                [pscustomobject]@{ N = [uint32]$n; Id = $id
                    Name = (Get-PnpDevice -InstanceId $id -ErrorAction SilentlyContinue).FriendlyName }
            }
        } | Sort-Object N | ForEach-Object { Say ("  {0,4}  {1}  ({2})" -f $_.N, $_.Name, $_.Id) }
    } catch { Say "  could not be listed: $($_.Exception.Message)" }
}

Invoke-Ctl @('version')
Show-Lines
Invoke-Ctl @('irq')
if ($Off) { Invoke-Ctl @('irq', 'off') }
elseif ($On) {
    Invoke-Ctl @('irq', 'on')
    $result = $rc
    Invoke-Ctl @('irq')
    Show-Lines
    # why, if it was refused: what Windows says about that device
    Get-PnpDevice -PresentOnly -ErrorAction SilentlyContinue | Where-Object { $_.HardwareID -contains 'ROOT\IT8888IRQ' } |
        ForEach-Object { Say "interrupt device: $($_.InstanceId) $($_.Status), problem $($_.Problem)" }
    $script:rc = $result
}
elseif ($Test) {
    Invoke-Ctl @('setup')
    if ($rc -ne 0) { Say 'IRQ TRY: the card setup failed'; exit 1 }
    Invoke-Ctl @('irq', 'test', "n=$Count")
    $result = $rc
    # the same again as DOSBox-X uses it: the driver only switches the line off and on
    if ($result -eq 0) { Invoke-Ctl @('irq', 'test', "n=$Count", 'generic'); $result = $rc }
    if ($result -ne 0) { Invoke-Ctl @('trace') }
    $script:rc = $result
}
Say "log: $log"
exit $rc
