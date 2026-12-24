# card_memory.ps1: what memory do the cards on an ISA8888 have? (2026-12-23)
#
# For cards with a BIOS or RAM: VGA cards, a PicoMEM.  Does the card setup of the
# boot if there was none (it8888ctl setup, for every card), looks for card BIOSes
# and RAM, and saves each BIOS found to a file.  Only reads, unless -Test names an area.
#
#   .\card_memory.ps1 -DryRun                   # print the steps, touch nothing
#   .\card_memory.ps1                           # which cards answer, memory, save the BIOSes
#   .\card_memory.ps1 -Vga                      # the same, and it fails without a video card
#   .\card_memory.ps1 -PicoMem                  # the same, and it fails without a PicoMEM
#   .\card_memory.ps1 -Test d2000-d3fff         # also test RAM there (it is put back as it was)
#
# Needs a boot after a full power-off.  All card scripts of a boot share one setup,
# in any order.  -All and -Port, needed before 2026-12-24, change nothing any more.
# Elevated, DOSBox-X closed.  Logs: regress\runs\<time>-memory\.
#
# Exit code: 0 done, 1 a test failed, 2 not run.

param(
    [string]$Slot = '',               # which ISA8888 when there are several
    [ValidatePattern('^([0-9a-fA-F]{1,3})?$')][string]$Port = '',
    [ValidatePattern('^([0-9a-fA-F]{5}-[0-9a-fA-F]{5})?$')][string]$Test = '',
    [switch]$Vga,
    [switch]$PicoMem,
    [switch]$All,
    [switch]$DryRun
)
$ErrorActionPreference = 'Stop'
$here  = Split-Path -Parent $MyInvocation.MyCommand.Path
$vdma  = Join-Path $here '..\drivers\windows\win10-kmdf\it8888vdma'
$ctl   = Join-Path $vdma 'dist\Debug_x64\it8888ctl.exe'
. (Join-Path (Join-Path $vdma 'tests') 'card_pick.ps1')

$isa = New-IsaCard; $boot = ''
function Quit([string]$why) { Write-Host $why; Write-Host 'NOT RUN'; exit 2 }
$need = @('memory') + $(if ($Vga) { 'video' }) + $(if ($PicoMem) { 'picomem' }) | Where-Object { $_ }
$runDir = $null
if (-not $DryRun) {
    if (-not (Test-Path $ctl)) { Quit "MISSING: $ctl" }
    $ctl = (Resolve-Path $ctl).Path
    $me = New-Object Security.Principal.WindowsPrincipal([Security.Principal.WindowsIdentity]::GetCurrent())
    if (-not $me.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) { Quit 'Run this in an elevated PowerShell (Run as administrator).' }
    if (Get-Process dosbox-x, it8888ctl -ErrorAction SilentlyContinue) { Quit 'Close DOSBox-X and it8888ctl first.' }
    $isa = Select-IsaCard $ctl $Slot; if (-not $isa.Ok) { Quit $isa.Why }
    $no = Protect-IsaCard $ctl $isa; if ($no) { Quit $no }
    # power-on identity and the once-per-boot marker, as in one_card.ps1
    $ev = Get-WinEvent -FilterHashtable @{LogName='System'; ProviderName='Microsoft-Windows-Kernel-Boot'; Id=27} -MaxEvents 1 -ErrorAction SilentlyContinue
    if ($ev) { $boot = $ev.TimeCreated.ToString('o'); $bootType = [int]$ev.Properties[0].Value }
    else { $boot = (Get-CimInstance Win32_OperatingSystem).LastBootUpTime.ToString('o'); $bootType = -1 }
    $no = Test-IsaResume $ctl $isa $bootType; if ($no) { Quit $no }
    $runDir = Join-Path $here ("regress\runs\{0}-memory" -f (Get-Date -Format 'yyyyMMdd-HHmmss'))
    $null = New-Item -ItemType Directory -Force $runDir
    $runDir = (Resolve-Path $runDir).Path
}
function Log([string]$s) {
    Write-Host $s
    if (-not $DryRun) { Add-Content -Path (Join-Path $runDir 'run.log') -Value $s -Encoding UTF8 }
}
function Ctl([string[]]$a) {
    $ErrorActionPreference = 'Continue'
    Log "> it8888ctl $($a -join ' ')"
    if ($DryRun) { return $null }
    $lines = New-Object System.Collections.Generic.List[string]
    Push-Location $runDir
    try {
        & $ctl @a 2>&1 | ForEach-Object {
            $s = $(if ($_ -is [System.Management.Automation.ErrorRecord]) { $_.Exception.Message } else { "$_" })
            $lines.Add($s); Log "    $s"
        }
        return [pscustomobject]@{ Exit = $LASTEXITCODE; Text = ($lines -join "`n") }
    } finally { Pop-Location }
}
# A setup step that failed: nothing more reaches the cards.
function Step([string[]]$a) {
    $r = Ctl $a
    if ($DryRun -or $r.Exit -eq 0) { return $r }
    Log "$($a[0]) failed (exit $($r.Exit)). Nothing more is sent to the cards."
    Log 'Shut down and power off at the wall for 30 s before anything else.'
    Log "logs: $runDir"; Log 'NOT RUN'; exit 2
}

