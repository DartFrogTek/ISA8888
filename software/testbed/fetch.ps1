# Gets the third-party programs the tests use and puts them into hdd/.
#
#   ./software/testbed/fetch.ps1                 # everything in catalog.psd1
#   ./software/testbed/fetch.ps1 -Id doom-sw,st3 # some items
#   ./software/testbed/fetch.ps1 -List           # what is there and what is missing
#
# Runs in Windows PowerShell 5.1 and in PowerShell 7 (Windows, Linux, macOS).
#
# Downloads go to cache/ (kept between runs).  'byo' items are read from
# byo/<Id>/.  Every file listed in an item's Files is checked by SHA-256 after
# it is in place; a mismatch stops the run.  Files that already exist in hdd/
# are left alone (our tracked configs win over the archive's defaults).
param(
    [string[]]$Id,
    [switch]$List,
    [switch]$Force   # unpack again even when the item's files are already in place
)
$ErrorActionPreference = "Stop"
$ProgressPreference = "SilentlyContinue"   # 5.1's progress bar makes Invoke-WebRequest very slow
if ($PSVersionTable.PSEdition -ne 'Core') {
    # Windows PowerShell 5.1 may not offer TLS 1.2 by default
    [Net.ServicePointManager]::SecurityProtocol = [Net.ServicePointManager]::SecurityProtocol -bor [Net.SecurityProtocolType]::Tls12
}
$here    = $PSScriptRoot
$catalog = (Import-PowerShellDataFile (Join-Path $here "catalog.psd1")).Items
$cache   = Join-Path $here "cache"
$byo     = Join-Path $here "byo"
$hdd     = Join-Path $here "hdd"
New-Item -ItemType Directory -Force $cache, $byo, $hdd | Out-Null

function Get-Sha([string]$p) { (Get-FileHash -Algorithm SHA256 -LiteralPath $p).Hash.ToLowerInvariant() }
function Find-CI([string]$root, [string]$rel) {
    # case-insensitive lookup of a relative path under $root
    $cur = $root
    foreach ($part in ($rel -split '[\\/]')) {
        $next = Get-ChildItem -LiteralPath $cur -Force -ErrorAction SilentlyContinue | Where-Object { $_.Name -ieq $part } | Select-Object -First 1
        if (-not $next) { return $null }
        $cur = $next.FullName
    }
    return $cur
}
function Test-Item($it) {
    $dst = Join-Path $hdd $it.Unpack
    $bad = @()
    foreach ($k in ($it.Files.Keys | Sort-Object)) {
        $p = Find-CI $dst $k
        if (-not $p) { $bad += "$k missing"; continue }
        $want = $it.Files[$k]
        if ($want -and (Get-Sha $p) -ne $want) { $bad += "$k has the wrong SHA-256" }
    }
    return ,$bad
}
function Copy-Tree([string]$from, [string]$to) {
    # copy without overwriting files that already exist
    $base = (Get-Item -LiteralPath $from).FullName.TrimEnd('\', '/')
    foreach ($f in Get-ChildItem -LiteralPath $from -Recurse -Force -File) {
        $rel = $f.FullName.Substring($base.Length).TrimStart('\', '/')   # [IO.Path]::GetRelativePath is PowerShell 7 only
        $t = Join-Path $to $rel
        if (Test-Path -LiteralPath $t) { continue }
        New-Item -ItemType Directory -Force (Split-Path -Parent $t) | Out-Null
        Copy-Item -LiteralPath $f.FullName -Destination $t
    }
}
function Find-Root([string]$top, $it) {
    # the folder that holds the item's first listed file
    $first = $it.RootFile
    $leaf = Split-Path -Leaf $first
    $hit = Get-ChildItem -LiteralPath $top -Recurse -Force -File | Where-Object { $_.Name -ieq $leaf } | Select-Object -First 1
    if (-not $hit) { return $null }
    $root = $hit.DirectoryName
    $depth = ($first -split '[\\/]').Count - 1
    for ($i = 0; $i -lt $depth; $i++) { $root = Split-Path -Parent $root }
    return $root
}

if ($Id) { $Id = @($Id | ForEach-Object { $_ -split "," } | Where-Object { $_ }) }
$items = if ($Id) { $catalog | Where-Object { $Id -contains $_.Id } } else { $catalog }
if ($Id -and @($items).Count -ne @($Id).Count) { throw "unknown id in: $($Id -join ', ') (known: $(($catalog.Id) -join ', '))" }

$rows = @()
foreach ($it in $items) {
    $state = Test-Item $it
    if ($List) { $rows += [pscustomobject]@{ Id = $it.Id; Kind = $it.Kind; State = $(if ($state.Count) { $state -join '; ' } else { 'ok' }) }; continue }
    if (-not $state.Count -and -not $Force) { Write-Host "[$($it.Id)] already in place"; continue }

    $dst = Join-Path $hdd $it.Unpack
    if ($it.Kind -eq 'download') {
        $file = Join-Path $cache ([IO.Path]::GetFileName(([uri]$it.Url).AbsolutePath))
        if (-not (Test-Path -LiteralPath $file)) {
            Write-Host "[$($it.Id)] downloading $($it.Url)"
            Invoke-WebRequest -Uri $it.Url -OutFile "$file.part" -UseBasicParsing
            Move-Item -Force "$file.part" $file
        }
        $sha = Get-Sha $file
        if ($it.Sha256) {
            if ($sha -ne $it.Sha256) { throw "[$($it.Id)] $file has SHA-256 $sha, catalog says $($it.Sha256). Delete it and try again, or check the source." }
        } else {
            Write-Warning "[$($it.Id)] not pinned: archive SHA-256 is $sha. Add it as Sha256 in catalog.psd1 once the files check out."
        }
        $tmp = Join-Path $cache "unpack-$($it.Id)"
        if (Test-Path $tmp) { Remove-Item -Recurse -Force $tmp }
        Expand-Archive -LiteralPath $file -DestinationPath $tmp
        $root = Find-Root $tmp $it
        if (-not $root) { throw "[$($it.Id)] $($it.RootFile) is not in the archive" }
        Copy-Tree $root $dst
        Remove-Item -Recurse -Force $tmp
    } else {
        $src = Join-Path $byo $it.Id
        New-Item -ItemType Directory -Force $src | Out-Null
        $root = Find-Root $src $it
        if (-not $root) {
            Write-Warning "[$($it.Id)] bring your own: $($it.License) Expected in $src."
            $rows += [pscustomobject]@{ Id = $it.Id; Kind = $it.Kind; State = 'waiting for files in byo' }
            continue
        }
        Copy-Tree $root $dst
    }
    $state = Test-Item $it
    if ($state.Count) { throw "[$($it.Id)] check failed in ${dst}: $($state -join '; ')" }
    foreach ($k in $it.Files.Keys) { if (-not $it.Files[$k]) { Write-Warning "[$($it.Id)] $k not pinned: SHA-256 $(Get-Sha (Find-CI $dst $k))" } }
    Write-Host "[$($it.Id)] ok -> $dst"
    $rows += [pscustomobject]@{ Id = $it.Id; Kind = $it.Kind; State = 'ok' }
}
if ($rows) { $rows | Format-Table -AutoSize | Out-String -Width 200 | Write-Host }
