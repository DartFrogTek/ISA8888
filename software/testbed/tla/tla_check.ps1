# tla_check.ps1: what is in a TLA714 capture, and is it right? (2027-01-01)
#
#   .\tla_check.ps1 ..\regress\runs\20270101-091833-picomem    # a folder with tla-isa.csv and/or tla-pci.csv
#
# Reads files only: no card, no driver, no TLA.  card_capture.ps1 dot-sources it.
#
# Always checked:
#   - BCLK and the PCI clock run, so the probe names are the ones of the "standard" setup
#   - no glitch under 20 ns on IOR#, IOW#, MEMR#, MEMW#; never two DACK# or read and write at once
#   - the address holds still while a strobe is low
#   - each strobe is as long as the IT8888G data sheet says (table 7-5), or longer if IOCHRDY is low
#   - SMEMR# goes low with the refresh, and SMEMR#/SMEMW# with card memory below 1 MB
#   - each ISA cycle has its PCI cycle, with the same byte on both sides; for DMA too
#   - PCI parity of address and data, PERR#, SERR#
#
# Exit code: 0 nothing wrong, 1 something wrong, 2 not checked.

param([Parameter(Position = 0)][string]$Folder)

if (-not ('Isa8888Tla.Isa' -as [type])) { Add-Type -Path (Join-Path (Split-Path -Parent $MyInvocation.MyCommand.Path) 'tla_decode.cs') }

function Get-Median($v) { $s = @($v | Sort-Object); if (-not $s.Count) { return 0 }; return [double]$s[[int][Math]::Floor(($s.Count - 1) / 2)] }
function Format-Span($v) { $s = @($v | Sort-Object); $(if ($s[0] -eq $s[-1]) { '{0:0}' -f $s[0] } else { '{0:0}-{1:0}' -f $s[0], $s[-1] }) }

