# card_sets.ps1: which cards go together behind one or two ISA8888s (2026-12-30).
#
# A set is a small file in sets\: which cards are behind which ISA8888.  What each card
# has on the bus (ports, IRQ, DMA, memory) is in sets\cards.cfg.  This works out where
# every card goes, or which ones collide, and says so before anything is sent to a card.
#
#   .\card_sets.ps1                          # every set: does it fit?  Touches no card
#   .\card_sets.ps1 two-boards-all           # one set in detail: ports, IRQ, DMA of each card
#   .\card_sets.ps1 -Cards floppy,picogus,scsi       # cards of your choice, on one ISA8888
#   .\regress.ps1 -Set now -Disk dos33       # test the cards of a set (or this script with -Run)
#
# Cards that come first win: a later card's part (its MIDI port, say) stays off if an earlier
# one has the port.  A card with ? may be missing.  scsi@340 puts it there and nowhere else.
#
# Exit code: 0 as the set expects, 1 not (or a test failed), 2 bad options, or not run.

param(
    [Parameter(Position = 0)][string]$Set = '',
    [string[]]$Cards = @(),
    [switch]$Run,                     # test it on the cards (regress.ps1 -Set does this)
    [string]$Slot = '',               # with one ISA8888 in the set: which one, in place of its slot = line
    [string]$Disk = '',
    [switch]$NoImage,
    [switch]$Accept,
    [switch]$Tla,                     # as in regress.ps1: capture each run with the TLA714
    [int]$TlaSamples = 65536,
    [switch]$DryRun
)
$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$dir  = Join-Path $here 'sets'
function Quit([string]$why) { Write-Host $why; Write-Host 'NOT RUN'; exit 2 }

