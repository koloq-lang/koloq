# Copyright (c) 2026 Koloq contributors
# SPDX-License-Identifier: MIT OR Apache-2.0
#########################################################################################
# Checks install.ps1 with two builds of one version, by hand (no check level runs it):
#   - another build of an installed version is refused without -Force, -Force replaces it
#     and says so, the same build installs again with no question;
#   - -Use turns a ~\.koloq\bin still a junction to a version's bin into a folder, the
#     launchers kqapp installed moved into it (its .cmd, the shim's .launch and .exe pairs);
#   - -Uninstall of the last version removes an empty ~\.koloq\bin, and keeps one that
#     holds a file of the user's.
#
#   test_install.ps1 -Old <dir> -New <dir> [-Install <install.ps1>]
#
# <dir> holds what install.ps1 -From reads (a published build's koloq-<version>-windows-
# <arch>.zip, SHA256SUMS and SHA256SUMS.minisig); -Old and -New are two builds of the same
# version (b28 and b29 of 1.0.0-rc.1, say). It installs into a fresh KOLOQ_HOME under the
# temporary folder, with HOME and USERPROFILE moved there and -NoModifyPath: the user's own
# installation and PATH are left alone. Run it under PowerShell 5.1 and 7; status 0 when
# every case passes.
#########################################################################################
param(
    [Parameter(Mandatory)][string]$Old,
    [Parameter(Mandatory)][string]$New,
    [string]$Install = ''
)
$ErrorActionPreference = 'Continue'
# Not a parameter default: PowerShell 5.1 leaves $PSScriptRoot empty there.
if (-not $Install) { $Install = Join-Path $PSScriptRoot 'install.ps1' }
function Version-Of([string]$dir) {
    $z = @(Get-ChildItem -LiteralPath $dir -Filter 'koloq-*-windows-*.zip')
    if ($z.Count -ne 1 -or $z[0].Name -notmatch '^koloq-(.+)-windows-[^-]+\.zip$') { throw "${dir}: one koloq-<version>-windows-<arch>.zip expected" }
    $Matches[1]
}
$V = Version-Of $Old
if ((Version-Of $New) -ne $V) { throw "-Old and -New must be two builds of the same version" }
$Root = Join-Path ([IO.Path]::GetTempPath()) ('nxinstall-' + [guid]::NewGuid().ToString('N').Substring(0, 8))
$H = Join-Path $Root 'koloq'; $U = Join-Path $Root 'home'
New-Item -ItemType Directory -Force $U | Out-Null
$Link = Join-Path $H 'toolchain'; $Bin = Join-Path $H 'bin'; $TC = Join-Path $H 'toolchains'
$PSExe = (Get-Process -Id $PID).Path
$script:Pass = 0; $script:Fail = 0
function Check([string]$name, [bool]$ok, [string]$detail = '') {
    if ($ok) { $script:Pass++; Write-Host "PASS $name" } else { $script:Fail++; Write-Host "FAIL $name"; if ($detail) { Write-Host (($detail -split "`n" | ForEach-Object { "    $_" }) -join "`n") } }
}
function Inst([string[]]$a) {
    $o = & $PSExe -NoProfile -ExecutionPolicy Bypass -File $Install @a 2>&1 | Out-String
    $c = $LASTEXITCODE
    Write-Host "  install.ps1 $($a -join ' ') -> $c"; Write-Host (($o.TrimEnd() -split "`n" | ForEach-Object { "    | $_" }) -join "`n")
    return [pscustomobject]@{ Code = $c; Out = $o }
}
# The installed build, as its VERSION says it: "+b<N> (build <N>)".
function Build { $f = Join-Path $TC "$V\VERSION"; if ((Test-Path $f) -and (@(Get-Content $f -TotalCount 1)[0] -match '\+b\d+ \(build \d+\)')) { $Matches[0] } else { '' } }
$saved = @{ HOME = $env:HOME; USERPROFILE = $env:USERPROFILE; KOLOQ_HOME = $env:KOLOQ_HOME }
$env:KOLOQ_HOME = $H; $env:HOME = $U; $env:USERPROFILE = $U
# from the temporary folder: Windows PowerShell 5.1, its USERPROFILE moved, writes its module
# cache (Microsoft\Windows\PowerShell) under the working folder
Push-Location -LiteralPath $Root
Get-ChildItem Env: | Where-Object Name -like 'KOLOQ_*' | ForEach-Object { Remove-Item "Env:$($_.Name)" }
Write-Host "== install.ps1 with two builds of $V, PowerShell $($PSVersionTable.PSVersion), in $Root"
try {
    $r = Inst @('-From', $Old, '-NoModifyPath'); $b1 = Build
    Check 'install the old build' ($r.Code -eq 0 -and $b1) $r.Out
    $r = Inst @('-From', $New, '-NoModifyPath')
    Check 'the new build over the old one refused' ($r.Code -ne 0 -and $r.Out -match '-Force replaces it') $r.Out
    Check 'the old build still installed and in use' ((Build) -eq $b1 -and (Test-Path $Link)) (Build)
    $r = Inst @('-From', $New, '-NoModifyPath', '-Force'); $b2 = Build
    Check '-Force replaces it, and says so' ($r.Code -eq 0 -and $r.Out -match 'replaced by' -and $b2 -and $b2 -ne $b1) $r.Out
    $o = (& "$Link\bin\kqc.exe" --version 2>&1 | Out-String).Trim(); Check 'kqc is the new build' ($b2 -and $o.Contains($b2)) $o
    $r = Inst @('-From', $New, '-NoModifyPath'); Check 'the same build installs again, no question' ($r.Code -eq 0 -and $r.Out -notmatch 'replaced by') $r.Out
    $r = Inst @('-From', $Old, '-NoModifyPath', '-NoUse'); Check 'the old build over the new one refused too (-NoUse)' ($r.Code -ne 0) $r.Out

    # ~\.koloq\bin still the junction an older install.ps1 made to a version's bin,
    # holding the shim's pair of an application kqapp installed (<app>.launch with the mark,
    # <app>.exe) and a pair of no one
    $vb = Join-Path $TC "$V\bin"; $kept = "$Bin.kept"
    Move-Item -LiteralPath $Bin -Destination $kept
    Set-Content -LiteralPath (Join-Path $vb 'demo.launch') -Encoding ASCII -Value '# GENERATED by kqapp install -- demo; do not edit'
    Set-Content -LiteralPath (Join-Path $vb 'demo.exe') -Encoding ASCII -Value 'shim'
    Set-Content -LiteralPath (Join-Path $vb 'other.launch') -Encoding ASCII -Value 'program = other'
    Set-Content -LiteralPath (Join-Path $vb 'other.exe') -Encoding ASCII -Value 'other'
    cmd /c mklink /J "$Bin" "$vb" | Out-Null
    $r = Inst @('-Use', $V)
    $isDir = (Test-Path -LiteralPath $Bin -PathType Container) -and -not ((Get-Item -LiteralPath $Bin -Force).Attributes -band [IO.FileAttributes]::ReparsePoint)
    Check '-Use turns the bin junction into a folder' ($r.Code -eq 0 -and $isDir) $r.Out
    Check "the shim's pair of a kqapp application moves with it" ((Test-Path (Join-Path $Bin 'demo.launch')) -and (Test-Path (Join-Path $Bin 'demo.exe')) -and -not (Test-Path (Join-Path $vb 'demo.exe')))
    Check 'a pair without the mark stays in the version' ((Test-Path (Join-Path $vb 'other.launch')) -and (Test-Path (Join-Path $vb 'other.exe')) -and -not (Test-Path (Join-Path $Bin 'other.exe')))
    Remove-Item -LiteralPath (Join-Path $Bin 'demo.launch'), (Join-Path $Bin 'demo.exe'), (Join-Path $vb 'other.launch'), (Join-Path $vb 'other.exe')
    Get-ChildItem -LiteralPath $kept -Force | Move-Item -Destination $Bin
    Remove-Item -LiteralPath $kept

    New-Item -ItemType File -Force (Join-Path $Bin 'mine.cmd') | Out-Null
    $r = Inst @('-Uninstall', $V); Check '-Uninstall the last version' ($r.Code -eq 0) $r.Out
    Check 'a bin holding a file is kept' (Test-Path (Join-Path $Bin 'mine.cmd'))
    Remove-Item (Join-Path $Bin 'mine.cmd')
    $r = Inst @('-From', $New, '-NoModifyPath'); Check 'install again' ($r.Code -eq 0) $r.Out
    $r = Inst @('-Uninstall', $V); Check '-Uninstall the last version again' ($r.Code -eq 0) $r.Out
    $left = @(Get-ChildItem -LiteralPath $H -Force -ErrorAction SilentlyContinue | ForEach-Object Name)
    Check 'no empty bin, no toolchains left' (-not (Test-Path $Bin) -and -not (Test-Path $TC)) ("left: " + ($left -join ', '))
} finally {
    Pop-Location
    $env:HOME = $saved.HOME; $env:USERPROFILE = $saved.USERPROFILE; $env:KOLOQ_HOME = $saved.KOLOQ_HOME
    Remove-Item -LiteralPath $Root -Recurse -Force -ErrorAction SilentlyContinue
}
Write-Host "== install.ps1: $($script:Pass) passed, $($script:Fail) failed"
exit ([int]($script:Fail -ne 0))
