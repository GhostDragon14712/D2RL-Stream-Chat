<#
.SYNOPSIS
Packages the built plugin into the release zip and writes checksums.

.DESCRIPTION
Builds the same layout the CMake packaging step produces (plugins/, config/,
README.md, LICENSE at the zip root), names the zip D2RL-StreamChat.<version>.zip,
and writes SHA256SUMS.txt next to it. The zip and DLL hashes, the VirusTotal
link and the signing state are printed and, in GitHub Actions, appended to
$env:GITHUB_OUTPUT.
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)]
    [string]$Version,

    [Parameter(Mandatory = $true)]
    [string]$DllPath,

    [Parameter(Mandatory = $true)]
    [string]$ConfigPath,

    [string]$RepoRoot,

    [string]$OutDir
)

$ErrorActionPreference = 'Stop'

# $PSScriptRoot is not available while parameter defaults are evaluated.
if (-not $RepoRoot) {
    $RepoRoot = Split-Path -Parent $PSScriptRoot
}

if (-not $OutDir) {
    $OutDir = Join-Path $RepoRoot 'build/release'
}

# Make the output directory absolute. Zip entry names are the staging path with
# its prefix trimmed, so a relative -OutDir against absolute FullName values
# leaves a mangled prefix in the archive.
if (-not [System.IO.Path]::IsPathRooted($OutDir)) {
    $OutDir = Join-Path $RepoRoot $OutDir
}
$OutDir = [System.IO.Path]::GetFullPath($OutDir)

$packageName = "D2RL-StreamChat $Version"
$stageDir = Join-Path $OutDir $packageName
$zipPath = Join-Path $OutDir "D2RL-StreamChat.$Version.zip"

foreach ($required in @($DllPath, $ConfigPath)) {
    if (-not (Test-Path -LiteralPath $required)) {
        throw "Required release input not found: $required"
    }
}
foreach ($required in @('README.md', 'LICENSE')) {
    $candidate = Join-Path $RepoRoot $required
    if (-not (Test-Path -LiteralPath $candidate)) {
        throw "Required release input not found: $candidate"
    }
}

Remove-Item -LiteralPath $stageDir -Recurse -Force -ErrorAction SilentlyContinue
New-Item -ItemType Directory -Path (Join-Path $stageDir 'plugins'), (Join-Path $stageDir 'config') -Force | Out-Null

$stagedDll = Join-Path $stageDir 'plugins/d2rl-streamchat.dll'
Copy-Item -LiteralPath $DllPath -Destination $stagedDll
Copy-Item -LiteralPath $ConfigPath -Destination (Join-Path $stageDir 'config/d2rl-streamchat.toml')
Copy-Item -LiteralPath (Join-Path $RepoRoot 'README.md') -Destination (Join-Path $stageDir 'README.md')
Copy-Item -LiteralPath (Join-Path $RepoRoot 'LICENSE') -Destination (Join-Path $stageDir 'LICENSE')

Remove-Item -LiteralPath $zipPath -Force -ErrorAction SilentlyContinue

# Build the archive entry by entry so names use forward slashes. Compress-Archive
# on Windows PowerShell writes backslash separators, which is not what the
# existing zip (and most consumers) expect.
Add-Type -AssemblyName System.IO.Compression
Add-Type -AssemblyName System.IO.Compression.FileSystem
$zipStream = [System.IO.File]::Open($zipPath, [System.IO.FileMode]::Create)
try {
    $archive = New-Object System.IO.Compression.ZipArchive(
        $zipStream, [System.IO.Compression.ZipArchiveMode]::Create)
    try {
        foreach ($file in Get-ChildItem -LiteralPath $stageDir -Recurse -File) {
            $entryName = $file.FullName.Substring($stageDir.Length + 1).Replace('\', '/')
            [System.IO.Compression.ZipFileExtensions]::CreateEntryFromFile(
                $archive, $file.FullName, $entryName,
                [System.IO.Compression.CompressionLevel]::Optimal) | Out-Null
        }
    } finally {
        $archive.Dispose()
    }
} finally {
    $zipStream.Dispose()
}

$zipHash = (Get-FileHash -LiteralPath $zipPath -Algorithm SHA256).Hash.ToLowerInvariant()
$dllHash = (Get-FileHash -LiteralPath $stagedDll -Algorithm SHA256).Hash.ToLowerInvariant()

$sumsPath = Join-Path $OutDir 'SHA256SUMS.txt'
@(
    "$zipHash  $(Split-Path -Leaf $zipPath)"
    "$dllHash  d2rl-streamchat.dll"
) | Set-Content -LiteralPath $sumsPath -Encoding ascii

$signature = Get-AuthenticodeSignature -LiteralPath $stagedDll
$signed = [bool]$signature.SignerCertificate
$signer = if ($signed) { $signature.SignerCertificate.Subject } else { '' }

$result = [ordered]@{
    zip        = $zipPath
    sha256     = $zipHash
    dll_sha256 = $dllHash
    sums       = $sumsPath
    signed     = $signed.ToString().ToLowerInvariant()
    signer     = $signer
    vt         = "https://www.virustotal.com/gui/file/$zipHash"
}

foreach ($entry in $result.GetEnumerator()) {
    Write-Host ("{0}={1}" -f $entry.Key, $entry.Value)
}

if ($env:GITHUB_OUTPUT) {
    foreach ($entry in $result.GetEnumerator()) {
        Add-Content -Path $env:GITHUB_OUTPUT -Value ("{0}={1}" -f $entry.Key, $entry.Value)
    }
}
