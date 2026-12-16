# Copyright (c) 2026 Koloq contributors
# SPDX-License-Identifier: MIT OR Apache-2.0
#########################################################################################
# Checks install.ps1 with two builds of one version, made here as archives of a toolchain
# reduced to its VERSION and a command (the release workflow runs it on Windows):
#   - two builds of a version live side by side, each in its folder <version>+b<N>; the
#     same build installs again in its own place;
#   - -Use and -Uninstall take a build's full name, or the version alone when one build of
#     it is installed, and name the builds when there are several;
#   - a folder an earlier install.ps1 named by the version alone, in use, is renamed for its
#     build at the next install, and stays in use (the junction follows it);
#   - -Use turns a ~\.koloq\bin still a junction to a version's bin into a folder, the
#     launchers kqapp installed moved into it (its .cmd, the shim's .launch and .exe pairs);
#   - -Uninstall of the last version removes an empty ~\.koloq\bin, and keeps one that
#     holds a file of the user's;
#   - -Uninstall names what koloq downloaded (~\.koloq\store, ~\.koloq\refs) as kept only when
#     it is there;
#   - on a CI runner (CI set), an install puts its two directories on the user's PATH and the
#     last -Uninstall takes them off (the PATH is put back as it was after).
#
#   test_install.ps1 [-Install <install.ps1>]
#
# It installs into a fresh KOLOQ_HOME under the temporary folder, with HOME and USERPROFILE
# moved there and -NoModifyPath: the user's own installation and PATH are left alone. Run it
# under PowerShell 5.1 and 7; status 0 when every case passes.
#########################################################################################
param(
    [string]$Install = ''
)
$ErrorActionPreference = 'Continue'
# Not a parameter default: PowerShell 5.1 leaves $PSScriptRoot empty there.
if (-not $Install) { $Install = Join-Path $PSScriptRoot 'install.ps1' }
$Root = Join-Path ([IO.Path]::GetTempPath()) ('kqinstall-' + [guid]::NewGuid().ToString('N').Substring(0, 8))
$H = Join-Path $Root 'koloq'; $U = Join-Path $Root 'home'
New-Item -ItemType Directory -Force $U | Out-Null
$Link = Join-Path $H 'toolchain'; $Bin = Join-Path $H 'bin'; $TC = Join-Path $H 'toolchains'
$PSExe = (Get-Process -Id $PID).Path
# The target install.ps1 finds for this machine (its own rule).
$arch = $null
try { $arch = [Runtime.InteropServices.RuntimeInformation]::OSArchitecture.ToString() } catch { }
if (-not $arch) { $arch = if ($env:PROCESSOR_ARCHITEW6432) { $env:PROCESSOR_ARCHITEW6432 } else { $env:PROCESSOR_ARCHITECTURE } }
$Target = if ($arch -match '^ARM64$') { 'windows-arm64' } else { 'windows-x86_64' }

# New-Kit <version> <build> <folder>: the toolchain koloq-<version>-<target> of that build, unpacked in <folder>.
function New-Kit([string]$version, [int]$build, [string]$dir) {
    $kit = Join-Path $dir "koloq-$version-$Target"
    New-Item -ItemType Directory -Force (Join-Path $kit 'bin') | Out-Null
    Set-Content -LiteralPath (Join-Path $kit 'bin\kqvm.cmd') -Encoding ASCII -Value "@echo kqvm $version+b$build"
    Set-Content -LiteralPath (Join-Path $kit 'VERSION') -Encoding ASCII -Value @("koloq $version+b$build (build $build)", "target $Target")
    return $kit
}
# New-Release <version> <build>: a folder as install.ps1 -From reads it: the archive and SHA256SUMS.
function New-Release([string]$version, [int]$build) {
    $dir = Join-Path $Root "release-b$build"
    $kit = New-Kit $version $build $dir
    $zip = Join-Path $dir "koloq-$version-$Target.zip"
    Compress-Archive -LiteralPath $kit -DestinationPath $zip
    Remove-Item -LiteralPath $kit -Recurse -Force
    '{0}  {1}' -f (Get-FileHash -Algorithm SHA256 -LiteralPath $zip).Hash.ToLowerInvariant(), (Split-Path $zip -Leaf) |
        Set-Content -LiteralPath (Join-Path $dir 'SHA256SUMS') -Encoding ASCII
    return $dir
}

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
function Current { $f = Join-Path $H 'current'; if (Test-Path $f) { (Get-Content $f -TotalCount 1).Trim() } else { '' } }
# The build the junction leads to, as its VERSION says it.
function InUse { $f = Join-Path $Link 'VERSION'; if (Test-Path $f) { @((@(Get-Content $f -TotalCount 1)[0]) -split '\s+')[1] } else { '' } }
function Listed { (& $PSExe -NoProfile -ExecutionPolicy Bypass -File $Install -List 2>&1 | Out-String).Trim() -replace '\s+', ' ' }

