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

# What this card was set up for in the boot $Boot: "gus", "sb", "fdc",
# "ne2k-300", "pgus-mode"; "" = no setup yet.
function Get-IsaMark($Card, [string]$Boot) {
    $k = Get-IsaCardKey $Card
    foreach ($f in @((Get-IsaMarkFile $Card), (Join-Path $env:TEMP "isa8888-setup-boot.txt"))) {
        if (-not (Test-Path $f)) { continue }
        $w = @("$(Get-Content $f -Raw)".Trim() -split '\s+')
        if ($w[0] -ne $Boot) { continue }
        if ($w.Count -gt 2 -and $k -and $w[2] -ne $k) { continue }      # another card's
        return $(if ($w.Count -gt 1) { $w[1] } else { "gus" })          # no word: an old GUS marker
    }
    return ""
}
function Set-IsaMark($Card, [string]$Boot, [string]$What) {
    $line = "$Boot $What $(Get-IsaCardKey $Card)".Trim()
    $line | Set-Content (Get-IsaMarkFile $Card)
    if ($Card.Count -le 1) { $line | Set-Content (Join-Path $env:TEMP "isa8888-setup-boot.txt") }
}

# The real floppy as A: next to another card in one DOSBox-X (-FloppySlot of the
# dev_ scripts): the ISA8888 with the floppy controller, checked, and what
# DOSBox-X needs to be told.  $Main is the card from Select-IsaCard; it stays
# the one in $env:IT8888_CARD.  .Args are DOSBox-X arguments.  -Share: the two
# may be on one ISA8888 (a backplane; PicoGUS in GUS mode only), set up for both
# this boot (marker "fdc+gus", or "fdc+gus+net" with an NE2000
# there too); .Shared says so.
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
    $what = Get-IsaMark $f $Boot
    if ($r.Shared -and $what -notlike "fdc+gus*") {
        $r.Why = "This boot's card setup has no window for the floppy controller next to the PicoGUS$(if ($what) { " (it was set up for '$what')" }). One card setup per boot: shut down, power off at the wall for 30 s, boot, then run this again."
        return $r
    }
    if (-not $r.Shared -and $what -ne "fdc" -and $what -notlike "fdc+gus*") {
        $r.Why = "The floppy's ISA8888 is not set up this boot. Run this first (once per boot):`r`n  $PSScriptRoot\dev_fdc_readid.ps1 -Slot $fs"
        return $r
    }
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

# Both cards on one ISA8888 need DMA channels 1 and 2.  Returns why not, "" =
# allowed.  Driver state only, no bus cycle.
function Test-IsaBothChannels([string]$Ctl, $Card) {
    $ErrorActionPreference = "Continue"
    $which = $(if ($Card.Slot) { $Card.Slot } else { "$($Card.Number)" })
    $t = (@(& $Ctl "card=$which" state 2>&1 | ForEach-Object { "$_" }) -join "`n")
    if ($t -notmatch 'channel allow mask ([0-9A-Fa-f]{2})') { return "Could not read the driver's DMA channel mask (it8888ctl card=$which state)." }
    if (([Convert]::ToInt32($Matches[1], 16) -band 6) -ne 6) { return "DMA channels 1 and 2 are not both allowed (mask $($Matches[1])). Run  $Ctl card=$which channels 1,2 save  and then this again." }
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
    if ($slow -gt 0) { return "The driver has seen $slow card access(es) that timed out since it started (last lines of: it8888ctl card=$which state). Behind the ASM1083 the next access can freeze the PC. Nothing was sent. Shut down, power off at the wall for 30 s, boot, then run this again." }
    return ""
}
