# card_pick.ps1 (2026-12-23): which ISA8888 a script works on, and the
# once-per-boot setup marker of that card.  Dot-sourced by the setup and run
# scripts; it does nothing by itself.  No card or bus access.
#
#   . .\card_pick.ps1
#   $isa = Select-IsaCard $ctl "it8893"     # "" = the only card there is
#   if (-not $isa.Ok) { $isa.Why; exit 1 }
#
# -Slot of the scripts takes what it8888ctl's card= takes: the number from
# `it8888ctl cards`, the root port (28.3 or 0:28.3) or the PCIe adapter
# (asm1083, it8893).  The picked card goes into $env:IT8888_CARD, which
# it8888ctl and DOSBox-X started from the script read.  With several cards and
# none named, nothing is picked: the script stops and lists them.  The variable
# stays set in that PowerShell window: later scripts there ask again, but an
# it8888ctl typed there without card= goes to the card picked last.
#
# Markers in %TEMP%: isa8888-setup-boot-<root port>.txt, one per card, and with
# one card also isa8888-setup-boot.txt as before.  Each holds
# "<boot time> <what> [<root port>]".

function New-IsaCard { [pscustomobject]@{ Ok = $true; Why = ""; Count = 1; Number = 1; Slot = ""; Bridge = ""; Bus = -1; Dev = 0; Fn = 0; Base = 0x8000; Text = "" } }

function Select-IsaCard([string]$Ctl, [string]$Slot = "") {
    $ErrorActionPreference = "Continue"      # Windows PowerShell 5.1: stderr of a native program is no error here
    $one = New-IsaCard
    # set by hand or by the script that started this one: yes; left over from an earlier script in this window: no
    if (-not $Slot -and $env:ISA8888_PICKED_IN -ne "$PID") { $Slot = "$env:IT8888_CARD" }
    $cards = @()
    if ((Test-Path $Ctl) -and (Select-String -Path $Ctl -SimpleMatch -Quiet "IT8888_CARD")) {
        foreach ($l in @(& $Ctl cards 2>&1 | ForEach-Object { "$_" })) {
            if ($l -match '^card (\d+) slot (\S+) bridge (\S+) at (\d+):(\d+)\.(\d+) ports ([0-9A-F]{4})-') {
                $c = New-IsaCard
                $c.Number = [int]$Matches[1]
                if ($Matches[2] -ne "-") { $c.Slot = $Matches[2] }
                if ($Matches[3] -ne "-") { $c.Bridge = $Matches[3] }
                $c.Bus = [int]$Matches[4]; $c.Dev = [int]$Matches[5]; $c.Fn = [int]$Matches[6]
                $c.Base = [Convert]::ToInt32($Matches[7], 16)
                $c.Text = $l
                $cards += $c
            }
        }
    }
    if ($cards.Count -eq 0) {
        # an older tool or driver (one card only), or the driver can't be opened: the caller's own checks say which
        if ($Slot) { $one.Ok = $false; $one.Why = "Card '$Slot': the it8888vdma driver or it8888ctl.exe can't list the cards. Run this elevated, with both built and installed from the current source (install_rebuild_it8888vdma_signed.ps1)." }
        return $one
    }
    $hit = $cards
    if ($Slot) {
        $s = $Slot.ToLower() -replace '^asm1085$', 'asm1083' -replace '^it8892$', '1283:8892'
        $hit = @($cards | Where-Object { $s -eq "$($_.Number)" -or $s -eq $_.Slot -or ($_.Slot -and $s -eq ($_.Slot -replace '^\d+:', '')) -or $s -eq $_.Bridge })
    }
    if ($hit.Count -ne 1) {
        $one.Ok = $false
        $one.Why = $(if (-not $Slot) { "This PC has $($cards.Count) ISA8888 cards: say which with -Slot (its number, root port or adapter, e.g. -Slot it8893)." }
                     elseif ($hit.Count) { "-Slot $Slot names $($hit.Count) cards: use the number or the root port." }
                     else { "No ISA8888 card '$Slot'." }) + "`r`n" + (($cards | ForEach-Object { "  $($_.Text)" }) -join "`r`n")
        return $one
    }
    $c = $hit[0]
    $c.Count = $cards.Count
    $env:IT8888_CARD = $(if ($c.Slot) { $c.Slot } else { "$($c.Number)" })
    $env:ISA8888_PICKED_IN = "$PID"
    return $c
}

