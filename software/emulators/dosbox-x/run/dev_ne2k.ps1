# dev_ne2k.ps1: run DOSBox-X with the real NE2000 (EN-2000PXA) through the
# ISA8888 bridge, card = ne2k (2026-12-14).
#
# The card setup runs first if no other card script did it in this boot.  This
# then starts DOSBox-X with hdd\ne2k.conf and drive C: =
# hdd\net.  If NE2000.COM (Crynwr packet driver) is there it is
# loaded at INT 60h, IRQ 3, 300h; with mTCP's DHCP.EXE and PING.EXE there too,
# -Ping runs DHCP then pings the default gateway.
#
#   cd <repo>\software\emulatorsdosbox-xrun
#   .\dev_ne2k.ps1                 # DOSBox-X, packet driver loaded, you type
#   .\dev_ne2k.ps1 -Ping           # + DHCP and a ping of the gateway
#   .\dev_ne2k.ps1 -Internet       # + DHCP, ping the gateway, ping 1.1.1.1 and google.com
#                                  #   (DNS), then TELNET to a BBS (default telehack.com)
#   .\dev_ne2k.ps1 -Internet -Telnet vert.synchro.net   # another telnet host
#
# The bridge polls the 8390 ISR every emulated ms; -PollUs 250 adds a poll every
# 250 us between them.  -HwIrq uses the card's real interrupt and does not poll:
# it needs the interrupt board on the ISA8888 and, once, `irq_try.ps1 -On` in
# drivers\windows\win10-kmdf\it8888vdma\tests.

param(
    [switch]$Ping,
    [switch]$Internet,         # -Ping, then pings out to the internet and a TELNET session (needs mTCP's TELNET.EXE)
    [string]$Telnet = "telehack.com",  # the host -Internet telnets to
    [int]$PollUs = 0,
    [switch]$HwIrq,            # the card's real interrupt (the interrupt board on the ISA8888), no polling
    [switch]$Trace,            # bridge trace file in hdd: every card access, IRQ, guest CS:IP each 100 ms
    [string]$Slot = "",        # which ISA8888 when there are several: number, root port (28.3) or adapter (asm1083, it8893)
    [string]$FloppySlot = "",  # also the real floppy as A:, on this other ISA8888 (e.g. asm1083)
    [switch]$NoDriver,
    [switch]$NoIdle,           # DOSBox-X "dos idle api=false": INT 2Fh AX=1680h no longer halts the CPU
    [switch]$MtcpLog,          # mTCP's own debug log: SET DEBUGGING=255, LOGFILE=C:\MTCP.LOG (hdd\net\MTCP.LOG)         # do not load NE2000.COM: you type it at the DOS prompt
    [switch]$DryRun
)
$ErrorActionPreference = "Stop"
$here   = Split-Path -Parent $MyInvocation.MyCommand.Path
. (Join-Path $here "..\..\..\drivers\windows\win10-kmdf\it8888vdma\tests\card_pick.ps1")
$dosbox = Join-Path $here "..\upstream\bin\x64\Release SDL2\dosbox-x.exe"
$t      = Join-Path $here "..\..\..\testbed\hdd"
$conf   = Join-Path $here "..\conf\ne2k.conf"
$net    = Join-Path $t "net"
$logf   = Join-Path $here ("ne2k-dosbox-{0}.log" -f (Get-Date -Format "yyyyMMdd-HHmmss"))

function Say([string]$s) {
    $line = "{0}  {1}" -f (Get-Date -Format "HH:mm:ss.fff"), $s
    Write-Host $line
    if (-not $DryRun) { Add-Content -Path $logf -Value $line -Encoding UTF8 }
}

Say "=== ISA8888 NE2000 in DOSBox-X$(if ($DryRun) { ' (DRY RUN)' }) ==="
foreach ($p in @($dosbox, $conf)) { if (-not (Test-Path $p)) { Say "MISSING: $p"; exit 1 } }
if (-not $DryRun -and (Get-Process dosbox-x, it8888ctl, it8888ctl_dev -ErrorAction SilentlyContinue)) {
    Say "Close DOSBox-X and it8888ctl first (the driver allows one user at a time)."; exit 1
}
$ctl = Join-Path $here "..\..\..\drivers\windows\win10-kmdf\it8888vdma\dist\Debug_x64\it8888ctl.exe"
$isa = $(if ($DryRun) { New-IsaCard } else { Select-IsaCard $ctl $Slot })
if (-not $isa.Ok) { Say $isa.Why; exit 1 }
if ($isa.Text) { Say $isa.Text }
$no = Protect-IsaCard $ctl $isa
if ($no) { Say $no; exit 1 }

if ($HwIrq -and -not $DryRun) {
    Say "the card's real interrupt (it8888ctl irq, no card access):"
    $no = Enable-IsaIrq $ctl $isa { param($s) Say $s }
    if ($no) { Say $no; exit 1 }
}

# the card setup, once per boot
$bootEv = Get-WinEvent -FilterHashtable @{LogName='System'; ProviderName='Microsoft-Windows-Kernel-Boot'; Id=27} -MaxEvents 1 -ErrorAction SilentlyContinue
if ($bootEv) { $boot = $bootEv.TimeCreated.ToString("o") } else { $boot = (Get-CimInstance Win32_OperatingSystem).LastBootUpTime.ToString("o") }
$u = Use-IsaSetup $ctl $isa $boot @("ne2k-300") { param($s) Say $s } -DryRun:$DryRun
if (-not $u.Ok) { Say $u.Why; exit 1 }

