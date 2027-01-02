# tla_run.ps1: the TLA steps of regress.ps1 -Tla and -TlaCollect (2026-12-31) and of card_capture.ps1.
#
# Dot-sourced by them; it does nothing by itself.  The caller has a function
# Log and the variable $psExe.  Everything goes through tla.ps1, one call at a time,
# each with a time limit.  Nothing here throws or changes a test result, and nothing
# here touches the ISA8888 or its driver.

$tlaRun = @{
    Script  = Join-Path (Split-Path -Parent $MyInvocation.MyCommand.Path) 'tla.ps1'
    Wait    = 60            # seconds for the helper to connect: mostly 5, but over 25 once after a pause
    More    = @()           # further options for every tla.ps1 call
    Samples = 65536         # of LA 2 (PCI), 0 = all
    Armed   = $false        # this run started a capture
    Ready   = $false        # it is stopped and can be read
    Stopped = $false        # stopped by us, no trigger
    Trigger = ''            # card_capture.ps1: the saved system it loaded
}

# One tla.ps1 call.  Ok, its text, and why not.
function Invoke-TlaTool([string[]]$a, [int]$limit) {
    $out = [IO.Path]::GetTempFileName(); $err = [IO.Path]::GetTempFileName()
    $r = @{ Ok = $false; Text = ''; Why = '' }
    try {
        $line = @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', $tlaRun.Script) + $a + @('-Wait', $tlaRun.Wait) + $tlaRun.More
        $line = @($line | ForEach-Object { if ("$_" -match '\s') { '"{0}"' -f $_ } else { "$_" } }) -join ' '
        $p = Start-Process -FilePath $psExe -ArgumentList $line -NoNewWindow -PassThru -RedirectStandardOutput $out -RedirectStandardError $err
        $null = $p.Handle                      # without this ExitCode stays empty
        $late = -not $p.WaitForExit($limit * 1000)
        if ($late) { try { $p.Kill() } catch {} }
        $p.WaitForExit()
        $r.Text = "$(Get-Content $out -Raw)"
        $r.Ok = (-not $late -and $p.ExitCode -eq 0)
        if ($late) { $r.Why = "no end after $limit s" }
        elseif (-not $r.Ok) {
            $r.Why = @($r.Text -split "`r?`n" | Where-Object { $_.Trim() -and $_ -notmatch '^(Waiting for|Not running there yet|Helper connected)' }) | Select-Object -Last 1
            if (-not $r.Why) { $r.Why = "tla.ps1 $($a[0]) ended with exit $($p.ExitCode) $(Get-Content $err -Raw)".Trim() }
        }
    } catch { $r.Ok = $false; $r.Why = $_.Exception.Message }
    finally { Remove-Item $out, $err -ErrorAction SilentlyContinue }
    return $r
}
# 'running', 'idle', or '' with the reason in $tlaRun.Why
function Get-TlaStatus {
    $r = Invoke-TlaTool @('status') ($tlaRun.Wait + 70)
    $tlaRun.Why = $r.Why
    if ($r.Ok -and $r.Text -match '(?m)^Running \(0\)') { return 'running' }
    if ($r.Ok -and $r.Text -match '(?m)^Not running \(-?\d+\)') { return 'idle' }
    if ($r.Ok) { $tlaRun.Why = 'tla.ps1 status gave no state' }
    return ''
}

# Before the first card step.
function Start-TlaRun([string]$dir, [switch]$DryRun) {
    try {
        if ($DryRun) {
            Log '> tla.ps1 status     (no answer, or busy: the run goes on without the TLA)'
            Log '> tla.ps1 start      (with the trigger that is set on the TLA, by hand; replaces the capture in it)'
            return
        }
        $s = Get-TlaStatus
        if (-not $s) { Log "TLA: not used in this run: $($tlaRun.Why)"; return }
        if ($s -eq 'running') { Log 'TLA: not used in this run: it is busy with a capture already. Stop it there, or with tla\tla.ps1 stop.'; return }
        $r = Invoke-TlaTool @('start') ($tlaRun.Wait + 70)
        if (-not $r.Ok) { Log "TLA: not used in this run: the capture did not start: $($r.Why)"; return }
        $tlaRun.Armed = $true
        $now = Get-Date -Format 'yyyy-MM-dd HH:mm:ss'
        Log "TLA: capture started $now, with the trigger $(if ($tlaRun.Trigger) { $tlaRun.Trigger } else { 'that is set on the TLA' })"
        # -TlaCollect finds the run by this file; written through, so that a freeze does not lose it
        $b = [Text.Encoding]::ASCII.GetBytes("capture started $now`r`n")
        $f = New-Object IO.FileStream((Join-Path $dir 'tla-started.txt'), [IO.FileMode]::Create, [IO.FileAccess]::Write, [IO.FileShare]::Read, 4096, [IO.FileOptions]::WriteThrough)
        try { $f.Write($b, 0, $b.Length); $f.Flush($true) } finally { $f.Close() }
        if ((Get-TlaStatus) -eq 'idle') { Log 'TLA: it has stopped already, before the first card step. Is the trigger set to Immediately? Then this capture has none of the tests.' }
    } catch { Log "TLA: $($_.Exception.Message)" }
}