# ---- the files ----
# "[section]" and "key = value"; ; or # begins a comment line.  Order is kept; '' = before the first section.
function Read-Cfg([string]$path) {
    $all = [ordered]@{ '' = [ordered]@{} }
    $at = ''; $n = 0
    foreach ($l in @(Get-Content $path)) {
        $n++
        $l = "$l".Trim()
        if (-not $l -or $l[0] -eq ';' -or $l[0] -eq '#') { continue }
        if ($l -match '^\[\s*([\w-]+)\s*\]$') { $at = $Matches[1].ToLower(); if (-not $all.Contains($at)) { $all[$at] = [ordered]@{} }; continue }
        if ($l -notmatch '^([\w.-]+)\s*=\s*(.*)$') { Quit "$(Split-Path -Leaf $path) line ${n}: not understood: $l" }
        $all[$at][$Matches[1].ToLower()] = $Matches[2].Trim()
    }
    return $all
}
function New-Res { [pscustomobject]@{ Io = @(); Irq = @(); Dma = @(); Mem = @(); Needs = @() } }
function Get-Ranges([string]$s) {
    @($s -split '[\s,]+' | Where-Object { $_ } | ForEach-Object {
        $p = @($_ -split '-')
        $a = [Convert]::ToInt32($p[0], 16)
        $b = $(if ($p.Count -gt 1) { [Convert]::ToInt32($p[1], 16) } else { $a })
        [pscustomobject]@{ A = $a; B = $b }
    })
}
function Add-Res($r, [string]$word, [string]$v) {
    switch ($word) {
        'io'    { $r.Io += @(Get-Ranges $v) }
        'mem'   { $r.Mem += @(Get-Ranges $v) }
        'irq'   { $r.Irq += @($v -split '[\s,]+' | Where-Object { $_ } | ForEach-Object { [int]$_ }) }
        'dma'   { $r.Dma += @($v -split '[\s,]+' | Where-Object { $_ } | ForEach-Object { [int]$_ }) }
        'needs' { $r.Needs += @($v -split '[\s,]+' | Where-Object { $_ }) }
        default { Quit "cards.cfg: '$word' is not io, irq, dma, mem or needs" }
    }
}
function Get-Res([string]$text) {          # "io 280-29F, irq 5"
    $r = New-Res
    foreach ($x in @($text -split ',')) {
        $w = @($x.Trim() -split '\s+', 2)
        if ($w.Count -lt 2) { Quit "cards.cfg: '$text' is not understood" }
        Add-Res $r $w[0].ToLower() $w[1]
    }
    return $r
}
function Get-CardTable {
    $t = @{}
    $f = Read-Cfg (Join-Path $dir 'cards.cfg')
    foreach ($k in $f.Keys) {
        if (-not $k) { continue }
        $c = [pscustomobject]@{ Id = $k; Name = $k; Answers = ''; Status = ''; Note = ''; Writes = $false; Fixed = (New-Res); Picks = [ordered]@{}; Parts = [ordered]@{} }
        foreach ($n in $f[$k].Keys) {
            $v = $f[$k][$n]
            if ($n -eq 'name') { $c.Name = $v }
            elseif ($n -eq 'answers') { $c.Answers = $v }
            elseif ($n -eq 'status') { $c.Status = $v }
            elseif ($n -eq 'note') { $c.Note = $v }
            elseif ($n -eq 'writes') { $c.Writes = ($v -eq 'yes') }
            elseif ($n -like 'pick.*') { $c.Picks[$n.Substring(5)] = Get-Res $v }
            elseif ($n -like 'part.*') { $c.Parts[$n.Substring(5)] = Get-Res $v }
            else { Add-Res $c.Fixed $n $v }
        }
        $t[$k] = $c
    }
    return $t
}
# "floppy picogus modem? scsi@340"
function Get-Items([string]$text) {
    @($text -split '[\s,]+' | Where-Object { $_ } | ForEach-Object {
        if ($_ -notmatch '^([\w-]+)(@([\w]+))?(\?)?$') { Quit "'$_' is not a card: a name from cards.cfg, @pick, ?" }
        $id = $Matches[1].ToLower(); $pick = "$($Matches[3])".ToLower(); $may = [bool]$Matches[4]
        if (-not $table.ContainsKey($id)) { Quit "'$id' is not in cards.cfg. It has: $(($table.Keys | Sort-Object) -join ', ')" }
        if ($pick -and -not $table[$id].Picks.Contains($pick)) { Quit "${id}@${pick}: it can be at $(@($table[$id].Picks.Keys) -join ', ')" }
        [pscustomobject]@{ Card = $table[$id]; Pick = $pick; May = $may }
    })
}