function Get-IsaCardKey($Card) { if ($Card.Slot) { $Card.Slot -replace ':', '-' } elseif ($Card.Count -gt 1) { "card$($Card.Number)" } else { "" } }
function Get-IsaMarkFile($Card) {
    $k = Get-IsaCardKey $Card
    Join-Path $env:TEMP $(if ($k) { "isa8888-setup-boot-$k.txt" } else { "isa8888-setup-boot.txt" })
}

# What this card was set up for in the boot $Boot: "all-ports" (it8888ctl setup; "all" by an older one), "failed",
# or from the scripts before 2026-12-24 "gus", "sb", "fdc", "ne2k-300", ...; "" = no setup yet.
function Get-IsaMark($Card, [string]$Boot) {
    $k = Get-IsaCardKey $Card
    foreach ($f in @((Get-IsaMarkFile $Card), (Join-Path $env:TEMP "isa8888-setup-boot.txt"))) {
        if (-not (Test-Path $f)) { continue }
        $w = @("$(Get-Content $f -Raw)".Trim() -split '\s+')
        if ($w[0] -ne $Boot) { continue }
        if ($w.Count -gt 2 -and $k -and $w[2] -notin $k, "-") { continue }      # another card's
        return $(if ($w.Count -gt 1) { $w[1] } else { "gus" })          # no word: an old GUS marker
    }
    return ""
}
function Set-IsaMark($Card, [string]$Boot, [string]$What, [string]$More = "") {
    $k = Get-IsaCardKey $Card
    if ($More -and -not $k) { $k = "-" }
    $line = "$Boot $What $k $More".Trim()
    $line | Set-Content (Get-IsaMarkFile $Card)
    if ($Card.Count -le 1) { $line | Set-Content (Join-Path $env:TEMP "isa8888-setup-boot.txt") }
}

function Remove-IsaMark($Card) {
    foreach ($f in @((Get-IsaMarkFile $Card), $(if ($Card.Count -le 1) { Join-Path $env:TEMP "isa8888-setup-boot.txt" }))) {
        if ($f -and (Test-Path $f)) { Remove-Item $f -Force }
    }
}

# The real floppy as A: next to another card in one DOSBox-X (-FloppySlot of the
# dev_ scripts): the ISA8888 with the floppy controller, checked, and what
# DOSBox-X needs to be told.  $Main is the card from Select-IsaCard; it stays
# the one in $env:IT8888_CARD.  .Args are DOSBox-X arguments.  -Share: the two
# may be on one ISA8888 (a backplane; PicoGUS in GUS mode only); .Shared says so.
# The floppy's ISA8888 gets its card setup here if it had none in this boot.
function Select-IsaFloppy([string]$Ctl, [string]$FloppySlot, $Main, [string]$Boot, [switch]$Share) {
    $r = [pscustomobject]@{ Ok = $false; Why = ""; Text = ""; Card = $null; Shared = $false; Args = @() }
    $keep = $env:IT8888_CARD, $env:ISA8888_PICKED_IN
    $f = Select-IsaCard $Ctl $FloppySlot
    $env:IT8888_CARD, $env:ISA8888_PICKED_IN = $keep
    if (-not $f.Ok) { $r.Why = "-FloppySlot: $($f.Why)"; return $r }
    $r.Shared = ($f.Number -eq $Main.Number)
    if ($r.Shared -and -not $Share) { $r.Why = "-FloppySlot $FloppySlot is the ISA8888 this script already uses for its own card: the floppy controller needs the other one."; return $r }
    $no = Protect-IsaCard $Ctl $f
    if ($no) { $r.Why = $no; return $r }
    $fs = $(if ($f.Slot) { $f.Slot } else { "$($f.Number)" })
    $env:IT8888_CARD = $fs
    $u = Use-IsaSetup $Ctl $f $Boot @("fdc")
    $env:IT8888_CARD, $env:ISA8888_PICKED_IN = $keep
    if (-not $u.Ok) { $r.Why = "-FloppySlot: $($u.Why)"; return $r }
    $r.Ok = $true; $r.Card = $f; $r.Text = "floppy A: $(if ($r.Shared) { 'on the same ISA8888' } else { $f.Text })"
    $r.Args = @("-set", "isa8888 slot=$(if ($Main.Slot) { $Main.Slot } else { $Main.Number })",
                "-set", "isa8888 floppy=true", "-set", "isa8888 fdc slot=$fs", "-set", "isa8888 fdc automount=true")
    return $r
}

