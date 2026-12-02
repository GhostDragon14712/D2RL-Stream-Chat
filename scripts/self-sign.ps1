<#
.SYNOPSIS
Signs a built binary with a locally generated self-signed code-signing certificate.

.DESCRIPTION
The certificate subject defaults to CN=GhostDragon14712 so local release builds
carry the project identity. A self-signed signature is NOT trusted on another
machine: Windows shows "Unknown publisher" there, exactly as for an unsigned
file. It exists to prove the file is the one this project built and that nobody
repackaged it after signing.

No .pfx is written: the private key stays in Cert:\CurrentUser\My and only the
public certificate is exported. The release workflow imports the same
certificate from repository secrets and passes -Thumbprint to pick it.
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)]
    [string[]]$Path,

    [string]$Subject = 'CN=GhostDragon14712',

    # Exact certificate to use. CI passes the thumbprint of the certificate it
    # imported from secrets, so an older local certificate cannot win the lookup.
    [string]$Thumbprint,

    [string]$TimestampUrl = 'http://timestamp.digicert.com',

    [string]$CertificateOut
)

$ErrorActionPreference = 'Stop'

function Get-SignTool {
    $command = Get-Command signtool.exe -ErrorAction SilentlyContinue
    if ($command) { return $command.Source }

    $kits = @(
        "${env:ProgramFiles(x86)}\Windows Kits\10\bin",
        "${env:ProgramFiles}\Windows Kits\10\bin"
    )
    foreach ($kit in $kits) {
        if (-not (Test-Path -LiteralPath $kit)) { continue }
        $candidate = Get-ChildItem -LiteralPath $kit -Directory |
            Sort-Object Name -Descending |
            ForEach-Object { Join-Path $_.FullName 'x64\signtool.exe' } |
            Where-Object { Test-Path -LiteralPath $_ } |
            Select-Object -First 1
        if ($candidate) { return $candidate }
    }
    throw 'signtool.exe was not found. Install the Windows SDK (Desktop C++ workload).'
}

$signtool = Get-SignTool

if ($Thumbprint) {
    $cert = Get-ChildItem Cert:\CurrentUser\My -CodeSigningCert |
        Where-Object { $_.Thumbprint -eq $Thumbprint -and $_.HasPrivateKey } |
        Select-Object -First 1
    if (-not $cert) {
        throw "No code-signing certificate with a private key and thumbprint $Thumbprint in Cert:\CurrentUser\My."
    }
} else {
    $cert = Get-ChildItem Cert:\CurrentUser\My -CodeSigningCert |
        Where-Object { $_.Subject -eq $Subject -and $_.HasPrivateKey } |
        Sort-Object NotAfter -Descending |
        Select-Object -First 1
}

if (-not $cert) {
    Write-Host "Creating a self-signed code-signing certificate for $Subject (local testing only)..."
    # -CertStoreLocation is explicit on purpose: without it, Windows PowerShell
    # installs the certificate in LocalMachine\My, where signtool's default store
    # (CurrentUser\My) cannot see it.
    $cert = New-SelfSignedCertificate `
        -Type CodeSigningCert `
        -Subject $Subject `
        -KeyUsage DigitalSignature `
        -KeyExportPolicy Exportable `
        -CertStoreLocation Cert:\CurrentUser\My `
        -FriendlyName 'D2RL Stream Chat self-signed (local testing only)' `
        -NotAfter (Get-Date).AddYears(10)
}

$resolved = foreach ($item in $Path) {
    (Resolve-Path -LiteralPath $item).Path
}

foreach ($file in $resolved) {
    & $signtool sign /fd SHA256 /tr $TimestampUrl /td SHA256 /sha1 $cert.Thumbprint $file
    if ($LASTEXITCODE -ne 0) {
        throw "signtool failed to sign $file (exit $LASTEXITCODE)."
    }

    $signature = Get-AuthenticodeSignature -LiteralPath $file
    if (-not $signature.SignerCertificate) {
        throw "No signature was found on $file after signing."
    }
    Write-Host ("Signed {0} as {1} (status: {2})" -f `
        (Split-Path -Leaf $file), $signature.SignerCertificate.Subject, $signature.Status)
}

if ($CertificateOut) {
    $directory = Split-Path -Parent $CertificateOut
    if ($directory -and -not (Test-Path -LiteralPath $directory)) {
        New-Item -ItemType Directory -Path $directory -Force | Out-Null
    }
    Export-Certificate -Cert $cert -FilePath $CertificateOut -Force | Out-Null
    Write-Host "Public certificate written to $CertificateOut"
}