# ---- does it fit? ----
# The IT8888 has six port windows and seven uses for them, so a boot is set up in one of three ways
# (core\include\isa8888\setup.h), and "low" is the first of them with card memory below 1 MB.  Why not: '' = the setup $kind opens all of $r.
function Get-Closed([string]$kind, $r, [string]$id) {
    foreach ($n in $r.Needs) {
        if ($n -eq 'pgus' -and $kind -eq 'scsi') { return 'port 1D0h is closed' }
        if ($n -eq 'sleep' -and $kind -in 'normal', 'low') { return 'port 779h is closed' }
        if ($n -eq 'low' -and $kind -ne 'low') { return 'its memory needs setup low' }
    }
    foreach ($x in $r.Io) {
        if ($x.B -ge 0x1C0 -and $x.A -le 0x1FF -and $kind -eq 'scsi') { return 'ports 1C0h-1FFh are closed' }
        if ($x.B -ge 0x280 -and $x.A -le 0x2FF -and $kind -notin 'normal', 'low' -and -not ($kind -eq 'scsi' -and $id -eq 'scsi')) { return 'ports 280h-2FFh are closed' }
    }
    return ''
}
function Get-Clash($a, $b) {                # what both have, '' = nothing
    foreach ($x in $a.Io) { foreach ($y in $b.Io) { if ($x.A -le $y.B -and $y.A -le $x.B) { return ('port {0:X}h' -f [Math]::Max($x.A, $y.A)) } } }
    foreach ($x in $a.Mem) { foreach ($y in $b.Mem) { if ($x.A -le $y.B -and $y.A -le $x.B) { return ('memory {0:X5}h' -f [Math]::Max($x.A, $y.A)) } } }
    foreach ($x in $a.Dma) { if ($b.Dma -contains $x) { return "DMA $x" } }
    foreach ($x in $a.Irq) { if ($b.Irq -contains $x) { return "IRQ $x" } }
    return ''
}
# the first of $placed that has something of $r
function Find-Clash($placed, $r) {
    foreach ($q in $placed) { $w = Get-Clash $q.Res $r; if ($w) { return "$w is taken: $($q.Name)" } }
    return ''
}
# Every way to give the cards their ports in this kind of setup; the first that works.
# $why: gets the reason why not, of the last card it came to.  Returns the placed pieces, $null = none.
function Find-Place([string]$kind, $items, [int]$i, $placed, $why) {
    if ($i -ge $items.Count) { return , $placed }
    $c = $items[$i].Card
    $no = Get-Closed $kind $c.Fixed $c.Id
    if (-not $no) { $no = Find-Clash $placed $c.Fixed }
    if ($no) { if ($i -ge $why.At) { $why.At = $i; $why.Text = $no }; return $null }
    $mine = @($placed) + [pscustomobject]@{ Id = $c.Id; Name = $c.Name; Part = ''; Pick = ''; Res = $c.Fixed }
    if (-not $c.Picks.Count) { return Find-Place $kind $items ($i + 1) $mine $why }
    $last = @()
    foreach ($p in $c.Picks.Keys) {
        if ($items[$i].Pick -and $items[$i].Pick -ne $p) { continue }
        $r = $c.Picks[$p]
        $no = Get-Closed $kind $r $c.Id
        if (-not $no) { $no = Find-Clash $placed $r }
        if ($no) { $last += "$p`: $no"; continue }
        $got = Find-Place $kind $items ($i + 1) (@($mine) + [pscustomobject]@{ Id = $c.Id; Name = $c.Name; Part = ''; Pick = $p; Res = $r }) $why
        if ($null -ne $got) { return , $got }
        $last = @()
    }
    if ($last.Count -and $i -ge $why.At) { $why.At = $i; $why.Text = $last -join '; ' }
    return $null
}
function Resolve-Board($items, [string[]]$kinds = @('normal', 'low', 'scsi', 'disks')) {
    $keep = @(); $out = @()
    foreach ($it in $items) {                # a card that fits nowhere next to the ones before it is left out
        $try = @($keep) + $it
        $ok = $false; $why = @()
        foreach ($k in $kinds) {
            $w = @{ Text = ''; At = -1 }
            if ($null -ne (Find-Place $k $try 0 @() $w)) { $ok = $true; break }
            $why += [pscustomobject]@{ Kind = $k; Text = $w.Text }
        }
        if ($ok) { $keep = $try; continue }
        # a real clash says more than a closed port
        $best = @($why | Where-Object { $_.Text -like '*is taken*' }) + $why | Select-Object -First 1
        $out += [pscustomobject]@{ Item = $it; Why = $best.Text }
    }
    $best = $null
    foreach ($k in $kinds) {
        $w = @{ Text = ''; At = -1 }
        $got = Find-Place $k $keep 0 @() $w
        if ($null -eq $got) { continue }
        $got = @($got); $off = @()
        foreach ($it in $keep) {
            foreach ($n in $it.Card.Parts.Keys) {
                $r = $it.Card.Parts[$n]
                $no = Get-Closed $k $r $it.Card.Id
                if (-not $no) { $no = Find-Clash $got $r }
                if ($no) { $off += [pscustomobject]@{ Id = $it.Card.Id; Name = $it.Card.Name; Part = $n; Why = $no } }
                else { $got += [pscustomobject]@{ Id = $it.Card.Id; Name = $it.Card.Name; Part = $n; Pick = ''; Res = $r } }
            }
        }
        # a card left out for a collision still has its wake-up port open, or the refusal would prove nothing
        $bad = $off.Count + 100 * @($out | Where-Object { @($_.Item.Card.Fixed.Needs | Where-Object { $_ -eq 'sleep' }).Count -and $k -in 'normal', 'low' }).Count
        if ($null -eq $best -or $bad -lt $best.Bad) { $best = [pscustomobject]@{ Kind = $k; Placed = $got; Off = $off; Bad = $bad } }
    }
    return [pscustomobject]@{ Kind = $(if ($best) { $best.Kind } else { $kinds[0] }); Placed = @($(if ($best) { $best.Placed })); Off = @($(if ($best) { $best.Off })); Keep = $keep; Out = $out }
}

