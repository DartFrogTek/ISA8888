# tla.ps1: controls the TLA714 logic analyzer from this PC (2026-12-22).
#
#   .\tla.ps1 firewall     # once, elevated: let the TLA (and only it) reach port 8714
#   .\tla.ps1 info         # TLA version, modules, groups, samples.  Changes nothing
#   .\tla.ps1 test         # start a capture, stop it, get the data back
#   .\tla.ps1 start | stop | status
#   .\tla.ps1 load isa-ior                       # load triggers\isa-ior.tla on the TLA: names, groups and trigger
#   .\tla.ps1 pull -Samples 0 -Out capture.csv    # 0 = every sample
#
# "start", "test" and "load" replace the capture that is in the TLA now.  Save it on
# the TLA first if you want to keep it.
#
# How it works: tla_helper.vbs runs on the TLA and asks this script for work
# over HTTP; it talks to the TLA application through Tektronix's TPI.  This
# script listens only while a command runs, and answers only the TLA's address.
# Setup: README.md.  It never touches the ISA8888 or its driver.
#
# Captures: tla\runs\ next to this script, not in git.
# Exit code: 0 done, 1 the TLA reported an error, 2 not run or no answer.

param(
    [Parameter(Position = 0)]
    [ValidateSet('firewall', 'info', 'test', 'start', 'stop', 'status', 'pull', 'load')][string]$Command = 'info',
    [Parameter(Position = 1)][string]$Name,    # load: a file in the folder triggers next to tla_helper.vbs, without .tla
    [string]$Tla = '192.168.1.118',
    [int]$Port = 8714,
    [int]$Slot = 0,           # pull, test: 0 = the first logic analyzer module
    [int]$First = 0,          # pull, test: first sample
    [int]$Samples = 1000,     # pull, test: how many, 0 = all.  All of a deep capture takes long as text
    [string]$Out,             # pull, test: file to write
    [int]$Seconds = 3,        # test: how long to let the capture run
    [int]$Wait = 300          # seconds to wait for the helper to connect
)
$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$latin1 = [Text.Encoding]::GetEncoding(28591)
$ruleName = 'ISA8888 TLA714 helper'

