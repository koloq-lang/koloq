# Copyright (c) 2026 Koloq contributors
# SPDX-License-Identifier: MIT OR Apache-2.0
# The development environment of Koloq, from PowerShell: the same commands as
# build/devenv.sh, which it runs through the bash of Git for Windows -- the build
# itself is a set of bash scripts, so Git Bash is needed on Windows anyway. One
# implementation, one set of activation files: <prefix>\koloq.ps1 for PowerShell,
# <prefix>\koloq.cmd for cmd.exe, <prefix>/koloq.source for Git Bash.
#
# Usage: build\devenv.ps1 <setup|update|clean|status> [--prefix DIR] [--yes] [--build] [--all]
# Then, in PowerShell:  . <prefix>\koloq.ps1     (koloq_deactivate gives the session back)
#
# Written for the Windows port; not run on Windows yet.

$ErrorActionPreference = 'Stop'

$bash = $null
foreach ($candidate in @(
        (Join-Path $env:ProgramFiles 'Git\bin\bash.exe'),
        (Join-Path ${env:ProgramFiles(x86)} 'Git\bin\bash.exe'))) {
    if ($candidate -and (Test-Path $candidate)) { $bash = $candidate; break }
}
if (-not $bash) {
    $found = Get-Command bash.exe -ErrorAction SilentlyContinue
    if ($found) { $bash = $found.Source }
}
if (-not $bash) {
    Write-Error 'devenv: the bash of Git for Windows is needed (https://git-scm.com/download/win)'
    exit 1
}

$script = Join-Path $PSScriptRoot 'devenv.sh'
# A Windows path passed to --prefix is turned into the form Git Bash reads.
$forwarded = @()
for ($i = 0; $i -lt $args.Count; $i++) {
    $a = [string]$args[$i]
    if ($a -eq '--prefix' -and $i + 1 -lt $args.Count) {
        $forwarded += '--prefix'
        $forwarded += ([string]$args[$i + 1]).Replace('\', '/')
        $i++
    } else {
        $forwarded += $a
    }
}
& $bash --login -c ('cd "$0" && exec bash "$1" "${@:2}"') (Get-Location).Path.Replace('\', '/') $script.Replace('\', '/') @forwarded
exit $LASTEXITCODE
