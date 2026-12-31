# Run from an MSVC x64 developer shell. Build all outputs outside the checkout.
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
    '/D_HAS_EXCEPTIONS=0','/DNOVA_RHI_ENABLE_TEST_HOOKS=0','/DNOVA_BACKEND_D3D12=1',
    "/I$root/engine/foundation","/I$root/engine/library/public","/I$root/engine/scene/library/public",
    "/I$root/engine/asset","/I$root/engine/asset/library/public","/I$asset","/I$graphics",
    "/I$root/engine/rendering/library/public","/I$root/engine/rendering/rhi")
Push-Location -LiteralPath $output
try {
    cl.exe @flags /c "$graphics/graphics.cpp"
    if ($LASTEXITCODE) { throw "Submission compile failed" }
    $sources = Get-ChildItem -LiteralPath $asset -Filter "*.cpp" | ForEach-Object { $_.FullName }
    cl.exe @flags "$root/engine/library/src/runtime.cpp" @sources "$graphics/first_use.cpp" "$PSScriptRoot/history.cpp" /Fe:history.exe
    if ($LASTEXITCODE) { throw "History compile failed" }
    & .\history.exe
    if ($LASTEXITCODE) { throw "History regression failed" }
} finally {
    Pop-Location
}