# Is -FloppySlot the ISA8888 of $Main?  No bus access.
function Test-IsaSameCard([string]$Ctl, [string]$FloppySlot, $Main) {
    $keep = $env:IT8888_CARD, $env:ISA8888_PICKED_IN
    $f = Select-IsaCard $Ctl $FloppySlot
    $env:IT8888_CARD, $env:ISA8888_PICKED_IN = $keep
    return ($f.Ok -and $f.Number -eq $Main.Number)
}

# Both cards on one ISA8888 need DMA channels 1 and 2; the card setup allows them, so
# ask after it.  Returns why not, "" = allowed.  Driver state only, no bus cycle.
function Test-IsaBothChannels([string]$Ctl, $Card) {
    $ErrorActionPreference = "Continue"
    $which = $(if ($Card.Slot) { $Card.Slot } else { "$($Card.Number)" })
    $t = (@(& $Ctl "card=$which" state 2>&1 | ForEach-Object { "$_" }) -join "`n")
    if ($t -notmatch 'channel allow mask ([0-9A-Fa-f]{2})') { return "Could not read the driver's DMA channel mask (it8888ctl card=$which state)." }
    if (([Convert]::ToInt32($Matches[1], 16) -band 6) -ne 6) { return "DMA channels 1 and 2 are not both allowed (mask $($Matches[1])). Run  $Ctl card=$which setup  and look at its CHANNELS line." }
    return ""
}

# The card's Windows device (the first IT8888 if the driver could not say where the card is).
function Get-IsaPnpDevice($Card) {
    $all = @(Get-PnpDevice -PresentOnly -ErrorAction SilentlyContinue | Where-Object { $_.InstanceId -match 'VEN_1283&DEV_8888' })
    if ($all.Count -gt 1 -and $Card.Bus -ge 0) {
        $addr = $Card.Dev * 65536 + $Card.Fn
        foreach ($d in $all) {
            $b = (Get-PnpDeviceProperty -InstanceId $d.InstanceId -KeyName DEVPKEY_Device_BusNumber -ErrorAction SilentlyContinue).Data
            $a = (Get-PnpDeviceProperty -InstanceId $d.InstanceId -KeyName DEVPKEY_Device_Address -ErrorAction SilentlyContinue).Data
            if ($null -ne $b -and $b -eq $Card.Bus -and $a -eq $addr) { return $d }
        }
        return $null
    }
    return $all | Select-Object -First 1
}

# Behind an ASM1083 a card access that takes 20 ms or more has timed out: the
# ASM1083 is dead from then on and the next access freezes the PC (2026-12-17,
# and again 2026-12-23 when a test was started a second time).  So the driver is
# told to stop all card access at the first one.  Returns why the card must not
# be touched now, "" = go on.  Driver state only, no bus cycle.
function Protect-IsaCard([string]$Ctl, $Card) {
    $ErrorActionPreference = "Continue"
    if ($Card.Bridge -ne "asm1083") { return "" }
    $which = $(if ($Card.Slot) { $Card.Slot } else { "$($Card.Number)" })
    $t = (@(& $Ctl "card=$which" safety slow=latch 2>&1 | ForEach-Object { "$_" }) -join "`n")
    $slow = $(if ($t -match 'slowest [^)]*\), slow (\d+)') { [int]$Matches[1] } else { 0 })
    if ($slow -gt 0) { return "The driver has seen $slow card access(es) that timed out since it started (last lines of: it8888ctl card=$which state). Behind the ASM1083 the next access can freeze the PC. Nothing was sent. Run software\testbed\recover.ps1 (it puts the PC to sleep once), or shut down, power off at the wall for 30 s, boot, then run this again." }
    return ""
}

