# PowerShell 7. Recheck detached public signatures without loading the host or business modules.
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$Root,
    [switch]$BaselineOnly
)
$ErrorActionPreference = 'Stop'
$issuer = [System.Security.Cryptography.ECDsa]::Create()
try {
    $bytes = [System.IO.File]::ReadAllBytes((Join-Path $Root 'build/Host/publisher.spki'))
    $read = 0
    $issuer.ImportSubjectPublicKeyInfo($bytes, [ref]$read)
    if ($read -ne $bytes.Length -or $issuer.KeySize -ne 256) { throw 'Unexpected public issuer' }
    $folders = @('install/baseline')
    if (-not $BaselineOnly) { $folders += @('offers/B','offers/Missing','offers/B2') }
    foreach ($folder in $folders) {
        $manifest = [System.IO.File]::ReadAllBytes((Join-Path $Root "$folder/manifest.json"))
        $signature = [System.IO.File]::ReadAllBytes((Join-Path $Root "$folder/manifest.sig"))
        if (-not $issuer.VerifyData($manifest, $signature, 'SHA256')) { throw "Signature mismatch in $folder" }
        $manifest[0] = $manifest[0] -bxor 1
        if ($issuer.VerifyData($manifest, $signature, 'SHA256')) { throw "Altered input accepted in $folder" }
    }
    Write-Output $folders.Count
} finally {
    $issuer.Dispose()
}
