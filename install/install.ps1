# Copyright (c) 2026 Koloq contributors
# SPDX-License-Identifier: MIT OR Apache-2.0
#########################################################################################
# Installs Koloq on Windows, for the current user, from a published build.
#
#   irm https://koloq.org/install.ps1 | iex
#   & ([scriptblock]::Create((irm https://koloq.org/install.ps1))) -Version b18 -Runtime
#   install.ps1 [-Version <b<N>|latest> | -Pre] [-Runtime] [-NoUse] [-NoModifyPath] [-From <dir>] [-Force]
#               [-Skills | -NoSkills]
#   install.ps1 -App <source> [-Signer ed25519:<hex> | -Checksum sha256:<hex>] [-Version ...]
#   install.ps1 -Use <version> | -List | -Uninstall <version>
#
# What it does:
#   1. finds this machine's target: windows-x86_64 or windows-arm64;
#   2. downloads, from the release (the latest, or the build b<N> asked for, or with -Pre the
#      newest, a pre-release included), SHA256SUMS and
#      the archive of the toolchain (or of Koloq Runtime with -Runtime);
#   3. checks SHA256SUMS's signature with the project's key when minisign is on PATH
#      (-RequireSignature makes it mandatory), then the archive's SHA-256;
#   4. unpacks it into ~\.koloq\toolchains\<version>+b<N>\, the name `--version` shows (one
#      directory per build: several versions, and several builds of a version, live side by
#      side; the same build again replaces itself), and makes it the version in use:
#      ~\.koloq\toolchain is a junction to it (no administrator right needed; -NoUse leaves
#      the version in use as it is). A directory an earlier install.ps1 named by the version
#      alone (~\.koloq\toolchains\<version>) is renamed for its build first. -Force is
#      accepted and changes nothing (two builds no longer replace each other).
#      ~\.koloq\toolchain\bin, then ~\.koloq\bin, where kqapp installs the user's commands, go
#      on the user's PATH (-NoModifyPath leaves it);
#   5. links the toolchain's skills for coding agents into ~\.claude\skills and ~\.agents\skills
#      (koloq skills install --user) -- not when KOLOQ_HOME is set: then no file is written
#      outside it; -Skills links them anyway, -NoSkills never.
# A toolchain needs no variable: its VM finds its files from its own path, junctions resolved.
#
# -App <source> installs an application on a machine without Koloq: Koloq Runtime as with
# -Runtime (steps 1 to 4), then its kqapp installs the application -- `kqapp install <source>`,
# <source> anything kqapp takes: a .kqp file, an https:// or ssh:// URL, a delivery folder, a
# GitHub release, a package of the index -- with -Signer or -Checksum given to it (a URL needs
# one: an application runs code on this machine). The application's command goes into
# ~\.koloq\bin (or $env:KOLOQ_INSTALL_ROOT\bin), where the runtime's kqapp then updates it
# (kqapp update), takes it back to the version before (kqapp rollback) or removes it. An
# application that names its own Koloq Runtime (koloq pack --runtime) gets that one, which
# kqapp installs into ~\.koloq\runtimes.
#
# -Use <version> points ~\.koloq\toolchain, and the skills that come from an installed
# version, at an installed version; -List shows the installed builds; -Uninstall <version>
# removes one (and the junction when it was the one in use; the skills that came from it then
# come from the version in use, or are removed); the last one gone, ~\.koloq\toolchain\bin and
# an empty ~\.koloq\bin leave the user's PATH -- never koloq's store (~\.koloq\store, ~\.koloq\refs).
# <version> is a build's full name (1.0.0-rc.2+b36), or the version alone when one build of
# it is installed (1.0.0-rc.2); runtime-<...> for Koloq Runtime.
#
# KOLOQ_HOME (default ~\.koloq) moves every file the script writes, and keeps them there: the
# skills are not linked outside it unless -Skills says so (the user's PATH is still updated,
# unless -NoModifyPath). KOLOQ_RELEASES (default the project's
# GitHub releases) and -From <dir> (a directory holding SHA256SUMS and the archives) take
# the files elsewhere. GITHUB_TOKEN, when set, is given to the GitHub API alone (-Pre asks it
# for the newest release): a shared address the API limits is then not refused. Windows PowerShell 5.1 or PowerShell 7.
#########################################################################################
[CmdletBinding()]
param(
    [string]$Version = $(if ($env:KOLOQ_VERSION) { $env:KOLOQ_VERSION } else { 'latest' }),
    [switch]$Pre,
    [switch]$Runtime,
    [string]$App = '',
    [string]$Signer = '',
    [string]$Checksum = '',
    [switch]$NoUse,
    [switch]$NoModifyPath,
    [string]$From = '',
    [switch]$RequireSignature,
    [string]$Use = '',
    [string]$Uninstall = '',
    [switch]$List,
    [switch]$Force,
    [switch]$Skills,
    [switch]$NoSkills
)
Set-StrictMode -Version 2.0
$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'   # Invoke-WebRequest is many times slower with it