# ---- in words ----
function Format-Ranges($l, [string]$f) { @($l | ForEach-Object { $(if ($_.A -eq $_.B) { $f -f $_.A } else { ($f -f $_.A) + '-' + ($f -f $_.B) }) }) -join ' ' }
$ways = @{ normal = 'setup'; low = 'setup low'; scsi = 'setup scsi'; disks = 'setup disks' }
function Show-Board([string]$title, $items, $b) {
    Write-Host ''
    Write-Host "$title     (it8888ctl $($ways[$b.Kind]))"
    Write-Host ('  {0,-14} {1,-44} {2,-6} {3,-4} {4}' -f 'card', 'ports', 'IRQ', 'DMA', 'memory')
    foreach ($it in $b.Keep) {
        $mine = @($b.Placed | Where-Object { $_.Id -eq $it.Card.Id })
        $r = New-Res
        foreach ($m in $mine) { foreach ($k in 'Io', 'Irq', 'Dma', 'Mem') { $r.$k += @($m.Res.$k) } }
        Write-Host ('  {0,-14} {1,-44} {2,-6} {3,-4} {4}' -f ($it.Card.Id + $(if ($it.May) { '?' })), (Format-Ranges $r.Io '{0:X}'), ($r.Irq -join ' '), ($r.Dma -join ' '), (Format-Ranges $r.Mem '{0:X5}')).TrimEnd()
    }
    foreach ($o in $b.Off) { Write-Host "  off: $($o.Part) of the $($o.Name): $($o.Why)" }
    foreach ($o in $b.Out) { Write-Host "  COLLISION: $($o.Item.Card.Name) $(if ($o.Item.Pick) { "at $($o.Item.Pick) " })does not fit: $($o.Why)" }
    foreach ($it in $items) { if ($it.Card.Note) { Write-Host "  before it goes in: $($it.Card.Name): $($it.Card.Note)" } }
    foreach ($it in $items) { if ($it.Card.Status -ne 'passed') { Write-Host "  note: $($it.Card.Name): $($it.Card.Status)" } }
}

$table = Get-CardTable
function Read-Set([string]$name) {
    if ($name -notmatch '^[\w-]+$' -or $name -eq 'cards' -or -not (Test-Path (Join-Path $dir "$name.cfg"))) {
        Quit "No set '$name' in $dir. There are: $((Get-ChildItem $dir -Filter *.cfg | ForEach-Object { $_.BaseName } | Where-Object { $_ -ne 'cards' }) -join ', ')"
    }
    $f = Read-Cfg (Join-Path $dir "$name.cfg")
    $s = [pscustomobject]@{ Id = $name; Name = $f['']['name']; Expect = "$($f['']['expect'])"; Boards = @() }
    if ($s.Expect -notin 'ok', 'collision') { Quit "$name.cfg: expect = ok or collision" }
    foreach ($k in $f.Keys) {
        if (-not $k) { continue }
        if ($k -notmatch '^board([12])$') { Quit "$name.cfg: [$k] is not board1 or board2" }
        $i = @(Get-Items "$($f[$k]['cards'])")
        if (-not $i.Count) { Quit "$name.cfg: [$k] has no cards" }
        $s.Boards += [pscustomobject]@{ Id = $k; Slot = "$($f[$k]['slot'])"; Items = $i; Tests = @("$($f[$k]['tests'])" -split '[\s,]+' | Where-Object { $_ }); Plan = $null }
    }
    if (-not $s.Boards.Count) { Quit "$name.cfg has no [board1]" }
    return $s
}
function Test-Set($s) { $bad = @($s.Boards | Where-Object { $_.Plan.Out.Count }).Count; return (($bad -gt 0) -eq ($s.Expect -eq 'collision')) }