# Can the card be used after this kind of start?  $BootType: Kernel-Boot event 27,
# 0 = a full boot, 1 = Fast Startup, 2 = back from hibernation.  After the last two
# only once recover.ps1 has worked; the driver knows (0.6).  "" = yes, else why
# not.  Driver state only, no bus cycle.
function Test-IsaResume([string]$Ctl, $Card, [int]$BootType) {
    $ErrorActionPreference = "Continue"
    if ($BootType -le 0) { return "" }
    $which = $(if ($Card.Slot) { $Card.Slot } else { "$($Card.Number)" })
    $t = (@(& $Ctl "card=$which" state 2>&1 | ForEach-Object { "$_" }) -join "`n")
    if ($t -match 'power lost YES') { return "Windows came back from hibernation or a Fast Startup, and the card setup went with the power. Run software\testbed\recover.ps1 first." }
    if ($t -match 'power lost no \([1-9]' -and $t -match 'recoveries that worked [1-9]') { return "" }
    return "This start was a Windows Fast Startup or a return from hibernation, and the driver did not see the power go. Run  shutdown /s /t 0 , switch off at the wall for 30 s, and boot."
}

# ---- one card setup per boot, for every card (2026-12-24) ----
# `it8888ctl setup` opens the ports of all cards the project knows, ISA memory and
# the DMA buffer, and says which cards answer.  Every script that needs a card
# calls Use-IsaSetup: the first one in a boot runs it, the others find it done.
# Mark "all-ports".  "all" is the same without the PicoGUS control port 1D0h: the setup of
# an it8888ctl from before 2026-12-26, or `setup scsi`.  "all-disks" is `setup disks`: SCSI, IDE and the
# PicoGUS's control port, without 280h-2FFh (PicoMEM, PicoGFX) and a video card's switch 46E8h.
# "all-low" is `setup low`: the ports of "all-ports", and card memory below 1 MB (8-bit cards).  The fitted cards are its fourth word ("fitted=fdc,gus,ne2k").

# Is a DMA channel off that a card of this boot's setup needs?  $State: it8888ctl's
# state lines.  The setup allows them, but the driver forgets that when it restarts
# (a reinstall) and goes back to its saved channels.
function Test-IsaChannelGap([string[]]$State, $Fitted) {
    if ($null -eq $Fitted -or ($State -join "`n") -notmatch 'channel allow mask ([0-9A-Fa-f]{2})') { return $false }
    $m = [Convert]::ToInt32($Matches[1], 16)
    return (($Fitted -contains "fdc" -and -not ($m -band 4)) -or (($Fitted -contains "gus" -or $Fitted -contains "sb") -and -not ($m -band 10)))
}

# Did the setup $What open the ports of $Need (fdc, gus, sb, ne2k-<base>, video,
# picomem, memory, pgus)?  The other names are the setups before 2026-12-24.
function Test-IsaMark([string]$What, [string]$Need) {
    if ($What -in "all-ports", "all-low") { return $true }
    if ($What -eq "all") { return ($Need -ne "pgus") }
    if ($What -eq "all-disks") { return ($Need -notin "picomem", "picogfx") }
    $has = @(switch -Wildcard ($What) {
        "fdc"            { "fdc" }
        "fdc+gus"        { "fdc", "gus" }
        "fdc+gus+net"    { "fdc", "gus", "ne2k-300" }
        "fdc+gus+net+vga" { "fdc", "gus", "ne2k-300", "video", "memory" }
        "gus"            { "gus" }
        "sb"             { "sb" }
        "ne2k-*"         { $What }
        "pgus-mode"      { "pgus" }
        "memory"         { "memory" }
        "memory+vga"     { "memory", "video" }
        "memory+picomem" { "memory", "picomem", "ne2k-300" }
    })
    return ($has -contains $Need)
}
# The cards that answered at this boot's setup; $null = not known.
function Get-IsaFitted($Card, [string]$Boot) {
    $f = Get-IsaMarkFile $Card
    if (-not (Test-Path $f)) { return $null }
    $w = @("$(Get-Content $f -Raw)".Trim() -split '\s+')
    if ($w.Count -lt 4 -or $w[0] -ne $Boot -or $w[3] -notlike "fitted=*") { return $null }
    return , @(($w[3] -replace '^fitted=', '') -split ',' | Where-Object { $_ })
}
$IsaCardNames = @{ fdc = "a floppy controller"; gus = "a PicoGUS in GUS mode (or a Gravis Ultrasound)"; sb = "a Sound Blaster (or a PicoGUS in that mode)"
                   ne2k = "an NE2000"; video = "a video card"; picomem = "a PicoMEM"; picogfx = "a PicoGFX" }