# Right after the last card step, so that the last samples are from there.
function Stop-TlaRun([string]$when = 'at the end of the run') {
    try {
        $s = Get-TlaStatus
        if (-not $s) { Log "TLA: no answer: $($tlaRun.Why). The capture may still be in it: .\regress.ps1 -TlaCollect"; return }
        if ($s -eq 'idle') { Log 'TLA: triggered, the capture had stopped by itself'; $tlaRun.Ready = $true; return }
        $r = Invoke-TlaTool @('stop') ($tlaRun.Wait + 100)
        if (-not $r.Ok) { Log "TLA: could not stop it: $($r.Why). Then: .\regress.ps1 -TlaCollect"; return }
        Log "TLA: no trigger, stopped $when"
        $tlaRun.Ready = $true; $tlaRun.Stopped = $true
    } catch { Log "TLA: $($_.Exception.Message)" }
}

# Both captures into $dir.  Returns how many files were saved.
function Save-TlaRun([string]$dir) {
    $n = 0
    foreach ($m in @(@{ Slot = 1; Name = 'tla-isa'; Want = 0 }, @{ Slot = 3; Name = 'tla-pci'; Want = $tlaRun.Samples })) {
        try {
            $path = Join-Path $dir "$($m.Name).csv"
            for ($i = 2; Test-Path -LiteralPath $path; $i++) { $path = Join-Path $dir "$($m.Name)-$i.csv" }
            $part = "$path.part"
            # one sample first: it says how many there are
            $r = Invoke-TlaTool @('pull', '-Slot', $m.Slot, '-Samples', '1', '-Out', $part) 180
            if (-not $r.Ok -or $r.Text -notmatch 'Got \d+ of (\d+) samples') { Log "TLA: $($m.Name).csv not saved: $($r.Why)"; continue }
            $total = [int]$Matches[1]
            $want = $(if ($m.Want -le 0 -or $m.Want -gt $total) { $total } else { $m.Want })
            # around the middle: the trigger is there by default, and a stop also left the moment of the stop there (2027-01-01)
            $first = [int][Math]::Floor(($total - $want) / 2)
            $limit = 180 + [int]($want / 500)              # measured: about 1700 samples a second
            Write-Host "TLA: reading $want samples from slot $($m.Slot), about $([int]($want / 1700) + 2) s"
            $r = Invoke-TlaTool @('pull', '-Slot', $m.Slot, '-First', $first, '-Samples', $want, '-Out', $part) $limit
            if (-not $r.Ok) { Log "TLA: $($m.Name).csv not saved: $($r.Why)"; continue }
            Move-Item -LiteralPath $part -Destination $path
            Log "TLA: $(Split-Path -Leaf $path): $want of $total samples, from sample $first"
            $n++
        } catch { Log "TLA: $($m.Name).csv not saved: $($_.Exception.Message)" }
        finally { if ($part) { Remove-Item -LiteralPath $part -ErrorAction SilentlyContinue } }
    }
    return $n
}

# regress.ps1 -TlaCollect: which run's folder.  '' = none.
function Find-TlaFolder([string]$runs, [string]$name) {
    if ($name) {
        foreach ($p in $name, (Join-Path $runs $name)) { if (Test-Path -LiteralPath $p -PathType Container) { return (Resolve-Path -LiteralPath $p).Path } }
        return ''
    }
    $all = @(Get-ChildItem $runs -Directory -ErrorAction SilentlyContinue | Sort-Object Name -Descending)
    $with = @($all | Where-Object { Test-Path -LiteralPath (Join-Path $_.FullName 'tla-started.txt') })
    $d = @($with + $all) | Select-Object -First 1
    if ($d) { return $d.FullName }
    return ''
}