if ($Cards.Count) {
    if ($Set -or $Run) { Quit '-Cards only looks. To test cards, write a set file.' }
    $i = @(Get-Items ($Cards -join ' '))
    $b = Resolve-Board $i
    Show-Board 'one ISA8888' $i $b
    exit $(if ($b.Out.Count) { 1 } else { 0 })
}
if (-not $Set) {
    if ($Run) { Quit 'Which set? .\card_sets.ps1 lists them.' }
    $wrong = 0
    foreach ($f in @(Get-ChildItem $dir -Filter *.cfg | Where-Object { $_.BaseName -ne 'cards' } | Sort-Object Name)) {
        $s = Read-Set $f.BaseName
        foreach ($b in $s.Boards) { $b.Plan = Resolve-Board $b.Items }
        $ok = Test-Set $s
        if (-not $ok) { $wrong++ }
        $out = @($s.Boards | ForEach-Object { $_.Plan.Out }); $off = @($s.Boards | ForEach-Object { $_.Plan.Off })
        Write-Host ('{0,-20} {1,-10} {2}{3}' -f $s.Id, $(if ($out.Count) { 'collision' } else { 'fits' }), $s.Name, $(if ($ok) { '' } else { "     NOT as its file says (expect = $($s.Expect))" }))
        foreach ($o in $out) { Write-Host "$(' ' * 32)$($o.Item.Card.Id): $($o.Why)" }
        foreach ($o in $off) { Write-Host "$(' ' * 32)off: $($o.Part) of $($o.Id), $($o.Why)" }
    }
    exit $(if ($wrong) { 1 } else { 0 })
}

$s = Read-Set $Set
if (-not $Run) {
    Write-Host "$($s.Id): $($s.Name)"
    foreach ($b in $s.Boards) { $b.Plan = Resolve-Board $b.Items; Show-Board "$($b.Id)$(if ($b.Slot) { ", slot $($b.Slot)" })" $b.Items $b.Plan }
    $ok = Test-Set $s
    Write-Host ''
    Write-Host $(if ($ok) { "OK: $(if ($s.Expect -eq 'ok') { 'they fit' } else { 'it collides, as it should' })" } else { "NOT as the file says (expect = $($s.Expect))" })
    exit $(if ($ok) { 0 } else { 1 })
}

