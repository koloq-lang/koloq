# Copyright (c) 2026 Koloq contributors
# SPDX-License-Identifier: MIT OR Apache-2.0
#########################################################################################
# The .zip of a directory, its entries named with "/" (the zip format's separator,
# APPNOTE 4.4.17), the directory itself at the top: build/dist.sh's archive under Windows.
#
#   powershell -NoProfile -ExecutionPolicy Bypass -File build/zip_dir.ps1 -Dir <dir> -Zip <out.zip>
#
# Compress-Archive of Windows PowerShell 5.1 names the entries with "\": unzip then warns
# and stops with status 1. Each entry is written here with its name built from "/", the
# empty directories as entries of their own; the archive is read back and refused when an
# entry has a "\". Windows PowerShell 5.1 or PowerShell 7.
#########################################################################################
param(
    [Parameter(Mandatory = $true)][string]$Dir,
    [Parameter(Mandatory = $true)][string]$Zip
)
Set-StrictMode -Version 2.0
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.IO.Compression
Add-Type -AssemblyName System.IO.Compression.FileSystem

$root = (Resolve-Path -LiteralPath $Dir).Path.TrimEnd('\', '/')
$top = Split-Path -Leaf $root
$out = [System.IO.Path]::GetFullPath((Join-Path (Get-Location).Path $Zip))
if (Test-Path -LiteralPath $out) { Remove-Item -LiteralPath $out -Force }

# The entry's name: the path under the directory's parent, every separator "/".
function Get-EntryName([string]$path) {
    return ($top + $path.Substring($root.Length)).Replace('\', '/')
}

$archive = [System.IO.Compression.ZipFile]::Open($out, [System.IO.Compression.ZipArchiveMode]::Create)
try {
    [void]$archive.CreateEntry("$top/")
    foreach ($item in Get-ChildItem -LiteralPath $root -Recurse -Force) {
        $name = Get-EntryName $item.FullName
        if ($item.PSIsContainer) {
            [void]$archive.CreateEntry("$name/")
        } else {
            [void][System.IO.Compression.ZipFileExtensions]::CreateEntryFromFile(
                $archive, $item.FullName, $name, [System.IO.Compression.CompressionLevel]::Optimal)
        }
    }
} finally {
    $archive.Dispose()
}

$read = [System.IO.Compression.ZipFile]::OpenRead($out)
try {
    $bad = @($read.Entries | Where-Object { $_.FullName.Contains('\') })
    if ($bad.Count -gt 0) { throw "zip_dir: $($bad.Count) entr(y/ies) named with '\' in $out, e.g. $($bad[0].FullName)" }
    "zip_dir: $out, $($read.Entries.Count) entries, every separator '/'"
} finally {
    $read.Dispose()
}