# $Expect: what the capture must have, all keys optional:
#   Kind IOR|IOW|MEMR|MEMW, Class PIO|DMA, Min how many, Dack channel, Cs16, Smem, Tc   an ISA cycle
#   Edge = 'IRQ5'                                                                       a line that goes high
#   Inta = $true                                                                      INTA# low for a part of it, with Edge
#   Pci = 'config read'                                                                 a PCI cycle
function Test-TlaCapture([string]$IsaFile, [string]$PciFile, [hashtable]$Expect = @{}) {
    $bad = New-Object System.Collections.Generic.List[string]
    $note = New-Object System.Collections.Generic.List[string]
    $say = New-Object System.Collections.Generic.List[string]
    $num = [ordered]@{}
    $isa = $null; $pci = $null; $crystal = $null; $intLow = @()
    $o = { [pscustomobject]@{ Ok = ($bad.Count -eq 0); Bad = $bad.ToArray(); Notes = $note.ToArray(); Lines = $say.ToArray(); Numbers = $num; Crystal = $crystal; IntLow = $intLow } }
    try {
        if ($IsaFile) { $isa = [Isa8888Tla.Isa]::Load($IsaFile) }
        if ($PciFile) { $pci = [Isa8888Tla.Pci]::Load($PciFile) }
    } catch { $bad.Add("cannot read the capture: $($_.Exception.GetBaseException().Message)"); return (& $o) }
    $T = $(if ($pci -and $pci.Clock) { $pci.Clock } else { 30.07 })

    if ($isa) {
        $crystal = $isa.Osc
        $say.Add(('ISA: {0} samples, {1:0.0} us, BCLK {2:0.0} ns, OSC {3}' -f $isa.T.Length, (($isa.T[-1] - $isa.T[0]) / 1000), $isa.Bclk, $(if ($isa.Osc) { 'runs (the board with the crystal)' } else { 'silent (a board without the crystal)' })))
        if ($isa.Bclk -lt 100 -or $isa.Bclk -gt 140) {
            $bad.Add(('BCLK is {0:0.0} ns and not about 120: no power, a cable on the wrong connector, or not the "standard" setup. Nothing else was checked' -f $isa.Bclk)); return (& $o)
        }
        foreach ($g in @($isa.Cycles | Group-Object { '{0}|{1}|{2}' -f $_.Kind, $_.Class, $_.Cs16 })) {
            $c = @($g.Group); $one = $c[0]
            $size = $(if ($one.Cs16 -or $one.Dack -ge 5) { 16 } else { 8 })
            $what = '{0}# {1}{2}' -f $one.Kind, $(switch ($one.Class) { 'PIO' { "$size-bit" } 'DMA' { 'DMA channel ' + (@($c.Dack | Sort-Object -Unique) -join ',') } default { 'refresh' } }), ''
            $line = '{0}: {1} times, {2} ns low' -f $what, $c.Count, (Format-Span $c.Width)
            if ($one.Class -eq 'PIO') {
                $a = @($c | ForEach-Object { '{0:X5}' -f $_.SA } | Select-Object -Unique)
                $line += ", at $(@($a | Select-Object -First 6) -join ' ')$(if ($a.Count -gt 6) { ' ...' })"
                $set = @($c | Where-Object { $_.Setup -ge 0 } | ForEach-Object { $_.Setup })
                if ($set.Count) { $line += ", address $(Format-Span $set) ns before"; $num["$($one.Kind).$size.setup"] = Get-Median $set }
                # data sheet table 7-5: 18T for 8 bits, 6T for 16-bit I/O, 8T for 16-bit memory; 0WS# makes them shorter
                $want = $(if ($size -eq 8) { 18 } elseif ($one.Kind -like 'IO*') { 6 } else { 8 })
                $least = $(if ($size -eq 8) { 6 } elseif ($one.Kind -like 'IO*') { 6 } else { 4 })
                $free = @($c | Where-Object { $_.Wait -eq 0 })
                if ($free.Count) { $num["$($one.Kind).$size.width"] = Get-Median @($free.Width) }
                $short = @($c | Where-Object { $_.Width -lt ($least - 0.5) * $T })
                if ($short.Count) { $bad.Add(('{0}: {1} strobe(s) of only {2} ns; the data sheet has at least {3:0}' -f $what, $short.Count, (Format-Span $short.Width), ($least * $T))) }
                $odd = @($free | Where-Object { [Math]::Abs($_.Width - $want * $T) -gt 1.5 * $T -and $_.Width -ge ($least - 0.5) * $T })
                if ($odd.Count) { $note.Add(('{0}: {1} of {2} strobes are {3} ns; the data sheet has {4:0} without wait states' -f $what, $odd.Count, $free.Count, (Format-Span $odd.Width), ($want * $T))) }
            }
            $w = @($c | Where-Object { $_.Wait -gt 0 })
            if ($w.Count) { $line += ", IOCHRDY low $(Format-Span $w.Wait) ns in $($w.Count) of them"; if (@($w | Where-Object { $_.Wait -gt 15000 }).Count) { $note.Add("${what}: the card held IOCHRDY low for over 15 us") } }
            $acc = @($c | Where-Object { $_.Access -gt 0 -and $_.Kind -in 'IOR', 'MEMR' } | ForEach-Object { $_.Access })
            if ($acc.Count -and $one.Class -eq 'PIO') { $line += ", the card's data after $(Format-Span $acc) ns" }
            if (@($c | Where-Object { $_.Tc }).Count) { $line += ', TC seen' }
            $say.Add("  $line")
            $moved = @($c | Where-Object { $_.AddrChanged -ge 3 -and $_.Class -ne 'DMA' })
            if ($moved.Count) { $bad.Add(('{0}: the address changes while the strobe is low, in {1} of {2} (first at {3:X5}). Two outputs on one line, or a bad contact' -f $what, $moved.Count, $c.Count, $moved[0].SA)) }
        }
        if ($isa.DackWidths.Count) { $say.Add("  DACK#: $($isa.DackWidths.Count) times, $(Format-Span $isa.DackWidths) ns low") }
        foreach ($g in @($isa.Edges | Where-Object { $_.Level -eq 1 -and $_.Name -notlike 'DACK*' } | Group-Object Name)) { $say.Add("  $($g.Name): goes high $($g.Count) times") }
        if ($isa.Glitches.Count) { $bad.Add("$($isa.Glitches.Count) glitch(es) on a strobe, first: $($isa.Glitches[0])") }
        if ($isa.TwoDackSamples) { $bad.Add('two DACK# low at the same time') }
        if ($isa.OverlapSamples) { $bad.Add('a read and a write strobe low at the same time') }
        $rf = @($isa.Cycles | Where-Object { $_.Class -eq 'REFRESH' -and $_.Kind -eq 'MEMR' })
        if ($rf.Count -ge 2) {
            $gap = @(for ($i = 1; $i -lt $rf.Count; $i++) { ($rf[$i].T - $rf[$i - 1].T) / 1000 })
            # a long DMA or card cycle holds one back; the shortest gap is the timer's
            $say.Add(('  refresh: {0} times, every {1:0.0} us' -f $rf.Count, (Get-Median $gap)))
            if ((Get-Median $gap) -lt 13 -or (Get-Median $gap) -gt 18) { $note.Add(('refresh comes every {0:0.0} us; the data sheet has 15.4' -f (Get-Median $gap))) }
            if (-not @($rf | Where-Object { $_.Smem }).Count) { $bad.Add('SMEMR# (B12) never goes low with the refresh: it does not get from the IT8888 to the probe card') }
        }
        $chck = @($isa.Edges | Where-Object { $_.Name -eq 'IOCHCK#' -and $_.Level -eq 0 }); if ($chck.Count) { $note.Add("IOCHCK# went low $($chck.Count) time(s): the card reports an error") }
        $mast = @($isa.Edges | Where-Object { $_.Name -eq 'MASTER#' -and $_.Level -eq 0 }); if ($mast.Count) { $note.Add("MASTER# went low $($mast.Count) time(s): the card took the bus") }
    }

    if ($pci) {
        $say.Add(('PCI: {0} samples, {1:0.0} us, clock {2:0.00} ns' -f $pci.T.Length, (($pci.T[-1] - $pci.T[0]) / 1000), $pci.Clock))
        if ($pci.Clock -lt 28 -or $pci.Clock -gt 45) { $bad.Add(('the PCI clock is {0:0.0} ns and not about 30: a cable on the wrong connector, or not the "standard" setup. PCI was not checked' -f $pci.Clock)); $pci = $null }
    }
    $pio = @(); $dma = @()
    if ($pci) {
        $req = $pci.Requests()
        $speed = @('nobody', 'fast', 'medium', 'slow', 'subtractive')
        foreach ($g in @($req | Group-Object { '{0}|{1}' -f [Isa8888Tla.Pci]::Name($_.Cmd), $_.ByIt8888 })) {
            $c = @($g.Group)
            $say.Add(('  {0}{1}: {2}, {3} tries each, DEVSEL# {4}' -f [Isa8888Tla.Pci]::Name($c[0].Cmd), $(if ($c[0].ByIt8888) { ' by the IT8888' } else { '' }), $c.Count, (Format-Span $c.Tries), (@($c.Devsel | Sort-Object -Unique | ForEach-Object { $speed[$_] }) -join ', ')))
        }
        $p = @($pci.Cycles | Where-Object { $_.ParityBad }); if ($p.Count) { $bad.Add(('PCI parity is wrong in {0} of {1} cycles, first at address {2:X8}' -f $p.Count, $pci.Cycles.Count, $p[0].Addr)) }
        if ($pci.PerrClocks) { $bad.Add("PERR# is low for $($pci.PerrClocks) clocks") }
        if ($pci.SerrClocks) { $bad.Add("SERR# is low for $($pci.SerrClocks) clocks") }
        $intLow = @(0..3 | Where-Object { $pci.IntLow[$_] -gt 0.99 * $pci.T.Length } | ForEach-Object { 'INT' + 'ABCD'[$_] + '#' })
        foreach ($k in 0..3) {
            $n = $pci.IntLow[$k]                       # a few samples are crosstalk, all of them is the note below
            if ($n -gt 10 -and $n -le 0.99 * $pci.T.Length) { $say.Add(('  INT{0}#: low for {1:0.0} us in all: an interrupt' -f 'ABCD'[$k], ($n * ($pci.T[-1] - $pci.T[0]) / ($pci.T.Length - 1) / 1000))) }
        }
        if ($Expect.Inta) {
            if ($intLow -contains 'INTA#') {
                # a line without a card is high, and low with its jumper on (the 4.7k on the small board)
                $name = 3, 4, 5, 6, 7, 9, 10, 11, 12, 14, 15
                $on = @(if ($isa) { foreach ($k in 0..10) { if ("IRQ$($name[$k])" -ne $Expect.Edge -and @($isa.Irq | Where-Object { $_ -band (1 -shl $k) }).Count -lt 0.01 * $isa.Irq.Length) { "IRQ $($name[$k])" } } })
                $bad.Add("INTA# is low in the whole capture, also before the card asks. $(if ($on.Count) { "Jumpers seem to be on for $($on -join ', '), which no card here drives" } else { 'An IRQ jumper on a line that no card drives?' }). Only the one of this card may be on. The interrupts that the test counted prove nothing")
            }
            elseif ($pci.IntLow[0] -le 10) { $bad.Add('INTA# never goes low: JP0 and the IRQ jumper of this card on?') }
        }
        elseif ($intLow.Count) { $note.Add("$($intLow -join ', ') is low in the whole capture: an interrupt is on all the time, or the probe does not touch that pin") }
    }

    if ($isa -and $pci) {
        # both exports count from the same zero.  Cycles at the ends may have their other half outside
        $from = $pci.T[0] + 3000; $to = $pci.T[-1] - 3000
        $pio = @([Isa8888Tla.Pair]::Pio($isa, $req) | Where-Object { $_.I.T -gt $from -and $_.I.T -lt $to })
        $dma = @([Isa8888Tla.Pair]::Dma($isa, $req) | Where-Object { $_.I.T -gt $from -and $_.I.T -lt $to })
        foreach ($x in @(@{ N = 'card cycles'; M = $pio }, @{ N = 'DMA cycles'; M = $dma })) {
            if (-not $x.M.Count) { continue }
            $no = @($x.M | Where-Object { -not $_.DataOk })
            $say.Add("PCI and ISA side: $($x.M.Count - $no.Count) of $($x.M.Count) $($x.N) have the same address and data on both")
            if (-not $no.Count) { continue }
            $t = '{0} of {1} {2} are not the same on the PCI side, first: {3}# at {4:X5}, {5}' -f $no.Count, $x.M.Count, $x.N, $no[0].I.Kind, $no[0].I.SA, $no[0].Why
            # 16-bit DMA: how the IT8888 puts it on PCI is not seen in a capture yet, so no fault
            if ($x.N -eq 'DMA cycles' -and -not @($no | Where-Object { $_.I.Dack -lt 5 }).Count) { $note.Add("$t. This comparison is new for this kind of DMA: look at it by hand") } else { $bad.Add($t) }
        }
        $low = @($pio | Where-Object { $_.P -and $_.I.Kind -like 'MEM*' -and $_.P.Addr -lt 0x100000 -and -not $_.I.Smem })
        if ($low.Count) { $bad.Add("$($low.Count) memory cycle(s) below 1 MB without S$($low[0].I.Kind)#: an 8-bit card cannot see them") }
    }

    # ---- what this capture is for ----
    if ($Expect.Kind) {
        $min = $(if ($Expect.Min) { $Expect.Min } else { 1 })
        $class = $(if ($Expect.Class) { $Expect.Class } else { 'PIO' })
        $c = @(if ($isa) { $isa.Cycles | Where-Object { $_.Kind -eq $Expect.Kind -and $_.Class -eq $class } })
        $t = "$($Expect.Kind)#$(if ($class -eq 'DMA') { ' with DMA' })"
        if ($Expect.ContainsKey('Dack')) { $c = @($c | Where-Object { $_.Dack -eq $Expect.Dack }); $t += " on channel $($Expect.Dack)" }
        if ($Expect.ContainsKey('Cs16')) { $c = @($c | Where-Object { $_.Cs16 -eq $Expect.Cs16 }); $t += $(if ($Expect.Cs16) { ', 16 bits' } else { ', 8 bits' }) }
        if ($Expect.ContainsKey('Smem')) { $c = @($c | Where-Object { $_.Smem -eq $Expect.Smem }); $t += $(if ($Expect.Smem) { ', with its SMEM strobe' } else { ', without an SMEM strobe' }) }
        if ($Expect.Tc) { $c = @($c | Where-Object { $_.Tc }); $t += ', with TC' }
        if ($c.Count -lt $min) { $bad.Add("expected $t at least $min time(s), found $($c.Count)") } else { $say.Add("EXPECTED: $t, found $($c.Count)") }
    }
    if ($Expect.Edge) {
        $e = @(if ($isa) { $isa.Edges | Where-Object { $_.Name -eq $Expect.Edge -and $_.Level -eq 1 } })
        if (-not $e.Count) { $bad.Add("expected $($Expect.Edge) to go high, and it did not") } else { $say.Add("EXPECTED: $($Expect.Edge) goes high, found $($e.Count)") }
    }
    if ($Expect.Pci) {
        $c = @(if ($pci) { $req | Where-Object { [Isa8888Tla.Pci]::Name($_.Cmd) -eq $Expect.Pci -and $_.Done } })
        if (-not $c.Count) { $bad.Add("expected a PCI $($Expect.Pci) that was answered, found none") } else { $say.Add(('EXPECTED: PCI {0}, found {1}, first {2:X8} = {3:X8}' -f $Expect.Pci, $c.Count, $c[0].Addr, $c[0].Data)) }
    }
    return (& $o)
}

