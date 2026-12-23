# P23 Spine 4.2 真机回归

在 Windows x64 的 MSVC 开发终端从仓库根目录运行。使用已准入的 spine-cpp 4.2、RmlUi 6.1 和 daScript 0.6.6。NOVA_SPINE_DAS_NATIVE 指向 Windows SDK 的 native 目录，需要 nova_das_full.lib、nova_das_uriparser.lib 和 das_gen/include/nova_embedded_builtin_das.h。NOVA_WINDOWS_EXPORT 指向已经生成 Windows D3D12 着色器的导出目录，含 build-manifest.json 和 shaders/windows/D3D12。把 NOVA_SPINE_TEST_OUT 设为仓外独立测试目录。

```powershell
$work = $env:NOVA_SPINE_TEST_OUT
$build = Join-Path $work "build"
cmake -S tests/presentation/spine_d3d12 -B $build -G Ninja -DCMAKE_BUILD_TYPE=Release "-DNOVA_SPINE_VENDOR_DIR=$env:NOVA_SPINE_VENDOR_DIR" "-DRMLUI_SOURCE_DIR=$env:RMLUI_SOURCE_DIR" "-DNOVA_SPINE_DAS_NATIVE=$env:NOVA_SPINE_DAS_NATIVE" "-DDASCRIPT_DIR=$env:DASCRIPT_DIR"
cmake --build $build --parallel 2 --target nova_spine_fixture_writer nova_runtime_spine_das nova_runtime_spine_d3d12
python -B tests/presentation/spine_d3d12/cook_fixture.py "$build/nova_spine_fixture_writer.exe" "$work/cook"
& "$build/nova_runtime_spine_das.exe" "$work/cook/package"
```

按协作规程取得 GPU-01 窗口后，在新的仓外结果目录运行读回，避免覆盖旧结果。

```powershell
$win = $env:NOVA_WINDOWS_EXPORT
$manifest = Get-Content "$win/build-manifest.json" -Raw | ConvertFrom-Json
$results = New-Item -ItemType Directory -Path (Join-Path $work "readback")
Push-Location $results.FullName
try {
    & "$build/nova_runtime_spine_d3d12.exe" "$win/shaders/windows/D3D12" $manifest.buildId "$work/cook/package"
} finally {
    Pop-Location
}
```

P09 生成两张内容不同的纹理页及 SPN1 目录。hero.das 通过真实解释器发出实例化、无效动画、有效重试、换装、挂点和插槽分割命令，第二个固定步读取并确认回执。GPU 测试比较世界与 Direct 的 40×30 区域逐像素 RGBA，检查关闭、重开、释放旧设备、创建新设备、首帧重绘、下一帧恢复和序列切页。每个 .rgba 都是 640×384、每像素 4 字节。测试只比较指定夹具，不测性能，不代替静态 AOT 打包和产品发布验收。

省略 NOVA_SPINE_DAS_NATIVE 时，仅编译 nova_runtime_spine_d3d12 并传入着色器目录及 buildId 即可运行 C++ 脚本宿主分支，不包含切页断言。
