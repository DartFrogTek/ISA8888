# Builds a raw hard disk image (MBR + one FAT16 partition) from a folder,
# without any emulator.  The same .img mounts in DOSBox-X (imgmount), QEMU
# (-hda), 86Box, or can be written to a CF card / USB stick for a real PC.
#
#   ./software/testbed/mkdisk.ps1                          # disks/default.psd1 -> out/hdd.img
#   ./software/testbed/mkdisk.ps1 -Disk disks/default.psd1
#   ./software/testbed/mkdisk.ps1 -Source D:\dos -Output C:\tmp\c.img -SizeMB 512
#
# Runs in Windows PowerShell 5.1 and in PowerShell 7 (Windows, Linux, macOS).
#
# The image is a data disk: it has no operating system and does not boot by
# itself.  Every file and folder name must be a DOS 8.3 name.
# Geometry: 16 heads, 63 sectors per track, partition at LBA 63 (type 06h).
param(
    [string]$Disk = (Join-Path $PSScriptRoot "disks/default.psd1"),
    [string]$Source,                     # a folder to image as-is (instead of -Disk)
    [string]$Output = (Join-Path $PSScriptRoot "out/hdd.img"),
    [ValidateRange(16, 2000)][int]$SizeMB = 256,
    [string]$Label = "ISA8888",
    [string[]]$Exclude = @("*.log", "trace*.txt", "last-report.txt", "report-only.txt", ".gitignore", ".gitkeep")
)
$ErrorActionPreference = "Stop"
Set-StrictMode -Version 3

# Stage the profile's layout into a temporary folder, unless -Source was given.
$stage = $null
if (-not $Source) {
    $prof = Import-PowerShellDataFile $Disk
    if (-not $PSBoundParameters.ContainsKey('SizeMB') -and $prof.ContainsKey('SizeMB')) { $SizeMB = $prof.SizeMB }
    if (-not $PSBoundParameters.ContainsKey('Label') -and $prof.ContainsKey('Label')) { $Label = $prof.Label }
    $hddRoot = Join-Path $PSScriptRoot "hdd"
    $stage = Join-Path ([IO.Path]::GetTempPath()) ("mkdisk-" + [guid]::NewGuid().ToString("N"))
    New-Item -ItemType Directory $stage | Out-Null
    foreach ($k in $prof.Map.Keys) {
        $src = Join-Path $hddRoot $prof.Map[$k]
        if (-not (Test-Path -LiteralPath $src -PathType Container)) { Write-Warning "mkdisk: $($prof.Map[$k]) not there (run fetch.ps1), $k skipped"; continue }
        Copy-Item -LiteralPath $src -Destination (Join-Path $stage $k) -Recurse
    }
    $Source = $stage
}
New-Item -ItemType Directory -Force (Split-Path -Parent ([IO.Path]::GetFullPath($Output))) | Out-Null

$SEC = 512; $HEADS = 16; $SPT = 63
$cyls       = [int][math]::Floor(($SizeMB * 1MB) / ($HEADS * $SPT * $SEC))
$totalSecs  = [long]$cyls * $HEADS * $SPT
$partStart  = $SPT
$partSecs   = [long]($totalSecs - $partStart)

# FAT16 layout: smallest cluster size that keeps the cluster count legal.
$reserved = 1; $nFats = 2; $rootEntries = 512
$rootSecs = [int](($rootEntries * 32) / $SEC)
$spc = 1
while ($true) {
    $fatSecs = [int][math]::Ceiling((($partSecs / $spc) + 2) * 2 / $SEC)
    $dataSecs = $partSecs - $reserved - $nFats * $fatSecs - $rootSecs
    $clusters = [long][math]::Floor($dataSecs / $spc)
    if ($clusters -le 65524) { break }
    $spc *= 2
    if ($spc -gt 64) { throw "image too large for FAT16" }
}
if ($clusters -lt 4085) { throw "image too small for FAT16 (use -SizeMB 16 or more)" }
$clusterBytes = $spc * $SEC
$fatStart  = $partStart + $reserved
$rootStart = $fatStart + $nFats * $fatSecs
$dataStart = $rootStart + $rootSecs
$fat = New-Object 'UInt16[]' ($clusters + 2)
$fat[0] = 0xFFF8; $fat[1] = 0xFFFF
$script:nextCluster = 2