# The project's release key (minisign): SHA256SUMS of every release is signed with it.
$PublicKey = 'RWSHMc9rvj+LH5rGcdDZRQ53MsV97xxkrsXQzGW2TH+dWEMhiut5alYF'
$Releases = if ($env:KOLOQ_RELEASES) { $env:KOLOQ_RELEASES } else { 'https://github.com/koloq-lang/koloq/releases' }
$HomeDir = if ($env:KOLOQ_HOME) { $env:KOLOQ_HOME } else { Join-Path $HOME '.koloq' }
$Toolchains = Join-Path $HomeDir 'toolchains'
$Link = Join-Path $HomeDir 'toolchain'   # the version in use, a junction
$Bin = Join-Path $HomeDir 'bin'          # the commands kqapp installs
$CurrentFile = Join-Path $HomeDir 'current'
$PathDirs = @((Join-Path $Link 'bin'), $Bin)

function Say([string]$m) { Write-Host "koloq: $m" }
function Fail([string]$m) { throw "koloq install: error: $m" }

# -App installs Koloq Runtime first: its kqapp installs the application.
if ($App) { $Runtime = [switch]$true }
if (($Signer -or $Checksum) -and -not $App) { Fail '-Signer and -Checksum go with -App' }
if ($Signer -and $Checksum) { Fail '-Signer or -Checksum, not both' }

function Get-CurrentVersion {
    if (Test-Path -LiteralPath $CurrentFile) { (Get-Content -LiteralPath $CurrentFile -TotalCount 1).Trim() } else { '' }
}