$haveDrv  = Test-Path (Join-Path $net "NE2000.COM")
$haveDhcp = Test-Path (Join-Path $net "DHCP.EXE")
$havePing = Test-Path (Join-Path $net "PING.EXE")
$haveTelnet = Test-Path (Join-Path $net "TELNET.EXE")
if ($Internet) { $Ping = [switch]$true }
Say ("drive C: = $net  (NE2000.COM {0}, DHCP.EXE {1}, PING.EXE {2})" -f $(if ($haveDrv) {'yes'} else {'MISSING'}), $(if ($haveDhcp) {'yes'} else {'no'}), $(if ($havePing) {'yes'} else {'no'}))

$dlog = Join-Path $t ("ne2k-dosbox-{0}.log" -f (Get-Date -Format "yyyyMMdd-HHmmss"))
$dbArgs = @("-conf", $conf, "-set", "log logfile=$dlog")
if ($FloppySlot -and -not $DryRun) {     # the real floppy as A: on the other ISA8888
    $fl = Select-IsaFloppy $ctl $FloppySlot $isa $boot
    if (-not $fl.Ok) { Say $fl.Why; exit 1 }
    Say $fl.Text
    $dbArgs += $fl.Args
}
if ($NoIdle) { $dbArgs += @("-set", "dos dos idle api=false"); Say "-NoIdle: INT 2Fh AX=1680h (release time slice) does not halt the CPU" }
if ($PollUs -gt 0) { $dbArgs += @("-set", "isa8888 ne2k irq poll us=$PollUs") }
if ($HwIrq) { $dbArgs += @("-set", "isa8888 hardware irq=true"); Say "-HwIrq: the NE2000's real interrupt, no polling" }
$tracef = Join-Path $t ("trace-ne2k-{0}.txt" -f (Get-Date -Format "yyyyMMdd-HHmmss"))
if ($Trace) { $dbArgs += @("-set", "isa8888 trace file=$tracef", "-set", "isa8888 trace io=true"); Say "trace: $tracef (every card access, IRQ, and the guest CS:IP every 100 ms)" }
# mTCP's config file.  DHCP.EXE rewrites it, and a power-off just after that can leave it as zero bytes.
$mcfg = Join-Path $net "MTCP.CFG"
if (-not $DryRun -and -not ((Test-Path $mcfg) -and (Select-String -Path $mcfg -Pattern '^\s*PACKETINT\s' -Quiet))) {
    [IO.File]::WriteAllText($mcfg, "PACKETINT 0x60`r`nHOSTNAME DOSBOX`r`n")
    Say "MTCP.CFG had no PACKETINT line (missing or damaged): wrote a new one."
}
$dbArgs += @("-c", "SET MTCPCFG=C:\MTCP.CFG")
if ($MtcpLog) {
    $ml = Join-Path $net "MTCP.LOG"; if (Test-Path $ml) { Remove-Item $ml }
    $dbArgs += @("-c", "SET DEBUGGING=255", "-c", "SET LOGFILE=C:\MTCP.LOG"); Say "mTCP debug log: $ml"
}
if ($haveDrv -and -not $NoDriver) { $dbArgs += @("-c", "NE2000 0x60 3 0x300") }
elseif ($NoDriver) { Say "-NoDriver: at the C:\> prompt type   NE2000 0x60 3 0x300" }
else { Say "No NE2000.COM in $net : DOSBox-X starts without a packet driver. Put the Crynwr NE2000.COM there to load it." }
if ($Ping -and $NoDriver) { Say "-Ping needs the driver loaded: leave out -NoDriver."; exit 1 }
if ($Ping) {
    if (-not ($haveDrv -and $haveDhcp -and $havePing)) { Say "-Ping needs NE2000.COM, DHCP.EXE and PING.EXE in $net."; exit 1 }
    $gw = (Get-NetRoute -DestinationPrefix 0.0.0.0/0 -ErrorAction SilentlyContinue | Sort-Object RouteMetric | Select-Object -First 1).NextHop
    $dbArgs += @("-c", "DHCP")
    # the second one: 1024 bytes each (the most mTCP's PING takes), five 256-byte buffers of the card each, round its whole receive ring
    if ($gw) { $dbArgs += @("-c", "PING $gw", "-c", "PING -count 10 -size 1024 $gw") }
    if ($Internet) {
        $dbArgs += @("-c", "PING -count 4 1.1.1.1", "-c", "PING -count 4 google.com")
        if ($haveTelnet) { $dbArgs += @("-c", "TELNET $Telnet"); Say "-Internet: DHCP, pings, then TELNET $Telnet (leave the BBS, or Alt-X in mTCP TELNET, to get back to C:\>)" }
        else { Say "-Internet: no TELNET.EXE in $net, so only the pings run. Copy mTCP's TELNET.EXE there for the BBS." }
    }
}
$quoted = $dbArgs | ForEach-Object { if ($_ -match '[\s=]') { "`"$_`"" } else { $_ } }
Say "> dosbox-x $($quoted -join ' ')"
if ($DryRun) { Write-Host "(dry run: DOSBox-X not started)"; exit 0 }
$p = Start-Process -FilePath $dosbox -ArgumentList $quoted -WorkingDirectory $t -PassThru
$p.WaitForExit()
Say "DOSBox-X exited (code $($p.ExitCode))."
if ($HwIrq -and (Test-Path $dlog) -and -not (Select-String -Path $dlog -Pattern "hardware irq: the card's real interrupt" -SimpleMatch -Quiet)) {
    Say "-HwIrq: the real interrupt was NOT used in this run (see the 'hardware irq' line below, or rebuild with build.ps1)."
}
if (Test-Path $dlog) {
    Say "ISA8888 lines from the DOSBox-X log ($dlog):"
    Get-Content $dlog | Where-Object { $_ -match 'ISA8888' } | ForEach-Object { Say "  $_" }
}
Say "Paste this output."