function Get-DosName([string]$name) {
    $u = $name.ToUpperInvariant()
    if ($u -notmatch '^([A-Z0-9_$~!#%&\-{}()@''^`]{1,8})(\.([A-Z0-9_$~!#%&\-{}()@''^`]{1,3}))?$') {
        throw "not a DOS 8.3 name: '$name'"
    }
    $base = $Matches[1].PadRight(8); $ext = $(if ($Matches[3]) { $Matches[3] } else { "" }).PadRight(3)
    return [Text.Encoding]::ASCII.GetBytes($base + $ext)
}
function Get-DosTime([datetime]$t) {
    if ($t.Year -lt 1980) { $t = Get-Date -Year 1980 -Month 1 -Day 1 -Hour 0 -Minute 0 -Second 0 }
    $time = ($t.Hour -shl 11) -bor ($t.Minute -shl 5) -bor [int]($t.Second / 2)
    $date = (($t.Year - 1980) -shl 9) -bor ($t.Month -shl 5) -bor $t.Day
    return @([uint16]$time, [uint16]$date)
}
function New-DirEntry([byte[]]$name11, [byte]$attr, [uint16]$cluster, [uint32]$size, [datetime]$t) {
    $e = New-Object byte[] 32
    [Array]::Copy($name11, $e, 11)
    $e[11] = $attr
    $td = Get-DosTime $t
    [BitConverter]::GetBytes($td[0]).CopyTo($e, 22); [BitConverter]::GetBytes($td[1]).CopyTo($e, 24)
    [BitConverter]::GetBytes($td[1]).CopyTo($e, 16); [BitConverter]::GetBytes($td[1]).CopyTo($e, 18)
    [BitConverter]::GetBytes($cluster).CopyTo($e, 26)
    [BitConverter]::GetBytes($size).CopyTo($e, 28)
    return $e
}
function Get-Chain([long]$bytes) {
    $n = [int][math]::Max(1, [math]::Ceiling($bytes / $clusterBytes))
    if ($script:nextCluster + $n - 1 -gt $clusters + 1) { throw "disk full: raise -SizeMB" }
    $first = $script:nextCluster
    for ($i = 0; $i -lt $n; $i++) {
        $c = $first + $i
        $fat[$c] = $(if ($i -eq $n - 1) { 0xFFFF } else { [uint16]($c + 1) })
    }
    $script:nextCluster += $n
    return $first
}
function Get-ClusterOffset([int]$c) { return ([long]$dataStart + [long]($c - 2) * $spc) * $SEC }