# Whether the path $p is under the directory $dir (slashes of either kind, case ignored).
function Test-Under([string]$p, [string]$dir) {
    $p = $p.Replace('/', '\'); $dir = $dir.Replace('/', '\').TrimEnd('\')
    return $p.StartsWith("$dir\", [StringComparison]::OrdinalIgnoreCase)
}

# The agents' skills (koloq skills install --user) and where each comes from: a link's
# target, or the source the mark of a copy names. Skills from elsewhere (a development tree)
# are listed too; only those under ~\.koloq\toolchains are this script's.
function Get-SkillSources {
    foreach ($d in @((Join-Path $HOME '.claude\skills'), (Join-Path $HOME '.agents\skills'))) {
        if (-not (Test-Path -LiteralPath $d -PathType Container)) { continue }
        foreach ($e in @(Get-ChildItem -LiteralPath $d -Filter 'koloq-*' -Force)) {
            $src = ''
            $isLink = [bool]($e.Attributes -band [IO.FileAttributes]::ReparsePoint)
            if ($isLink) {
                $t = @($e.Target)
                if ($t.Count -gt 0 -and $t[0]) { $src = [string]$t[0] }
            } else {
                $mark = Join-Path $e.FullName '.koloq-skill'
                if (Test-Path -LiteralPath $mark) {
                    foreach ($line in @(Get-Content -LiteralPath $mark)) {
                        if ($line.StartsWith('source = ')) { $src = $line.Substring(9) }
                    }
                }
            }
            if ($src) { [pscustomobject]@{ Path = $e.FullName; Source = $src; IsLink = $isLink } }
        }
    }
}

function Test-SkillsInto([string]$dir) {
    return @(Get-SkillSources | Where-Object { Test-Under $_.Source $dir }).Count -gt 0
}

# A skill the script removes: the link alone (rmdir: never what it points to), or the copy.
function Remove-Skill($s) {
    if ($s.IsLink) { cmd /c rmdir "$($s.Path)" | Out-Null } else { Remove-Item -LiteralPath $s.Path -Recurse -Force }
}

# The skills that come from an installed version come from version $v instead; one from
# another version that $v does not replace (a skill it does not have) is removed. Nothing
# when no skill comes from an installed version.
function Update-Skills([string]$v) {
    if (-not (Test-SkillsInto $Toolchains)) { return }
    $koloq = Join-Path $Toolchains "$v\bin\koloq.exe"
    if (-not (Test-Path -LiteralPath $koloq)) { return }
    & $koloq skills install --user *> $null
    if ($LASTEXITCODE -eq 0) { Say "the skills for coding agents now come from $v" }
    $own = Join-Path $Toolchains $v
    foreach ($s in @(Get-SkillSources)) {
        if ((Test-Under $s.Source $Toolchains) -and -not (Test-Under $s.Source $own)) { Remove-Skill $s }
    }
}

# A junction is removed by rmdir alone: Remove-Item could follow it into the version.
function Remove-Junction([string]$path) {
    if (Test-Path -LiteralPath $path) {
        $item = Get-Item -LiteralPath $path -Force
        if ($item.Attributes -band [IO.FileAttributes]::ReparsePoint) {
            cmd /c rmdir "$path" | Out-Null
        } else {
            Fail "$path is not a junction made by this script: move it away first"
        }
    }
}

# ~\.koloq\bin as a directory. Where it is a junction to a version's bin, kqapp's launchers,
# which went into that version, move into the directory that replaces it.
function Convert-Bin {
    if (Test-Path -LiteralPath $Bin) {
        $item = Get-Item -LiteralPath $Bin -Force
        if (-not ($item.Attributes -band [IO.FileAttributes]::ReparsePoint)) { return }
        $new = "$Bin.new"
        New-Item -ItemType Directory -Force -Path $new | Out-Null
        foreach ($f in @(Get-ChildItem -LiteralPath $Bin -Filter *.cmd -File)) {
            if (Select-String -LiteralPath $f.FullName -SimpleMatch 'GENERATED by kqapp install' -Quiet) {
                Move-Item -LiteralPath $f.FullName -Destination $new -Force
            }
        }
        # the shim's pairs: <app>.launch, which carries the mark, and its <app>.exe
        foreach ($f in @(Get-ChildItem -LiteralPath $Bin -Filter *.launch -File)) {
            if (Select-String -LiteralPath $f.FullName -SimpleMatch 'GENERATED by kqapp install' -Quiet) {
                $exe = Join-Path $Bin ($f.BaseName + '.exe')
                if (Test-Path -LiteralPath $exe -PathType Leaf) { Move-Item -LiteralPath $exe -Destination $new -Force }
                Move-Item -LiteralPath $f.FullName -Destination $new -Force
            }
        }
        Remove-Junction $Bin
        Move-Item -LiteralPath $new -Destination $Bin
    } else {
        New-Item -ItemType Directory -Force -Path $Bin | Out-Null
    }
}

# use <version>: ~\.koloq\toolchain is a junction to that version.
function Use-Version([string]$v) {
    $target = Join-Path $Toolchains $v
    if (-not (Test-Path -LiteralPath (Join-Path $target 'bin') -PathType Container)) { Fail "version $v is not installed (-List)" }
    New-Item -ItemType Directory -Force -Path $HomeDir | Out-Null
    Convert-Bin
    Remove-Junction $Link
    cmd /c mklink /J "$Link" "$target" | Out-Null
    if ($LASTEXITCODE -ne 0) { Fail "cannot make the junction $Link" }
    Set-Content -LiteralPath $CurrentFile -Value $v -Encoding ASCII
    Say "$v is the version in use ($Link)"
}

# The build's full name in the toolchain $dir: the second word of its VERSION's first line
# (`koloq 1.0.0-rc.2+b36 (build 36)`); '' when it has none.
function Get-BuildName([string]$dir) {
    $file = Join-Path $dir 'VERSION'
    if (-not (Test-Path -LiteralPath $file -PathType Leaf)) { return '' }
    $words = @((@(Get-Content -LiteralPath $file -TotalCount 1)[0]) -split '\s+')
    if ($words.Count -ge 2 -and $words[1] -match '\+b[0-9]') { return $words[1] }
    return ''
}

# The directory name of an installed build: $v itself, or the one build of the version $v when
# one alone is installed. Fails otherwise.
function Resolve-Installed([string]$v) {
    if (Test-Path -LiteralPath (Join-Path $Toolchains $v) -PathType Container) { return $v }
    $builds = @()
    if (Test-Path -LiteralPath $Toolchains) {
        $builds = @(Get-ChildItem -LiteralPath $Toolchains -Directory | Where-Object { $_.Name.StartsWith("$v+b") } | Sort-Object Name | ForEach-Object { $_.Name })
    }
    if ($builds.Count -eq 0) { Fail "version $v is not installed (-List)" }
    if ($builds.Count -gt 1) { Fail "$v has several builds installed: $($builds -join ' ') -- name one" }
    return $builds[0]
}

# A directory an earlier install.ps1 named by its version alone takes its build's name; the
# version in use (the junction) and the skills that came from it follow it.
function Invoke-Migrate {
    if (-not (Test-Path -LiteralPath $Toolchains)) { return }
    $cur = Get-CurrentVersion
    foreach ($d in @(Get-ChildItem -LiteralPath $Toolchains -Directory)) {
        $old = $d.Name
        if ($old -match '\+b[0-9]') { continue }
        $new = Get-BuildName $d.FullName
        if (-not $new) { continue }
        if ($old.StartsWith('runtime-')) { $new = "runtime-$new" }
        if (Test-Path -LiteralPath (Join-Path $Toolchains $new)) {
            Say "$($d.FullName) holds $new, already installed as such: left as it is"
            continue
        }
        $skilled = Test-SkillsInto $d.FullName
        if ($cur -eq $old) { Convert-Bin; Remove-Junction $Link }
        Rename-Item -LiteralPath $d.FullName -NewName $new
        Say "$old renamed $new, for its build"
        if ($cur -eq $old) { Use-Version $new }
        if ($skilled) { Update-Skills $new }
    }
}

# The user's PATH as the registry holds it, and its type: [Environment]'s User PATH has its
# %VARIABLES% expanded, and writing it back would turn a REG_EXPAND_SZ into a REG_SZ of fixed
# paths. A PATH not set yet is a REG_EXPAND_SZ, as Windows makes it.
function Get-UserPath {
    $value = ''; $kind = [Microsoft.Win32.RegistryValueKind]::ExpandString
    $key = [Microsoft.Win32.Registry]::CurrentUser.OpenSubKey('Environment')
    if ($key) {
        try {
            $v = $key.GetValue('Path', $null, [Microsoft.Win32.RegistryValueOptions]::DoNotExpandEnvironmentNames)
            if ($null -ne $v) { $value = [string]$v; $kind = $key.GetValueKind('Path') }
        } finally { $key.Close() }
    }
    return [pscustomobject]@{ Value = $value; Kind = $kind }
}

# The user's PATH written with the type it had; new terminals are told (WM_SETTINGCHANGE, which
# [Environment]::SetEnvironmentVariable sends): a variable of this script's set, then removed the
# same way, so that the Explorer, told twice, does not keep it for the terminals it starts. A
# removal is a null value: [NullString]::Value, as $null given to a [string] is an empty string.
function Set-UserPath([string]$value, [Microsoft.Win32.RegistryValueKind]$kind) {
    $key = [Microsoft.Win32.Registry]::CurrentUser.CreateSubKey('Environment')
    try {
        $key.SetValue('Path', $value, $kind)
    } finally { $key.Close() }
    [Environment]::SetEnvironmentVariable('KOLOQ_PATH_CHANGED', '1', 'User')
    [Environment]::SetEnvironmentVariable('KOLOQ_PATH_CHANGED', [NullString]::Value, 'User')
}

# The two directories on the user's PATH, once, the toolchain's first, and in this session.
function Add-ToPath {
    if ($NoModifyPath) {
        foreach ($d in $PathDirs) {
            if (($env:Path -split ';') -notcontains $d) { Say "add $d to your PATH" }
        }
        return
    }
    $user = Get-UserPath
    $parts = @(); if ($user.Value) { $parts = @($user.Value -split ';' | Where-Object { $_ }) }
    $kept = @($parts | Where-Object { $PathDirs -notcontains [Environment]::ExpandEnvironmentVariables($_) })
    $wanted = @($PathDirs) + $kept
    if (($wanted -join ';') -ne ($parts -join ';')) {
        Set-UserPath ($wanted -join ';') $user.Kind
        Say "$($PathDirs -join ' and ') first on your PATH (new terminals see it)"
    }
    $session = @($env:Path -split ';' | Where-Object { $_ -and $PathDirs -notcontains $_ })
    $env:Path = (@($PathDirs) + $session) -join ';'
}

# The last version gone, the directories Add-ToPath put on the user's PATH leave it, and this
# session's: the toolchain's always, ~\.koloq\bin when it is gone too (it stays, and on the PATH,
# when it holds commands of the user's). With -NoModifyPath, only said.
function Remove-FromPath {
    $gone = @($PathDirs | Where-Object { $_ -ne $Bin -or -not (Test-Path -LiteralPath $Bin) })
    if ($NoModifyPath) {
        foreach ($d in $gone) {
            if (($env:Path -split ';') -contains $d) { Say "remove $d from your PATH" }
        }
        return
    }
    $user = Get-UserPath
    $parts = @(); if ($user.Value) { $parts = @($user.Value -split ';' | Where-Object { $_ }) }
    $kept = @($parts | Where-Object { $gone -notcontains [Environment]::ExpandEnvironmentVariables($_) })
    if ($kept.Count -ne $parts.Count) {
        Set-UserPath ($kept -join ';') $user.Kind
        Say "$($gone -join ' and ') removed from your PATH (new terminals see it)"
    }
    $env:Path = @($env:Path -split ';' | Where-Object { $_ -and $gone -notcontains $_ }) -join ';'
}

if ($List) {
    $cur = Get-CurrentVersion
    if (-not (Test-Path -LiteralPath $Toolchains)) { Write-Host 'no version installed'; return }
    Get-ChildItem -LiteralPath $Toolchains -Directory | Sort-Object Name | ForEach-Object {
        if ($_.Name -eq $cur) { Write-Host "* $($_.Name)" } else { Write-Host "  $($_.Name)" }
    }
    return
}
if ($Use) {
    $Use = Resolve-Installed $Use
    Use-Version $Use
    if (-not (Test-SkillsInto (Join-Path $Toolchains $Use))) { Update-Skills $Use }
    # Where ~\.koloq\bin alone is on the PATH, the toolchain's directory goes before it.
    if (@((Get-UserPath).Value -split ';' | ForEach-Object { [Environment]::ExpandEnvironmentVariables($_) }) -contains $Bin) { Add-ToPath }
    return
}
if ($Uninstall) {
    $Uninstall = Resolve-Installed $Uninstall
    $dir = Join-Path $Toolchains $Uninstall
    $cur = Get-CurrentVersion
    if ($cur -eq $Uninstall) {
        $koloq = Join-Path $dir 'bin\koloq.exe'
        if (Test-Path -LiteralPath $koloq) {
            # A version older than the rename of `remove` only knows the old name.
            & $koloq skills uninstall --user *> $null
            if ($LASTEXITCODE -ne 0) { & $koloq skills remove --user *> $null }
        }
        Convert-Bin
        Remove-Junction $Link
        Remove-Item -LiteralPath $CurrentFile -Force
    } elseif (Test-SkillsInto $dir) {
        # The skills come from the version removed: from the version in use now, or none.
        if ($cur -and (Test-Path -LiteralPath (Join-Path $Toolchains "$cur\bin\koloq.exe"))) {
            Update-Skills $cur
        } else {
            foreach ($s in @(Get-SkillSources)) { if (Test-Under $s.Source $dir) { Remove-Skill $s } }
        }
    }
    Remove-Item -LiteralPath $dir -Recurse -Force
    # The last version gone, its empty directories go too (never a non-empty one).
    if (@(Get-ChildItem -LiteralPath $Toolchains -Force).Count -eq 0) {
        Remove-Item -LiteralPath $Toolchains -Force
        if ((Test-Path -LiteralPath $Bin -PathType Container) -and @(Get-ChildItem -LiteralPath $Bin -Force).Count -eq 0) {
            Remove-Item -LiteralPath $Bin -Force
        }
        Remove-FromPath
    }
    Say "$Uninstall removed (koloq's store and its refs, $(Join-Path $HomeDir 'store') and $(Join-Path $HomeDir 'refs'), are kept)"
    return
}

# The target.
$arch = $null
try { $arch = [Runtime.InteropServices.RuntimeInformation]::OSArchitecture.ToString() } catch { }
if (-not $arch) { $arch = if ($env:PROCESSOR_ARCHITEW6432) { $env:PROCESSOR_ARCHITEW6432 } else { $env:PROCESSOR_ARCHITECTURE } }
switch -regex ($arch) {
    '^(X64|AMD64)$' { $Target = 'windows-x86_64' }
    '^ARM64$' { $Target = 'windows-arm64' }
    default { Fail "no build for $arch under Windows" }
}
$Product = if ($Runtime) { 'koloq-runtime' } else { 'koloq' }

$Work = Join-Path ([IO.Path]::GetTempPath()) ("koloq-install." + [Guid]::NewGuid().ToString('N').Substring(0, 8))
New-Item -ItemType Directory -Path $Work | Out-Null
try {
    # fetch <name>: a file of the release (or of -From) into $Work; $false when missing.
    function Get-ReleaseFile([string]$name) {
        $dest = Join-Path $Work $name
        if ($From) {
            $src = Join-Path $From $name
            if (-not (Test-Path -LiteralPath $src)) { return $false }
            Copy-Item -LiteralPath $src -Destination $dest
            return $true
        }
        $url = if ($Version -eq 'latest') { "$Releases/latest/download/$name" } else { "$Releases/download/$Version/$name" }
        try { Invoke-WebRequest -UseBasicParsing -Uri $url -OutFile $dest; return $true } catch { return $false }
    }

    # -Pre: the newest release, a pre-release included, as the GitHub API lists it (releases
    # lists pre-releases; releases/latest never does).
    if ($Pre -and -not $From) {
        if ($Releases -notmatch '^https://github\.com/([^/]+/[^/]+)/releases$') { Fail "-Pre needs GitHub releases (KOLOQ_RELEASES is $Releases)" }
        $repo = $Matches[1]
        $newest = $null
        # GITHUB_TOKEN, when set, goes to the API alone -- never to the files' host -- and is never
        # printed: without it, a machine behind a shared address may be refused (403).
        $headers = @{}
        if ($env:GITHUB_TOKEN) { $headers['Authorization'] = "Bearer $env:GITHUB_TOKEN" }
        try { $newest = @(Invoke-RestMethod -UseBasicParsing -Headers $headers -Uri "https://api.github.com/repos/$repo/releases?per_page=1")[0] } catch { }
        if (-not $newest) { Fail "no release found in $Releases" }
        $Version = $newest.tag_name
        Say "the newest release is $Version"
    }
    if (-not (Get-ReleaseFile 'SHA256SUMS')) {
        if ($Version -eq 'latest' -and -not $From) { Fail "no stable release yet in ${Releases}: -Pre installs the newest pre-release" }
        Fail "no SHA256SUMS for $Version ($(if ($From) { $From } else { $Releases }))"
    }
    $sums = Join-Path $Work 'SHA256SUMS'
    $minisign = Get-Command minisign -ErrorAction SilentlyContinue
    if ((Get-ReleaseFile 'SHA256SUMS.minisig') -and $minisign) {
        $key = if ($env:KOLOQ_PUBLIC_KEY) { $env:KOLOQ_PUBLIC_KEY } else { $PublicKey }
        & $minisign.Source -V -q -P $key -m $sums
        if ($LASTEXITCODE -ne 0) { Fail "SHA256SUMS's signature is not the project's: refused" }
        Say "SHA256SUMS signed by the project's key"
    } elseif ($RequireSignature) {
        Fail 'the signature could not be checked (minisign, and SHA256SUMS.minisig in the release, are needed)'
    } else {
        Say "SHA256SUMS's signature not checked (install minisign to check it: scoop install minisign)"
    }

    # The archive of this target, as SHA256SUMS names it: "<sha256> [*]<file>".
    $pattern = "^$([regex]::Escape($Product))-[0-9].*-$([regex]::Escape($Target))\.zip$"
    $entry = Get-Content -LiteralPath $sums | ForEach-Object {
        $f = $_ -split '\s+', 2
        if ($f.Count -eq 2) { [pscustomobject]@{ Hash = $f[0].ToLowerInvariant(); Name = $f[1].TrimStart('*').Trim() } }
    } | Where-Object { $_.Name -match $pattern } | Select-Object -First 1
    if (-not $entry) { Fail "no $Product archive for $Target in this release" }
    $Archive = $entry.Name
    if (-not (Get-ReleaseFile $Archive)) { Fail "cannot download $Archive" }
    $got = (Get-FileHash -Algorithm SHA256 -LiteralPath (Join-Path $Work $Archive)).Hash.ToLowerInvariant()
    if ($got -ne $entry.Hash) { Fail "$Archive does not have the SHA-256 SHA256SUMS gives: refused" }

    # Unpacked, then moved into place: an interrupted install leaves nothing half done.
    $Dir = [IO.Path]::GetFileNameWithoutExtension($Archive)
    Expand-Archive -LiteralPath (Join-Path $Work $Archive) -DestinationPath $Work
    if (-not (Test-Path -LiteralPath (Join-Path $Work "$Dir\bin") -PathType Container)) { Fail "$Archive does not hold $Dir\bin" }
    # The directory: the build's full name (1.0.0-rc.2+b36), so that two builds of a version
    # live side by side; the archive's version when its VERSION names no build.
    $V = Get-BuildName (Join-Path $Work $Dir)
    if (-not $V) {
        $V = $Dir.Substring($Product.Length + 1)
        $V = $V.Substring(0, $V.Length - $Target.Length - 1)
    }
    if ($Runtime) { $V = "runtime-$V" }
    Invoke-Migrate
    New-Item -ItemType Directory -Force -Path $Toolchains | Out-Null
    $dest = Join-Path $Toolchains $V
    if (Test-Path -LiteralPath $dest) { Say "$V is installed already: replaced by the same build" }
    $wasCurrent = (Get-CurrentVersion) -eq $V
    if (Test-Path -LiteralPath $dest) {
        if ($wasCurrent) { Convert-Bin; Remove-Junction $Link }
        Remove-Item -LiteralPath $dest -Recurse -Force
    }
    Move-Item -LiteralPath (Join-Path $Work $Dir) -Destination $dest
    Say "installed $V in $dest"
    # Reinstalled in place, the version in use stays in use.
    if ($NoUse -and $wasCurrent) { Use-Version $V }

    if (-not $NoUse) {
        Use-Version $V
        # The skills live outside the home (~\.claude, ~\.agents): linked unless a KOLOQ_HOME of
        # its own keeps the install inside it, or -NoSkills; -Skills links them anyway.
        $linkSkills = (-not $NoSkills) -and ($Skills -or -not $env:KOLOQ_HOME)
        if (-not $Runtime -and $linkSkills) {
            & (Join-Path $dest 'bin\koloq.exe') skills install --user *> $null
            if ($LASTEXITCODE -eq 0) { Say 'the skills for coding agents are linked' }
        } elseif (-not $Runtime -and -not $NoSkills) {
            Say 'KOLOQ_HOME is set: no file written outside it, the skills for coding agents are not linked (-Skills links them into ~\.claude\skills and ~\.agents\skills)'
        }
        Add-ToPath
    }

    # -App: the runtime's kqapp installs the application; its command goes into the root's bin.
    if ($App) {
        $root = if ($env:KOLOQ_INSTALL_ROOT) { $env:KOLOQ_INSTALL_ROOT } else { $HomeDir }
        $appArgs = @('install', $App, '--root', $root)
        if ($Signer) { $appArgs += @('--signer', $Signer) }
        if ($Checksum) { $appArgs += @('--checksum', $Checksum) }
        # kqapp finds the runtime's kqvm on PATH: the one just installed, first.
        $savedPath = $env:PATH
        $env:PATH = "$(Join-Path $dest 'bin');$env:PATH"
        try { & (Join-Path $dest 'bin\kqapp.exe') @appArgs } finally { $env:PATH = $savedPath }
        if ($LASTEXITCODE -ne 0) { Fail "kqapp could not install $App (the runtime stays installed: $(Join-Path $dest 'bin\kqapp.exe') install retries it)" }
        Say "$App installed: its command is in $(Join-Path $root 'bin')"
    }
} finally {
    Remove-Item -LiteralPath $Work -Recurse -Force -ErrorAction SilentlyContinue
}