Log "=== card memory$(if ($DryRun) { ' (DRY RUN)' }) $(Get-Date -Format 'yyyy-MM-dd HH:mm:ss') ==="
if (-not $DryRun -and $isa.Text) { Log $isa.Text }
$u = Use-IsaSetup $ctl $isa $boot $need { param($s) Log $s } $runDir -DryRun:$DryRun
if (-not $u.Ok) { Log $u.Why; Log "logs: $runDir"; Log 'NOT RUN'; exit 2 }
if (-not $u.Fresh) { Log "Card setup already ran this boot$(if ($null -ne $u.Fitted) { ". Cards that answered: $(if ($u.Fitted.Count) { $u.Fitted -join ', ' } else { 'none' })" })." }
$bad = 0
$r = Step @('mem-scan')
if (-not $DryRun) {
    $roms = [regex]::Matches($r.Text, '(?m)^([0-9A-F]{5})-[0-9A-F]{5}\s.*card BIOS, (\d+) bytes')
    foreach ($m in $roms) {
        $a = [Convert]::ToInt32($m.Groups[1].Value, 16)
        $file = "bios-$($m.Groups[1].Value).bin"
        $null = Step @('mem-read', "0x$($m.Groups[1].Value)", ('0x{0:X5}' -f ($a + [int]$m.Groups[2].Value - 1)), "out=$file")
        Log "saved $(Join-Path $runDir $file)"
    }
    if (-not $roms.Count) { Log 'No card BIOS found.' }
}
if ($Vga -and -not $DryRun -and @($roms | Where-Object { $_.Groups[1].Value -eq 'C0000' }).Count -eq 0) {
    Log 'No video BIOS at C0000: fine for a CGA, Hercules, MDA or Tandy type. A VGA or EGA type needs it to start in DOSBox-X.'
}
if ($Test) {
    $a, $b = $Test.Split('-')
    $r = Ctl @('mem-test', "0x$a", "0x$b")
    if (-not $DryRun -and $r.Exit -ne 0) { $bad++ }
}
$r = Ctl @('state')
if ($DryRun) { Write-Host '(dry run: nothing was run)'; exit 0 }
if ($r.Text -match 'slowest [^)]*\), slow (\d+)' -and [int]$Matches[1] -gt 0) { $bad++; Log 'A card access was slow: shut down and power off at the wall for 30 s.' }
elseif ($r.Exit -ne 0) { $bad++; Log "The driver is not clean after the run (state exit $($r.Exit))." }
Log "logs: $runDir"
if ($bad) { Log 'RESULT: FAIL'; exit 1 }
Log 'RESULT: DONE'
exit 0