$saved = @{ HOME = $env:HOME; USERPROFILE = $env:USERPROFILE; KOLOQ_HOME = $env:KOLOQ_HOME }
$env:KOLOQ_HOME = $H; $env:HOME = $U; $env:USERPROFILE = $U
# from the temporary folder: Windows PowerShell 5.1, its USERPROFILE moved, writes its module
# cache (Microsoft\Windows\PowerShell) under the working folder
Push-Location -LiteralPath $Root
Get-ChildItem Env: | Where-Object Name -like 'KOLOQ_*' | ForEach-Object { Remove-Item "Env:$($_.Name)" }
$env:KOLOQ_HOME = $H
Write-Host "== install.ps1 with two builds of 9.9.9, PowerShell $($PSVersionTable.PSVersion), in $Root"
try {
    $b1 = New-Release '9.9.9' 1; $b2 = New-Release '9.9.9' 2

    # The layout of an earlier install.ps1: 9.8.0\ (its build 7), in use through the junction.
    $old = New-Kit '9.8.0' 7 $TC
    Rename-Item -LiteralPath $old -NewName '9.8.0'
    cmd /c mklink /J "$Link" "$(Join-Path $TC '9.8.0')" | Out-Null
    Set-Content -LiteralPath (Join-Path $H 'current') -Value '9.8.0' -Encoding ASCII
    $r = Inst @('-From', $b1, '-NoModifyPath', '-NoUse', '-NoSkills')
    Check 'an earlier folder renamed for its build' ($r.Code -eq 0 -and $r.Out -match '9\.8\.0 renamed 9\.8\.0\+b7') $r.Out
    Check 'it stays in use, the junction follows it' ((Current) -eq '9.8.0+b7' -and (InUse) -eq '9.8.0+b7') "$(Current) / $(InUse)"

    $r = Inst @('-From', $b2, '-NoModifyPath', '-NoSkills')
    Check 'two builds of a version side by side' ($r.Code -eq 0 -and (Listed) -eq '9.8.0+b7 9.9.9+b1 * 9.9.9+b2') (Listed)
    Check 'the new build in use' ((InUse) -eq '9.9.9+b2') (InUse)
    $r = Inst @('-Use', '9.9.9')
    Check '-Use of the version alone names its builds' ($r.Code -ne 0 -and $r.Out -match '9\.9\.9 has several builds installed: 9\.9\.9\+b1 9\.9\.9\+b2') $r.Out
    $r = Inst @('-Use', '9.9.9+b1')
    Check '-Use of a build by its full name' ($r.Code -eq 0 -and (InUse) -eq '9.9.9+b1') $r.Out
    $r = Inst @('-From', $b1, '-NoModifyPath', '-NoSkills')
    Check 'the same build installs again in its place' ($r.Code -eq 0 -and $r.Out -match 'replaced by the same build' -and (InUse) -eq '9.9.9+b1') $r.Out
    $r = Inst @('-Uninstall', '9.9.9+b2'); Check '-Uninstall of a build by its full name' ($r.Code -eq 0) $r.Out
    $r = Inst @('-Uninstall', '9.8.0'); Check '-Uninstall of the version alone, one build of it' ($r.Code -eq 0 -and (Listed) -eq '* 9.9.9+b1') (Listed)

    # ~\.koloq\bin still the junction an older install.ps1 made to a version's bin,
    # holding the shim's pair of an application kqapp installed (<app>.launch with the mark,
    # <app>.exe) and a pair of no one
    $V = '9.9.9+b1'
    $vb = Join-Path $TC "$V\bin"; $kept = "$Bin.kept"
    if (Test-Path -LiteralPath $Bin) { Move-Item -LiteralPath $Bin -Destination $kept } else { New-Item -ItemType Directory -Force $kept | Out-Null }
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
    Check 'nothing downloaded: nothing said kept' ($r.Out -match "(?m)^koloq: 9\.9\.9\+b1 removed\r?$") $r.Out
    Check 'a bin holding a file is kept' (Test-Path (Join-Path $Bin 'mine.cmd'))
    Remove-Item (Join-Path $Bin 'mine.cmd')
    $r = Inst @('-From', $b2, '-NoModifyPath', '-NoSkills'); Check 'install again' ($r.Code -eq 0) $r.Out
    # koloq's refs, and no store: the refs alone said kept
    $refs = Join-Path $H 'refs'
    New-Item -ItemType Directory -Force $refs | Out-Null
    $r = Inst @('-Uninstall', '9.9.9'); Check '-Uninstall the last version again' ($r.Code -eq 0) $r.Out
    Check 'what koloq downloaded is said kept, as it is there' ($r.Out.Contains("(what koloq downloaded, $refs, is kept)") -and -not $r.Out.Contains('store')) $r.Out
    Remove-Item -LiteralPath $refs
    $left = @(Get-ChildItem -LiteralPath $H -Force -ErrorAction SilentlyContinue | ForEach-Object Name)
    Check 'no empty bin, no toolchains left' (-not (Test-Path $Bin) -and -not (Test-Path $TC)) ("left: " + ($left -join ', '))

    # The user's PATH, on a CI runner only (it is the machine's own): an install puts the
    # toolchain's bin and ~\.koloq\bin on it, the last -Uninstall takes them off. The value and
    # its type are put back as they were, whatever happens.
    if ($env:CI) {
        $key = [Microsoft.Win32.Registry]::CurrentUser.CreateSubKey('Environment')
        $before = $key.GetValue('Path', $null, [Microsoft.Win32.RegistryValueOptions]::DoNotExpandEnvironmentNames)
        $kind = if ($null -ne $before) { $key.GetValueKind('Path') } else { [Microsoft.Win32.RegistryValueKind]::ExpandString }
        $userPath = { @([string]$key.GetValue('Path', '', [Microsoft.Win32.RegistryValueOptions]::DoNotExpandEnvironmentNames) -split ';') }
        $tb = Join-Path $Link 'bin'
        try {
            $r = Inst @('-From', $b2, '-NoSkills')
            $p = & $userPath
            Check 'an install puts its two directories on the user PATH' ($r.Code -eq 0 -and $p -contains $tb -and $p -contains $Bin) ($p -join ';')
            $r = Inst @('-Uninstall', '9.9.9')
            $p = & $userPath
            Check '-Uninstall of the last version takes them off the user PATH' ($r.Code -eq 0 -and $p -notcontains $tb -and $p -notcontains $Bin) ($p -join ';')
        } finally {
            if ($null -ne $before) { $key.SetValue('Path', $before, $kind) } else { $key.DeleteValue('Path', $false) }
            $key.Close()
        }
    }
} finally {
    Pop-Location
    $env:HOME = $saved.HOME; $env:USERPROFILE = $saved.USERPROFILE; $env:KOLOQ_HOME = $saved.KOLOQ_HOME
    Remove-Item -LiteralPath $Root -Recurse -Force -ErrorAction SilentlyContinue
}
Write-Host "== install.ps1: $($script:Pass) passed, $($script:Fail) failed"
exit ([int]($script:Fail -ne 0))