# ---- run it: regress.ps1 once for each ISA8888 ----
$vdma = Join-Path $here '..\drivers\windows\win10-kmdf\it8888vdma'
$ctl  = Join-Path $vdma 'dist\Debug_x64\it8888ctl.exe'
. (Join-Path (Join-Path $vdma 'tests') 'card_pick.ps1')
if ($Slot -and $s.Boards.Count -gt 1) { Quit '-Slot is for a set with one ISA8888. This one names its slots in its file.' }
if ($Slot) { $s.Boards[0].Slot = $Slot }
$names = @{ floppy = 'fdc'; picogus = 'gus'; sb16 = 'sb'; 'sb16-ide' = 'sb'; 'sb16-ct2230' = 'sb'; ne2000 = 'ne2k'; modem = 'modem'; scsi = 'scsi'; serdavision = 'video'; picomem = 'picomem'; picogfx = 'picogfx'; 'multi-io' = 'io' }
$boot = ''
if (-not $DryRun) {
    if (-not (Test-Path $ctl)) { Quit "MISSING: $ctl" }
    $me = New-Object Security.Principal.WindowsPrincipal([Security.Principal.WindowsIdentity]::GetCurrent())
    if (-not $me.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) { Quit 'Run this in an elevated PowerShell (Run as administrator).' }
    if (Get-Process dosbox-x, it8888ctl -ErrorAction SilentlyContinue) { Quit 'Close DOSBox-X and it8888ctl first (the driver allows one user at a time).' }
    if (-not (Select-String -Path $ctl -SimpleMatch -Quiet 'SETUP KIND: ')) { Quit 'This it8888ctl.exe is too old for sets: build it again (docs\isa8888\testbed.md). Nothing was sent.' }
    $ev = Get-WinEvent -FilterHashtable @{LogName='System'; ProviderName='Microsoft-Windows-Kernel-Boot'; Id=27} -MaxEvents 1 -ErrorAction SilentlyContinue
    $boot = $(if ($ev) { $ev.TimeCreated.ToString('o') } else { (Get-CimInstance Win32_OperatingSystem).LastBootUpTime.ToString('o') })
}
Write-Host "=== set $($s.Id): $($s.Name)$(if ($DryRun) { ' (DRY RUN)' }) $(Get-Date -Format 'yyyy-MM-dd HH:mm:ss') ==="
$sum = @(); $taken = @(); $go = @()
foreach ($b in $s.Boards) {
    # every board is looked at before the first one is touched
    $kinds = @('normal', 'low', 'scsi', 'disks')
    $free = Resolve-Board $b.Items
    if ($free.Out.Count -and -not @($free.Out | Where-Object { $_.Item.Card.Id -eq 'scsi' -and $_.Item.Pick }).Count) {
        $b.Plan = $free                       # only the SCSI card is told its port by software, so only it can be tried
        Show-Board $b.Id $b.Items $b.Plan
        $sum += [pscustomobject]@{ Board = $b.Id; Ok = ($s.Expect -eq 'collision'); Text = 'a collision, found on paper: do not put these cards together. No card was touched' }
        continue
    }
    if (-not $DryRun) {
        $keepEnv = $env:IT8888_CARD, $env:ISA8888_PICKED_IN
        $env:IT8888_CARD = $null
        $isa = Select-IsaCard $ctl $b.Slot
        $env:IT8888_CARD, $env:ISA8888_PICKED_IN = $keepEnv
        if (-not $isa.Ok) { $sum += [pscustomobject]@{ Board = $b.Id; Ok = $false; Text = $isa.Why }; continue }
        if ($taken -contains $isa.Number) { $sum += [pscustomobject]@{ Board = $b.Id; Ok = $false; Text = "its slot '$($b.Slot)' is the ISA8888 of the other board" }; continue }
        $taken += $isa.Number
        $mark = Get-IsaMark $isa $boot
        if ($mark) { $kinds = @($(switch ($mark) { 'all' { 'scsi' } 'all-disks' { 'disks' } 'all-low' { 'low' } default { 'normal' } })) }
        if (-not $b.Slot -and $isa.Count -gt 1) { $b.Slot = "$($isa.Number)" }
    }
    $b.Plan = Resolve-Board $b.Items $kinds
    Show-Board "$($b.Id)$(if ($b.Slot) { ", slot $($b.Slot)" })" $b.Items $b.Plan
    if ($kinds.Count -eq 1) {
        # in a normal boot the SCSI card is asleep: its refusal would prove nothing
        if ($b.Plan.Out.Count -gt $free.Out.Count -or ($free.Out.Count -and $kinds[0] -in 'normal', 'low' -and $free.Kind -notin 'normal', 'low')) {
            $sum += [pscustomobject]@{ Board = $b.Id; Ok = $false; Text = "this boot was set up with 'it8888ctl $($ways[$kinds[0]])', and the set needs '$($ways[$free.Kind])': shut down, power off at the wall for 30 s, then run this first" }
            continue
        }
        if ($b.Plan.Off.Count -gt $free.Off.Count) { Write-Host "  note: more is off than needed, because this boot was set up with 'it8888ctl $($ways[$kinds[0]])'. A power-off first would change that" }
    }
    $go += $b
}
Write-Host ''
if ($sum.Count -eq 0 -and -not (Test-Set $s)) { Quit "The set does not come out as its file says (expect = $($s.Expect)). No card was touched." }
if ($sum.Count -and $s.Expect -eq 'ok' -and @($go | Where-Object { $_.Plan.Out.Count }).Count) { Quit 'Cards collide. No card was touched.' }
foreach ($b in $go) {
    $in = @($b.Plan.Keep | ForEach-Object { $names[$_.Card.Id] })
    $may = @($b.Plan.Keep | Where-Object { $_.May } | ForEach-Object { $names[$_.Card.Id] })
    $on = @($b.Plan.Placed | Where-Object { $_.Part } | ForEach-Object { "$($_.Id).$($_.Part)" })
    $list = @(); $words = @{ midi = 'midi'; ide = 'ide'; 'floppy+gus' = 'fdc+gus'; gus = 'gus'; 'picogus' = 'gus' }
    foreach ($k in $names.Keys) { $words[$k] = $names[$k] }
    if ($b.Tests.Count) {
        foreach ($t in $b.Tests) { if (-not $words.ContainsKey($t.ToLower())) { Quit "$($s.Id).cfg: no test '$t'. There are: $(($words.Keys | Sort-Object) -join ', ')" }; $list += $words[$t.ToLower()] }
    } else {
        $list = @($in | Where-Object { $_ -ne 'fdc' -and $_ -ne 'gus' })
        $list = @('fdc', 'gus' | Where-Object { $in -contains $_ }) + @(if ($in -contains 'fdc' -and $in -contains 'gus') { 'fdc+gus' }) + $list + 'midi', 'ide'
    }
    # what is off, or left out for a collision, is not tested
    $list = @($list | Where-Object {
        ($_ -eq 'midi' -and $on -contains 'picogus.midi') -or ($_ -eq 'ide' -and $on -contains 'sb16-ide.ide') -or
        ($_ -eq 'fdc+gus' -and $in -contains 'fdc' -and $in -contains 'gus') -or $in -contains $_ })
    $a = @('-Card', ($list -join ','), '-Setup', $b.Plan.Kind)
    if ($may.Count) { $a += '-Optional', ($may -join ',') }
    $at = @($b.Plan.Placed | Where-Object { $_.Id -eq 'scsi' -and $_.Pick }) | Select-Object -First 1
    if ($at) { $a += '-ScsiPort', "$([Convert]::ToInt32($at.Pick, 16))" }
    foreach ($o in $b.Plan.Out) {
        if ($o.Item.Card.Id -eq 'scsi' -and $o.Item.Pick) { $a += '-Refuse', "$([Convert]::ToInt32($o.Item.Pick, 16))" }
        else { Write-Host "$($b.Id): the $($o.Item.Card.Name) is left alone: nothing is sent to it" }
    }
    if ($b.Slot) { $a += '-Slot', $b.Slot }
    if ($Disk) { $a += '-Disk', $Disk }
    if ($NoImage) { $a += '-NoImage' }
    if ($Accept) { $a += '-Accept' }
    if ($Tla) { $a += '-Tla', '-TlaSamples', "$TlaSamples" }
    if ($DryRun) { $a += '-DryRun' }
    Write-Host "--- $($b.Id): regress.ps1 $($a -join ' ')"
    & (Get-Process -Id $PID).Path -NoProfile -ExecutionPolicy Bypass -File (Join-Path $here 'regress.ps1') @a | ForEach-Object { Write-Host $_ }
    $x = $LASTEXITCODE
    $sum += [pscustomobject]@{ Board = $b.Id; Ok = ($x -eq 0); Text = $(if ($x -eq 0) { 'passed' } elseif ($x -eq 1) { 'a test failed, see above' } else { "not run (exit $x), see above" }) }
}
Write-Host ''
Write-Host "=== set $($s.Id) ==="
foreach ($x in $sum) { Write-Host ('{0,-5} {1}: {2}' -f $(if ($x.Ok) { 'PASS' } else { 'FAIL' }), $x.Board, $x.Text) }
if ($DryRun) { Write-Host '(dry run: nothing was run)'; exit 0 }
$bad = @($sum | Where-Object { -not $_.Ok }).Count
Write-Host "SET RESULT: $(if ($bad) { 'FAIL' } else { 'PASS' })"
exit $(if ($bad) { 1 } else { 0 })