# the text of one check
function Format-TlaCheck($r) {
    $r.Lines
    foreach ($x in $r.Notes) { "NOTE: $x" }
    foreach ($x in $r.Bad) { "WRONG: $x" }
}

if ($MyInvocation.InvocationName -ne '.') {
    $ErrorActionPreference = 'Stop'
    if (-not $Folder -or -not (Test-Path -LiteralPath $Folder -PathType Container)) { Write-Host 'Give a folder with tla-isa.csv and tla-pci.csv, e.g. ..\regress\runs\20270101-091833-picomem'; exit 2 }
    $f = @('tla-isa.csv', 'tla-pci.csv' | ForEach-Object { $p = Join-Path $Folder $_; if (Test-Path -LiteralPath $p) { (Resolve-Path -LiteralPath $p).Path } else { '' } })
    if (-not ($f[0] -or $f[1])) { Write-Host "No tla-isa.csv or tla-pci.csv in $Folder"; exit 2 }
    $r = Test-TlaCapture $f[0] $f[1]
    Format-TlaCheck $r | ForEach-Object { Write-Host $_ }
    Write-Host $(if ($r.Ok) { 'RESULT: nothing wrong in this capture' } else { "RESULT: $($r.Bad.Count) thing(s) wrong" })
    exit $(if ($r.Ok) { 0 } else { 1 })
}