if ($Command -eq 'firewall') {
    try {
        Get-NetFirewallRule -DisplayName $ruleName -ErrorAction SilentlyContinue | Remove-NetFirewallRule
        New-NetFirewallRule -DisplayName $ruleName -Direction Inbound -Action Allow -Protocol TCP `
            -LocalPort $Port -RemoteAddress $Tla | Out-Null
    } catch {
        Write-Host "Could not add the firewall rule: $($_.Exception.Message)"
        Write-Host 'Run this one command in PowerShell as administrator.'
        exit 2
    }
    Write-Host "Firewall: TCP port $Port open to $Tla only."
    exit 0
}

# This PC's address on the TLA's network.  Connect on UDP sends nothing.
$udp = New-Object Net.Sockets.UdpClient
try { $udp.Connect($Tla, 9); $me = $udp.Client.LocalEndPoint.Address.ToString() } finally { $udp.Close() }
$url = "http://${me}:$Port"

$script:listener = New-Object Net.Sockets.TcpListener ([Net.IPAddress]::Parse($me)), $Port
$script:job = $null        # the command being run
$script:nextId = [int](Get-Random -Minimum 1000 -Maximum 900000)
$script:seen = $false

function Send-Reply($stream, [int]$code, [string]$body, [string]$extra = '') {
    $bytes = $latin1.GetBytes($body)
    $head = "HTTP/1.0 $code X`r`nContent-Type: text/plain`r`nCache-Control: no-cache`r`nContent-Length: $($bytes.Length)`r`n${extra}Connection: close`r`n`r`n"
    $h = $latin1.GetBytes($head)
    $stream.Write($h, 0, $h.Length)
    $stream.Write($bytes, 0, $bytes.Length)
    $stream.Flush()
}

function Read-Request($stream) {
    $ms = New-Object IO.MemoryStream
    $buf = New-Object byte[] 65536
    $end = -1
    while ($end -lt 0) {
        $n = $stream.Read($buf, 0, $buf.Length)
        if ($n -le 0 -or $ms.Length -gt 65536) { return $null }
        $ms.Write($buf, 0, $n)
        $end = $latin1.GetString($ms.ToArray()).IndexOf("`r`n`r`n")
    }
    $head = $latin1.GetString($ms.ToArray(), 0, $end)
    $len = 0
    if ($head -match '(?im)^Content-Length:\s*(\d{1,8})\s*$') { $len = [int]$Matches[1] }
    if ($len -gt 1MB) { return $null }
    while ($ms.Length -lt $end + 4 + $len) {
        $n = $stream.Read($buf, 0, $buf.Length)
        if ($n -le 0) { return $null }
        $ms.Write($buf, 0, $n)
    }
    $line = ($head -split "`r`n")[0] -split ' '
    if ($line.Count -lt 2) { return $null }
    $q = @{}
    $path, $query = $line[1] -split '\?', 2
    foreach ($p in ("$query" -split '&')) { $k, $v = $p -split '=', 2; if ($k) { $q[$k] = $v } }
    return @{ Method = $line[0]; Path = $path; Query = $q; Body = $latin1.GetString($ms.ToArray(), $end + 4, $len) }
}

# Answers one request if there is one.
function Step-Server {
    if (-not $script:listener.Pending()) { Start-Sleep -Milliseconds 20; return }
    $client = $script:listener.AcceptTcpClient()
    try {
        if ($client.Client.RemoteEndPoint.Address.ToString() -ne $Tla) { return }
        $client.ReceiveTimeout = 10000
        $client.SendTimeout = 10000
        $stream = $client.GetStream()
        $r = Read-Request $stream
        if (-not $r) { return }
        $j = $script:job
        $mine = $j -and $r.Query['id'] -eq "$($j.Id)"
        switch ("$($r.Method) $($r.Path)") {
            'POST /next' {
                if (-not $script:seen) { Write-Host "Helper connected from $Tla." }
                $script:seen = $true
                if ($j -and -not $j.Sent) {
                    Send-Reply $stream 200 "$($j.Id)|$($j.Text)"
                    $j.Sent = $true
                } else { Send-Reply $stream 200 '' }
            }
            'POST /data' {
                # A block that is sent twice (its answer got lost) is written once.
                if ($mine -and $j.File -and [int]$r.Query['seq'] -eq $j.Blocks) {
                    $b = $latin1.GetBytes($r.Body)
                    $j.File.Write($b, 0, $b.Length)
                    $j.Blocks++
                    $j.Last = Get-Date
                }
                Send-Reply $stream 200 'ok'
            }
            'POST /result' {
                Send-Reply $stream 200 'ok'
                if ($mine) { $j.Ok = $r.Query['ok'] -eq '1'; $j.Result = $r.Body; $j.Done = $true }
            }
            { $_ -in 'GET /', 'GET /tla_helper.vbs' } {
                $vbs = [IO.File]::ReadAllText((Join-Path $here 'tla_helper.vbs')).Replace('@@SERVER@@', $url)
                Send-Reply $stream 200 $vbs "Content-Disposition: attachment; filename=tla_helper.vbs`r`n"
                Write-Host 'The TLA downloaded tla_helper.vbs.'
            }
            default { Send-Reply $stream 404 'not here' }
        }
    } catch {
        Write-Host "  (request dropped: $($_.Exception.Message))"
    } finally { $client.Close() }
}

function Fail([int]$code, [string]$why) { Write-Host $why; throw "exit:$code" }

function Wait-Helper {
    Write-Host "Waiting for the helper on the TLA ($Tla), up to $Wait s."
    Write-Host "Not running there yet? On the TLA, open $url in Internet Explorer, save the file, double-click it."
    $until = (Get-Date).AddSeconds($Wait)
    while (-not $script:seen) {
        if ((Get-Date) -gt $until) { Fail 2 'No contact from the TLA. See "If it does not connect" in README.md.' }
        Step-Server
    }
}

# Runs one command on the TLA and returns its text.
function Invoke-Tla([string]$text, [int]$timeout = 60, $file = $null) {
    $script:nextId++
    $j = @{ Id = $script:nextId; Text = $text; Sent = $false; Done = $false; Ok = $false; Result = ''; File = $file; Blocks = 0; Last = Get-Date }
    $script:job = $j
    while (-not $j.Done) {
        if (((Get-Date) - $j.Last).TotalSeconds -gt $timeout) { Fail 2 "No answer to '$text' in $timeout s." }
        Step-Server
    }
    $script:job = $null
    if (-not $j.Ok) { Fail 1 "The TLA could not do '$text': $($j.Result)" }
    return $j.Result
}

# The manual's example treats status 0 as "still running".
function Wait-Stopped([int]$sec) {
    $until = (Get-Date).AddSeconds($sec)
    do {
        if ([int](Invoke-Tla 'status') -ne 0) { return $true }
        Start-Sleep -Milliseconds 200
    } while ((Get-Date) -lt $until)
    return $false
}

function Save-Capture {
    $path = $Out
    if (-not $path) {
        $dir = Join-Path $here 'runs'
        New-Item -ItemType Directory -Force $dir | Out-Null
        $path = Join-Path $dir ((Get-Date -Format 'yyyyMMdd-HHmmss') + '.csv')
    }
    $path = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($path)
    $file = [IO.File]::Create($path)
    try { $r = Invoke-Tla "pull|$Slot|$First|$Samples" 600 $file } finally { $file.Close() }
    $v = @{}
    foreach ($l in ($r -split "`r?`n")) { $k, $x = $l -split '=', 2; $v[$k] = $x }
    $size = (Get-Item -LiteralPath $path).Length
    if ($size -eq 0 -or $size -ne [long]$v['bytes']) { Fail 1 "The file is incomplete: $size of $($v['bytes']) bytes. $path" }
    Write-Host "Got $($v['samples']) of $($v['captured']) samples from slot $($v['slot']), $size bytes:"
    Write-Host "  $path"
    Get-Content -LiteralPath $path -TotalCount 5 | ForEach-Object { Write-Host "  | $_" }
}

$code = 0
if ($Command -eq 'load' -and $Name -notmatch '^[a-z0-9-]{1,40}$') { Write-Host 'load <name>: small letters, digits and - only, without .tla, e.g. .\tla.ps1 load isa-ior'; exit 2 }
try {
    try { $script:listener.Start() } catch { Fail 2 "Port $Port on $me is not free: $($_.Exception.Message)" }
    Wait-Helper
    switch ($Command) {
        'info'   { Write-Host (Invoke-Tla 'info') }
        'start'  { Invoke-Tla 'start' | Out-Null; Write-Host 'Capture started.' }
        'stop'   {
            Invoke-Tla 'stop' | Out-Null
            if (-not (Wait-Stopped 30)) { Fail 1 'Stop was sent, but the TLA still says it is running.' }
            Write-Host 'Capture stopped.'
        }
        'status' {
            $s = [int](Invoke-Tla 'status')
            Write-Host $(if ($s -eq 0) { 'Running (0).' } else { "Not running ($s)." })
        }
        'pull'   { Save-Capture }
        'load'   { Invoke-Tla "load|$Name" 120 | Out-Null; Write-Host "Loaded $Name." }
        'test'   {
            Write-Host (Invoke-Tla 'info')
            Invoke-Tla 'start' | Out-Null
            Write-Host 'Capture started.'
            if (Wait-Stopped $Seconds) { Write-Host 'It filled its memory and stopped by itself.' }
            else {
                Invoke-Tla 'stop' | Out-Null
                if (-not (Wait-Stopped 30)) { Fail 1 'Stop was sent, but the TLA still says it is running.' }
                Write-Host "Capture stopped after $Seconds s."
            }
            Save-Capture
            Write-Host 'PASS'
        }
    }
} catch {
    if ("$($_.Exception.Message)" -match '^exit:(\d)$') { $code = [int]$Matches[1] }
    else { Write-Host "Error: $($_.Exception.Message)"; $code = 2 }
    if ($Command -eq 'test') { Write-Host 'FAIL' }
} finally { $script:listener.Stop() }
exit $code
