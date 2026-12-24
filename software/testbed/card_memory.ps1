# card_memory.ps1: what memory do the cards on an ISA8888 have? (2026-12-23)
#
# For cards with a BIOS or RAM: VGA cards, a PicoMEM.  Sets the ISA8888 up with
# ISA memory A0000-FFFFF open, looks for card BIOSes and RAM, and saves each
# BIOS found to a file.  Only reads, unless -Test names an area.
#
#   .\card_memory.ps1 -DryRun                   # print the steps, touch nothing
#   .\card_memory.ps1                           # look, save the BIOSes
#   .\card_memory.ps1 -Port 300                 # also open 8 ports at 300h, for DOSBox-X
#   .\card_memory.ps1 -PicoMem                  # also open the PicoMEM's ports: 2A0h-2AFh and its network card's 300h-31Fh
#   .\card_memory.ps1 -Vga                      # also open the VGA ports, for DOSBox-X with a VGA card
#   .\card_memory.ps1 -Test d2000-d3fff         # also test RAM there (it is put back as it was)
#
# Needs driver 0.5 and a boot after a full power-off: it does its own card
# setup.  A boot already set up by another script is refused, and this one's
# boot is refused by the others.  A second run in the same boot skips the setup.
# -Vga also checks that the card answers its ports 400h higher (87B0h for 3B0h);
# DOSBox-X needs that.
# Elevated, DOSBox-X closed.  Logs: regress\runs\<time>-memory\.
#
# Exit code: 0 done, 1 a test failed, 2 not run.

param(
    [string]$Slot = '',               # which ISA8888 when there are several
    [ValidatePattern('^([0-9a-fA-F]{1,3})?$')][string]$Port = '',
    [ValidatePattern('^([0-9a-fA-F]{5}-[0-9a-fA-F]{5})?$')][string]$Test = '',
    [switch]$Vga,
    [switch]$PicoMem,
    [switch]$DryRun
)
$ErrorActionPreference = 'Stop'
$here  = Split-Path -Parent $MyInvocation.MyCommand.Path
$vdma  = Join-Path $here '..\drivers\windows\win10-kmdf\it8888vdma'
$ctl   = Join-Path $vdma 'dist\Debug_x64\it8888ctl.exe'
. (Join-Path (Join-Path $vdma 'tests') 'card_pick.ps1')

function Quit([string]$why) { Write-Host $why; Write-Host 'NOT RUN'; exit 2 }
$window = ''
if ($Port) {
    $p = [Convert]::ToInt32($Port, 16)
    if ($p -lt 0x100 -or $p % 8) { Quit "-Port $Port`: a multiple of 8 from 100 on (hex)." }
    if ($p -ge 0x380) { Quit "-Port $Port`: ports from 380h on are where the IT8888 has its DMA registers." }
    $window = '0x{0:X4}' -f (0x8000 + $p)
}
# Ports 3B0-3DF + 8000h are where the IT8888 has its DMA registers, so the VGA
# ports go 400h higher, as the floppy controller's do.  46E8h and 102h (the
# VGA's enable ports) by their low 10 bits.
$windows = @()
if ($PicoMem) {
    if ($Vga -or $Port) { Quit '-PicoMem does not go together with -Vga or -Port.' }
    $windows = @(@('0x60', '0x82A0', '16'), @('0x64', '0x8300', '32'))
} elseif ($Vga) {
    if ($Port) { Quit '-Vga and -Port do not go together yet: both use the same IT8888 port window.' }
    $windows = @(@('0x5C', '0x87B0', '16'), @('0x60', '0x87C0', '32'), @('0x64', '0x86E8', '8'), @('0x68', '0x8500', '8'))
} elseif ($window) { $windows = @(, @('0x60', $window, '8')) }
$runDir = $null
$fresh = $true
if (-not $DryRun) {
    if (-not (Test-Path $ctl)) { Quit "MISSING: $ctl" }
    $ctl = (Resolve-Path $ctl).Path
    if (-not (Select-String -Path $ctl -SimpleMatch -Quiet 'mem-open')) { Quit "This it8888ctl.exe has no mem-open yet. Build and install driver 0.5 first (install_rebuild_it8888vdma_signed.ps1), then a full power-off." }
    $me = New-Object Security.Principal.WindowsPrincipal([Security.Principal.WindowsIdentity]::GetCurrent())
    if (-not $me.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) { Quit 'Run this in an elevated PowerShell (Run as administrator).' }
    if (Get-Process dosbox-x, it8888ctl -ErrorAction SilentlyContinue) { Quit 'Close DOSBox-X and it8888ctl first.' }
    $isa = Select-IsaCard $ctl $Slot; if (-not $isa.Ok) { Quit $isa.Why }
    $no = Protect-IsaCard $ctl $isa; if ($no) { Quit $no }
    # power-on identity and the once-per-boot marker, as in one_card.ps1
    $ev = Get-WinEvent -FilterHashtable @{LogName='System'; ProviderName='Microsoft-Windows-Kernel-Boot'; Id=27} -MaxEvents 1 -ErrorAction SilentlyContinue
    if ($ev) { $boot = $ev.TimeCreated.ToString('o'); $bootType = [int]$ev.Properties[0].Value }
    else { $boot = (Get-CimInstance Win32_OperatingSystem).LastBootUpTime.ToString('o'); $bootType = -1 }
    if ($bootType -gt 0) { Quit 'This power-on was a Windows Fast Startup resume. Run  shutdown /s /t 0 , switch off at the wall for 30 s, and boot.' }
    $what = Get-IsaMark $isa $boot
    $mark = "memory$(if ($PicoMem) { '+picomem' } elseif ($Vga) { '+vga' } elseif ($window) { "+$($Port.ToLower())" })"
    if ($what -and $what -notlike 'memory*') { Quit "This boot was already set up for '$what'. One card setup per boot: shut down, power off at the wall for 30 s, boot, then run this first." }
    if ($what -and $windows.Count -and $what -ne $mark) { Quit "This boot was set up as '$what', without $(if ($PicoMem) { 'the PicoMEM ports' } elseif ($Vga) { 'the VGA ports' } else { "port $Port" }). Shut down, power off at the wall for 30 s, boot, then run this again." }
    $fresh = -not $what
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
    if ($a[0] -ne 'alive') { Log 'Shut down and power off at the wall for 30 s before anything else.' }
    Log "logs: $runDir"; Log 'NOT RUN'; exit 2
}