$fs = [IO.File]::Open($Output, [IO.FileMode]::Create, [IO.FileAccess]::ReadWrite)
try {
    $fs.SetLength($totalSecs * $SEC)
    function Write-At([long]$off, [byte[]]$data) { $fs.Position = $off; $fs.Write($data, 0, $data.Length) }

    # Returns the directory's entries as one byte[]; writes files and subfolders.
    function Build-Dir([string]$path, [int]$selfCluster, [int]$parentCluster) {
        $entries = New-Object Collections.Generic.List[byte[]]
        if ($selfCluster -ne 0) {
            $now = (Get-Item -LiteralPath $path).LastWriteTime
            $entries.Add((New-DirEntry ([Text.Encoding]::ASCII.GetBytes(".          ")) 0x10 $selfCluster 0 $now))
            $entries.Add((New-DirEntry ([Text.Encoding]::ASCII.GetBytes("..         ")) 0x10 $parentCluster 0 $now))
        }
        $seen = @{}
        foreach ($item in (Get-ChildItem -LiteralPath $path -Force | Sort-Object Name)) {
            if ($item.PSIsContainer -eq $false) {
                $skip = $false
                foreach ($x in $Exclude) { if ($item.Name -like $x) { $skip = $true } }
                if ($skip) { continue }
            }
            $n11 = Get-DosName $item.Name
            $key = [Text.Encoding]::ASCII.GetString($n11)
            if ($seen.ContainsKey($key)) { throw "two names map to '$key' in $path" }
            $seen[$key] = 1
            if ($item.PSIsContainer) {
                $count = @(Get-ChildItem -LiteralPath $item.FullName -Force).Count + 2
                $c = Get-Chain ([long]$count * 32)
                $sub = Build-Dir $item.FullName $c $selfCluster
                Write-At (Get-ClusterOffset $c) $sub
                $entries.Add((New-DirEntry $n11 0x10 $c 0 $item.LastWriteTime))
            } else {
                $len = $item.Length
                $c = 0
                if ($len -gt 0) {
                    $c = Get-Chain $len
                    Write-At (Get-ClusterOffset $c) ([IO.File]::ReadAllBytes($item.FullName))
                }
                $entries.Add((New-DirEntry $n11 0x20 $c ([uint32]$len) $item.LastWriteTime))
            }
        }
        $buf = New-Object byte[] ($entries.Count * 32)
        for ($i = 0; $i -lt $entries.Count; $i++) { $entries[$i].CopyTo($buf, $i * 32) }
        return ,$buf
    }

    if (-not (Test-Path -LiteralPath $Source -PathType Container)) { throw "no source folder: $Source" }
    $vol = New-DirEntry ([Text.Encoding]::ASCII.GetBytes($Label.ToUpperInvariant().PadRight(11).Substring(0, 11))) 0x08 0 0 (Get-Date)
    $rootBody = Build-Dir (Resolve-Path -LiteralPath $Source).Path 0 0
    $root = New-Object byte[] ($vol.Length + $rootBody.Length)
    $vol.CopyTo($root, 0); $rootBody.CopyTo($root, $vol.Length)
    if ($root.Length -gt $rootEntries * 32) { throw "more than $($rootEntries - 1) entries in the root folder" }
    Write-At ([long]$rootStart * $SEC) $root

    # FATs
    $fatBytes = New-Object byte[] ($fatSecs * $SEC)
    [Buffer]::BlockCopy($fat, 0, $fatBytes, 0, $fat.Length * 2)
    for ($i = 0; $i -lt $nFats; $i++) { Write-At (([long]$fatStart + $i * $fatSecs) * $SEC) $fatBytes }

    # Partition boot sector (BPB, FAT16)
    $bs = New-Object byte[] 512
    $bs[0] = 0xEB; $bs[1] = 0x3C; $bs[2] = 0x90
    [Text.Encoding]::ASCII.GetBytes("ISA8888 ").CopyTo($bs, 3)
    [BitConverter]::GetBytes([uint16]$SEC).CopyTo($bs, 11)
    $bs[13] = [byte]$spc
    [BitConverter]::GetBytes([uint16]$reserved).CopyTo($bs, 14)
    $bs[16] = [byte]$nFats
    [BitConverter]::GetBytes([uint16]$rootEntries).CopyTo($bs, 17)
    if ($partSecs -lt 65536) { [BitConverter]::GetBytes([uint16]$partSecs).CopyTo($bs, 19) }
    else { [BitConverter]::GetBytes([uint32]$partSecs).CopyTo($bs, 32) }
    $bs[21] = 0xF8
    [BitConverter]::GetBytes([uint16]$fatSecs).CopyTo($bs, 22)
    [BitConverter]::GetBytes([uint16]$SPT).CopyTo($bs, 24)
    [BitConverter]::GetBytes([uint16]$HEADS).CopyTo($bs, 26)
    [BitConverter]::GetBytes([uint32]$partStart).CopyTo($bs, 28)
    $bs[36] = 0x80; $bs[38] = 0x29
    [BitConverter]::GetBytes([uint32](Get-Random -Maximum ([uint32]::MaxValue))).CopyTo($bs, 39)
    [Text.Encoding]::ASCII.GetBytes($Label.ToUpperInvariant().PadRight(11).Substring(0, 11)).CopyTo($bs, 43)
    [Text.Encoding]::ASCII.GetBytes("FAT16   ").CopyTo($bs, 54)
    # boot code: print a message and halt
    $msg = [Text.Encoding]::ASCII.GetBytes("ISA8888 data disk, not bootable.`r`n`0")
    $code = [byte[]](0xFA,0x31,0xC0,0x8E,0xD8,0xBE,0x5B,0x7C,0xAC,0x84,0xC0,0x74,0x06,0xB4,0x0E,0xCD,0x10,0xEB,0xF5,0xF4,0xEB,0xFD)
    $code.CopyTo($bs, 62); $msg.CopyTo($bs, 62 + $code.Length)
    $bs[510] = 0x55; $bs[511] = 0xAA
    Write-At ([long]$partStart * $SEC) $bs

    # MBR with one active FAT16 partition
    $mbr = New-Object byte[] 512
    function Get-Chs([long]$lba) {
        $c = [math]::Floor($lba / ($HEADS * $SPT)); $h = [math]::Floor($lba / $SPT) % $HEADS; $s = ($lba % $SPT) + 1
        if ($c -gt 1023) { $c = 1023; $h = $HEADS - 1; $s = $SPT }
        return [byte[]]@([byte]$h, [byte](($s -band 0x3F) -bor (($c -shr 2) -band 0xC0)), [byte]($c -band 0xFF))
    }
    $p = 446
    $mbr[$p] = 0x80
    (Get-Chs $partStart).CopyTo($mbr, $p + 1)
    $mbr[$p + 4] = $(if ($partSecs -lt 65536) { 0x04 } else { 0x06 })
    (Get-Chs ($partStart + $partSecs - 1)).CopyTo($mbr, $p + 5)
    [BitConverter]::GetBytes([uint32]$partStart).CopyTo($mbr, $p + 8)
    [BitConverter]::GetBytes([uint32]$partSecs).CopyTo($mbr, $p + 12)
    $mbr[510] = 0x55; $mbr[511] = 0xAA
    Write-At 0 $mbr
} finally {
    $fs.Dispose()
    if ($stage) { Remove-Item -LiteralPath $stage -Recurse -Force -ErrorAction SilentlyContinue }
}

$used = ($script:nextCluster - 2) * $clusterBytes
Write-Host ("mkdisk: {0} ({1} MB, C/H/S {2}/{3}/{4}, {5} KB clusters, {6:N1} MB used)" -f $Output, $SizeMB, $cyls, $HEADS, $SPT, ($clusterBytes / 1KB), ($used / 1MB))
Write-Host ("DOSBox-X: imgmount c `"{0}`" -size {1},{2},{3},{4}" -f $Output, $SEC, $SPT, $HEADS, $cyls)