# Runs the setup if this boot had none, and checks that the ports of every card
# in $Need are open and the card answers.  The setup also allows the DMA channels of the
# cards that answer; if one of those is off later in the boot, it runs again, which only
# lists the cards and allows the channels.  $Say gets each line for the log.  $Dir: where
# it8888ctl puts its logs.  .Ok, .Why (what to tell the user), .Fresh (it ran now),
# .Fitted (cards that answer, $null = not known).  $PicoGus ("gus" or "sb"): when only the
# other one answers, a PicoGUS is switched to this mode (software\testbed\picogus_mode.ps1,
# about 10 s: it resets every card on this ISA8888 and sets them up again).
function Use-IsaSetup([string]$Ctl, $Card, [string]$Boot, [string[]]$Need = @(), [scriptblock]$Say = { param($s) Write-Host $s }, [string]$Dir = $env:TEMP, [switch]$DryRun, [ValidateSet("", "gus", "sb")][string]$PicoGus = "", [switch]$Scsi, [switch]$Disks, [switch]$Low) {
    $ErrorActionPreference = "Continue"
    $r = [pscustomobject]@{ Ok = $false; Why = ""; Fresh = $false; Fitted = $null }
    # -Scsi: port 779h in place of the PicoGUS's control port and IDE.  -Disks: in place of 280h-2FFh
    # -Low: card memory below 1 MB, for 8-bit cards; ports as without it
    $words = @("setup") + @(if ($Disks) { "disks" } elseif ($Scsi) { "scsi" } elseif ($Low) { "low" })
    if ($DryRun) { $null = & $Say "> it8888ctl $words     (only if it did not run in this boot yet)"; $r.Ok = $true; $r.Fresh = $true; return $r }
    $off = "Shut down, power off at the wall for 30 s, boot, then run this again."
    $which = $(if ($Card.Slot) { $Card.Slot } else { "$($Card.Number)" })
    # after sleep the boot is the same, but the card setup is gone: the driver knows (0.6)
    $state = @(& $Ctl "card=$which" state 2>&1 | ForEach-Object { "$_" })
    $st = ($state -match '^POWER LOST: ') | Select-Object -Last 1
    if ($st) { $r.Why = "$st." -replace '^POWER LOST: the', 'The'; return $r }
    $what = Get-IsaMark $Card $Boot
    if ($what -in "failed", "started") { $r.Why = "The card setup failed earlier in this boot. $off"; return $r }
    if ($Low -and $what -and $what -ne "all-low") { $r.Why = "This boot was set up without `low`, and the memory of an 8-bit card needs it. $off"; return $r }
    $again = ($what -like "all*" -and (Test-IsaChannelGap $state (Get-IsaFitted $Card $Boot)) -and (Select-String -Path $Ctl -SimpleMatch -Quiet "CHANNELS: "))
    if (-not $what -or $again) {
        if (-not (Select-String -Path $Ctl -SimpleMatch -Quiet "setup [plan] [pgus]")) { $r.Why = "This it8888ctl.exe has no 'setup' command yet: build and install the current driver and tools (install_rebuild_it8888vdma_signed.ps1), then a full power-off."; return $r }
        $r.Fresh = -not $again
        if ($Disks -and -not (Select-String -Path $Ctl -SimpleMatch -Quiet "SETUP KIND: ")) { $r.Why = "This it8888ctl.exe is too old for 'setup disks': build it again (docs\isa8888\testbed.md). Nothing was sent."; return $r }
        if ($Low -and -not $again) {
            if (-not (Select-String -Path $Ctl -SimpleMatch -Quiet "MEMORY: low, ")) { $r.Why = "This it8888ctl.exe is too old for 'setup low': build and install the current driver and tool (docs\isa8888\testbed.md). Nothing was sent."; return $r }
            Push-Location $Dir          # does this PC pass any of it to its slots?  Writes nothing
            try { $d = @(& (Resolve-Path $Ctl).Path "card=$which" mem-open low dry 2>&1 | ForEach-Object { "$_" }); $code = $LASTEXITCODE } finally { Pop-Location }
            if ($code -ne 0) { $d | ForEach-Object { $null = & $Say "    $_" }; $r.Why = "'setup low' is not possible here, see the lines above. Nothing was sent to the cards."; return $r }
        }
        if ($Need -contains "pgus" -and -not (Select-String -Path $Ctl -SimpleMatch -Quiet "PICOGUS PORT: ")) { $r.Why = "This it8888ctl.exe is too old: its setup does not open the PicoGUS's control port. Rebuild the tool (docs\isa8888\testbed.md, 'PicoGUS: GUS or Sound Blaster'). Nothing was sent."; return $r }
        $null = & $Say "> it8888ctl card=$which $words     ($(if ($again) { 'again, for a DMA channel that is off' } else { 'once per boot, for every card' }))"
        Set-IsaMark $Card $Boot "started"
        $exe = (Resolve-Path $Ctl).Path
        $t = New-Object System.Collections.Generic.List[string]
        Push-Location $Dir
        try {
            & $exe "card=$which" @words 2>&1 | ForEach-Object {
                $s = $(if ($_ -is [System.Management.Automation.ErrorRecord]) { $_.Exception.Message } else { "$_" })
                $t.Add($s); $null = & $Say "    $s"
            }
            $code = $LASTEXITCODE
        } finally { Pop-Location }
        $end = "$(@($t | Where-Object { $_ -match '^SETUP: ' }) | Select-Object -Last 1)" -replace '^SETUP: ', ''
        if ($code -eq 0 -and $end -match '^(DONE|ALREADY)') {
            $fit = "$(@($t | Where-Object { $_ -match '^FITTED:' }) | Select-Object -Last 1)" -replace '^FITTED:\s*', '' -replace '^none$', ''
            $what = $(if ($t -match '^SETUP KIND: disks') { "all-disks" } elseif ($t -match '^PICOGUS PORT: [0-9A-F]{4}$') { $(if ($t -match '^MEMORY: low, ') { "all-low" } else { "all-ports" }) } else { "all" })
            Set-IsaMark $Card $Boot $what ("fitted=" + (($fit -split '\s+' | Where-Object { $_ }) -join ','))
        } elseif ($code -in 1, 2, 4, 7) {        # nothing was written: the next run may try again
            Remove-IsaMark $Card
            $r.Why = "The card setup did not run: $(if ($end) { $end } else { "exit $code, see the lines above" })."
            return $r
        } else {
            Set-IsaMark $Card $Boot "failed"
            $r.Why = "The card setup failed: $(if ($end) { $end } else { "exit $code" }). $off"
            return $r
        }
    }
    $r.Fitted = Get-IsaFitted $Card $Boot
    $other = $(if ($PicoGus -eq "gus") { "sb" } else { "gus" })
    $is = $(if ($r.Fitted -contains $other) { "$($IsaCardNames[$other])" } else { "" })
    if ($PicoGus -and $null -ne $r.Fitted -and -not $is -and $r.Fitted -notcontains $PicoGus -and (Test-IsaMark $what "pgus") -and (Select-String -Path $Ctl -SimpleMatch -Quiet "pgus-set [joy")) {
        # neither: a PicoGUS in one of its other modes says so at its control port
        $is = "$(@(& $Ctl "card=$which" pgus-set 2>&1 | ForEach-Object { "$_" } | Where-Object { $_ -match '^PicoGUS: picogus' }) | Select-Object -First 1)" -replace '^PicoGUS: .*, (.*) mode$', 'a PicoGUS in $1 mode'
    }
    if ($PicoGus -and $null -ne $r.Fitted -and $is -and $r.Fitted -notcontains $PicoGus) {
        $null = & $Say "The sound card is $is, and this needs $($IsaCardNames[$PicoGus]): switching the PicoGUS, about 10 s"
        & (Join-Path $PSScriptRoot "..\..\..\..\..\testbed\picogus_mode.ps1") $PicoGus -Slot $(if ($Card.Slot -or $Card.Count -gt 1) { $which } else { '' }) | Out-Null
        if ($LASTEXITCODE -ne 0) { $r.Why = "The PicoGUS was not switched: see the lines above."; return $r }
        $null = & $Say "The PicoGUS is switched"
        $what = Get-IsaMark $Card $Boot
        $r.Fresh = $true
        $r.Fitted = Get-IsaFitted $Card $Boot
    }
    foreach ($n in $Need) {
        if (-not (Test-IsaMark $what $n)) { $r.Why = "This boot was set up for '$what', without the ports for: $n. One card setup per boot: $($off.Substring(0,1).ToLower())$($off.Substring(1))"; return $r }
        $k = $n -replace '^ne2k-300$', 'ne2k'
        if ($IsaCardNames.ContainsKey($k) -and $null -ne $r.Fitted -and $r.Fitted -notcontains $k) {
            $r.Why = "$($IsaCardNames[$k]) does not answer. Cards that did at this boot's setup: $(if ($r.Fitted.Count) { $r.Fitted -join ', ' } else { 'none' })."
            $r.Why = $r.Why.Substring(0,1).ToUpper() + $r.Why.Substring(1)
            return $r
        }
    }
    $r.Ok = $true
    return $r
}

