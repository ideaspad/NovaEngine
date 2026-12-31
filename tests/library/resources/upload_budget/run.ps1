# Run from an MSVC x64 developer shell. CPU test using the existing host RHI fixture.
param([Parameter(Mandatory)][string]$Out)
$ErrorActionPreference = "Stop"
$root = (Resolve-Path "$PSScriptRoot/../../../..").Path
$output = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Out)
if ($output.StartsWith("$root\", [StringComparison]::OrdinalIgnoreCase) -or $output -eq $root) {
    throw "Supply an output directory outside the repository"
}
New-Item -ItemType Directory -Path $output -Force | Out-Null
$asset = "$root/engine/asset/library/src"
$graphics = "$root/engine/rendering/library/src"
$flags = @('/nologo','/std:c++20','/W4','/WX','/O2','/MD','/permissive-','/GR-','/EHs-c-','/utf-8',
    '/D_HAS_EXCEPTIONS=0','/DNOVA_WINDOW_RECOVERY_TEST=1','/DNOVA_SHIPPING=0',
    "/I$root/tests/library/platform/android/fixtures/window_recovery",
    "/I$root/engine/foundation","/I$root/engine/library/public","/I$root/engine/scene/library/public",
    "/I$root/engine/asset","/I$root/engine/asset/library/public","/I$asset","/I$graphics",
    "/I$root/engine/rendering/library/public")
Push-Location -LiteralPath $output
try {
    $assets = Get-ChildItem -LiteralPath $asset -Filter "*.cpp" | ForEach-Object { $_.FullName }
    $units = 'graphics','images','retire','packet','vertices','first_use' | ForEach-Object { "$graphics/$_.cpp" }
    cl.exe @flags "$root/engine/library/src/runtime.cpp" @assets @units "$PSScriptRoot/budget.cpp" /Fe:budget.exe
    if ($LASTEXITCODE) { throw "Upload budget compile failed" }
    & .\budget.exe
    if ($LASTEXITCODE) { throw "Upload budget regression failed" }
} finally {
    Pop-Location
}
