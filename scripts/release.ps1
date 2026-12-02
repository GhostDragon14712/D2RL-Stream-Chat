<#
.SYNOPSIS
Builds a local Release package, self-signed by default.

.DESCRIPTION
Configures CMake with D2RL_SIGN_SELF=ON, builds Release, then packages the zip
and SHA256SUMS.txt. The signing certificate is the local self-signed
CN=GhostDragon14712 one, created on first use. That signature is not trusted on
other machines, so do not claim publisher trust with it: it shows the file is
ours. CI signs releases with the same certificate (see
.github/workflows/release.yml).

.PARAMETER Version
Release version. Defaults to the version declared in CMakeLists.txt.

.PARAMETER NoSign
Build and package without signing.
#>
[CmdletBinding()]
param(
    [string]$Version,

    [switch]$NoSign
)

$ErrorActionPreference = 'Stop'

$repoRoot = Split-Path -Parent $PSScriptRoot
$buildDir = Join-Path $repoRoot 'build'

if (-not $Version) {
    $project = Select-String -LiteralPath (Join-Path $repoRoot 'CMakeLists.txt') `
        -Pattern 'project\(D2RLStreamChat VERSION ([0-9]+\.[0-9]+\.[0-9]+)' |
        Select-Object -First 1
    if (-not $project) {
        throw 'Could not read the project version from CMakeLists.txt.'
    }
    $Version = $project.Matches[0].Groups[1].Value
}

$signSelf = if ($NoSign) { 'OFF' } else { 'ON' }

& cmake -S $repoRoot -B $buildDir -A x64 "-DD2RL_SIGN_SELF=$signSelf"
if ($LASTEXITCODE -ne 0) {
    throw "cmake configure failed with exit code $LASTEXITCODE."
}

& cmake --build $buildDir --config Release
if ($LASTEXITCODE -ne 0) {
    throw "cmake build failed with exit code $LASTEXITCODE."
}

$dll = Join-Path $buildDir 'Release/d2rl-streamchat.dll'
$config = Join-Path $buildDir 'd2rl-streamchat.toml'

& (Join-Path $PSScriptRoot 'package-release.ps1') `
    -Version $Version `
    -DllPath $dll `
    -ConfigPath $config `
    -RepoRoot $repoRoot `
    -OutDir (Join-Path $buildDir 'release')

if ($LASTEXITCODE -ne 0) {
    throw "packaging failed with exit code $LASTEXITCODE."
}