# -HwIrq: has Windows given the driver the slot's interrupt?  After a restart of
# the PC it has not (both restarts tried, 2026-12-25): the driver asks, but Windows
# leaves the small second device ROOT\IT8888IRQ unstarted, with no problem code.
# `irq on` restarts that device, and then it works.  No card access.  "" = given, else why not.
function Enable-IsaIrq([string]$Ctl, $Card, [scriptblock]$Say = { param($s) Write-Host $s }) {
    $ErrorActionPreference = "Continue"
    $which = $(if ($Card.Slot) { $Card.Slot } else { "$($Card.Number)" })
    $t = @(& $Ctl "card=$which" irq 2>&1 | ForEach-Object { "$_" })
    $t | ForEach-Object { & $Say "  $_" }
    if ($t -match '^IRQ: GIVEN') { return "" }
    # why not: Windows's own word on the second device, before `irq on` restarts it
    foreach ($d in @(Get-PnpDevice -Class System -ErrorAction SilentlyContinue | Where-Object { $_.HardwareID -contains 'ROOT\IT8888IRQ' })) {
        $p = @(Get-PnpDeviceProperty -InstanceId $d.InstanceId -KeyName DEVPKEY_Device_ProblemStatus, DEVPKEY_Device_LastArrivalDate -ErrorAction SilentlyContinue)
        $ps = ($p | Where-Object { $_.KeyName -like '*ProblemStatus' }).Data
        $la = ($p | Where-Object { $_.KeyName -like '*LastArrivalDate' }).Data
        $k = Get-ItemProperty "HKLM:\SYSTEM\CurrentControlSet\Enum\$($d.InstanceId)\Device Parameters" -ErrorAction SilentlyContinue
        & $Say ("  Windows on {0}: {1}, problem {2}, problem status {3}, arrived {4}, InterruptState {5}, number {6}" -f $d.InstanceId, $d.Status, $d.Problem,
            $(if ($null -ne $ps) { '{0:X8}' -f $ps } else { 'none' }), $la, $k.InterruptState, $k.InterruptNumber)
    }
    $me = New-Object Security.Principal.WindowsPrincipal([Security.Principal.WindowsIdentity]::GetCurrent())
    if (-not $me.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
        return "Windows has not given the driver its interrupt. Run this from an administrator PowerShell, which asks for it again, or leave out -HwIrq. Not started."
    }
    & $Say "No interrupt yet: asking Windows for it"
    $t = @(& $Ctl "card=$which" irq on 2>&1 | ForEach-Object { "$_" })
    $t | ForEach-Object { & $Say "  $_" }
    if ($t -match '^IRQ: GIVEN') { return "" }
    return "Windows did not give the driver its interrupt (above). Not started. Without -HwIrq the cards are polled and work as before."
}
