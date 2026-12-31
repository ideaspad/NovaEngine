# Run in an x64 MSVC developer shell. No GPU, window, VM or third-party dependencies.
param([Parameter(Mandatory)][string]$Out)
$ErrorActionPreference = 'Stop'
$root = (Resolve-Path "$PSScriptRoot/../../../..").Path
$dir = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Out)
if ($dir.StartsWith("$root\", [StringComparison]::OrdinalIgnoreCase) -or $dir -eq $root -or (Test-Path $dir)) {
    throw 'Supply a fresh output directory outside the repository'
}
New-Item -ItemType Directory -Path $dir | Out-Null
$prevTemp, $prevTmp = $env:TEMP, $env:TMP
Push-Location -LiteralPath $dir
try {
    $env:TEMP = $env:TMP = $dir
    $engine = "$root/engine"
    $app = "$root/templates/library/shared"
    $rhi = "$engine/rendering/rhi"
    $graphics = "$engine/rendering/library/src"
    $asset = "$engine/asset/library/src"
    $world = "$engine/scene/library/src"
    $generator = "$root/sdk/csharp/generate.py"
    $identity = (Get-FileHash $generator -Algorithm SHA256).Hash.ToLowerInvariant()
    python -B $generator --platform windows --no-halo --build-id $identity --out contract
    if ($LASTEXITCODE) { throw 'Language header generation failed' }
    python -B "$root/tests/library/platform/texture_inputs.py" --out inputs
    if ($LASTEXITCODE) { throw 'Texture deliveries failed' }
    $flags = @('/nologo','/std:c++20','/W4','/WX','/O2','/MD','/permissive-','/GR-','/EHs-c-','/utf-8',
        '/D_HAS_EXCEPTIONS=0','/DNOVA_SHIPPING=0','/DNOVA_ANDROID_BACKEND_VULKAN=1','/fp:precise','/Icontract/include',
        "/I$engine/foundation","/I$engine/library/public","/I$engine/scene/library/public",
        "/I$engine/asset","/I$engine/asset/library/public","/I$asset","/I$graphics","/I$world",
        "/I$engine/rendering/library/public","/I$engine/scripting/language/public","/I$app","/I$rhi")
    $units = @("$engine/library/src/runtime.cpp","$app/application.cpp","$app/content.cpp","$app/frame.cpp",
        "$world/world.cpp","$world/world_commit.cpp","$world/world_prefab.cpp",
        "$engine/bridges/scene/world_service.cpp","$engine/bridges/scene/world_draw.cpp",
        "$engine/bridges/resources/resource_service.cpp","$engine/bridges/resources/world_resources.cpp",
        "$rhi/backends/null/null_device.cpp")
    foreach ($path in $asset,"$rhi/device","$rhi/resources","$rhi/binding","$rhi/commands","$rhi/sync") {
        $units += (Get-ChildItem -LiteralPath $path -Filter '*.cpp').FullName
    }
    $units += 'graphics','images','retire','packet','vertices','first_use','upload','render' |
        ForEach-Object { "$graphics/$_.cpp" }
    cl.exe @flags /MP2 /c @units
    if ($LASTEXITCODE) { throw 'Graphics CPU dependencies failed' }
    $objects = (Get-ChildItem -LiteralPath $dir -Filter '*.obj').FullName
    cl.exe @flags "$PSScriptRoot/graphics.cpp" /Fo:fixture.obj @objects /Fe:multi_texture.exe
    if ($LASTEXITCODE) { throw 'Graphics CPU integration compile failed' }
    $packages = Get-Content -LiteralPath inputs/argv.txt -Encoding utf8
    & .\multi_texture.exe @packages
    if ($LASTEXITCODE) { throw 'Graphics CPU integration failed' }
} finally {
    Pop-Location
    $env:TEMP, $env:TMP = $prevTemp, $prevTmp
}