Log "=== card memory$(if ($DryRun) { ' (DRY RUN)' }) $(Get-Date -Format 'yyyy-MM-dd HH:mm:ss') ==="
if (-not $DryRun -and $isa.Text) { Log $isa.Text }
if ($fresh) {
    $null = Step @('alive')
    $null = Step @('init')
    if (-not $DryRun) { Set-IsaMark $isa $boot $mark }          # at once: a second init in one boot froze the PC
    $null = Step @('bridge-open')
    $null = Step @('mem-open')                                  # before the first card access, like the I/O windows
    foreach ($w in $windows) { $null = Step (@('window') + $w) }
    $null = Ctl @('aspm', 'off')                                # as in the other setups: a failure here does not end the run
} else { Log 'Card setup already ran this boot, skipping it.' }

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
if ($Vga) {
    # Read the card's Miscellaneous Output register, then set and read back an
    # index register: a card that does not answer reads FF.
    function Test-VgaPorts {
        $m = Step @('in', '0x87CC', '1')
        $ok = $true
        foreach ($i in 2, 4) {
            $null = Step @('out', '0x87C4', '1', "$i")
            $r = Step @('in', '0x87C4', '1')
            if (-not $DryRun -and ($r.Text -notmatch '=0x([0-9a-fA-F]+)' -or ([Convert]::ToInt32($Matches[1], 16) -band 7) -ne $i -or $Matches[1] -eq 'ff')) { $ok = $false }
        }
        if ($DryRun) { return $true }
        return ($ok -and $m.Text -notmatch '=0xff\b')
    }
    # A CGA, Hercules, MDA, Tandy or EGA card: the cursor register of its 6845.
    function Test-CrtcPorts([int]$index) {
        $ok = $true
        foreach ($v in 0x15, 0x2A) {
            $null = Step @('out', ('0x{0:X4}' -f $index), '1', '0x0F')
            $null = Step @('out', ('0x{0:X4}' -f ($index + 1)), '1', "$v")
            $r = Step @('in', ('0x{0:X4}' -f ($index + 1)), '1')
            if (-not $DryRun -and ($r.Text -notmatch '=0x([0-9a-fA-F]+)' -or [Convert]::ToInt32($Matches[1], 16) -ne $v)) { $ok = $false }
        }
        return $ok
    }
    $answers = Test-VgaPorts
    if (-not $answers -and -not $DryRun) {
        if (Test-CrtcPorts 0x87D4) { $answers = 'color' } elseif (Test-CrtcPorts 0x87B4) { $answers = 'mono' }
    }
    if (-not $answers -or $DryRun) {
        Log "$(if ($DryRun) { 'only if it does not answer: ' })switch the card on, as a PC BIOS does (ports 46E8h, 102h and 3C3h), and look again"
        $null = Step @('out', '0x86E8', '1', '0x16')
        $null = Step @('out', '0x8502', '1', '1')
        $null = Step @('out', '0x86E8', '1', '0x0E')
        $null = Step @('out', '0x87C3', '1', '1')
        if (-not $DryRun) { $answers = Test-VgaPorts }
    }
    if (-not $DryRun) {
        if ($answers -is [string]) { Log "VIDEO PORTS: a $answers card with no VGA registers answers (CGA, Hercules, MDA, Tandy or EGA type). DOSBox-X can use it: dev_vga.ps1 -Type." }
        elseif ($answers) { Log 'VGA PORTS: the card answers at 87B0h-87DFh, so DOSBox-X can use it (card = vga).' }
        else {
            $bad++
            Log 'VGA PORTS: no answer at 87B0h-87DFh. The card decodes all 16 address bits, or it is still switched off, or it is no VGA card. DOSBox-X cannot use it this way.'
        }
        if ($answers -isnot [string] -and @($roms | Where-Object { $_.Groups[1].Value -eq 'C0000' }).Count -eq 0) { $bad++; Log 'No video BIOS at C0000: DOSBox-X needs it to start the card.' }
    }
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
