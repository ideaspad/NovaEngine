# 桌面浏览器集成作业

对应 [LBSHIP-03](../../../specs/010-library/work.md)。前置为 LBPORT-05 和 06、10、12。构建与部署共用[外部工程说明](../../../tests/library/platform/README.md)。本作业只签收桌面。移动浏览器由 LBSHIP-05 使用同一组站点文件及摘要独立验收。

## 编译和验包

使用 Python 3.11+、CMake、Ninja、Emscripten 的 wasm32 工具链、匹配的预置缓存和构建用 Node。托管作业还需 .NET 10 SDK、浏览器 Wasm 工作负载及匹配的离线包源。传入的 `$em` 为含 `cmake/Modules/Platform/Emscripten.cmake` 的目录，`$cache` 是编译器使用的缓存目录，`$buildNode` 为工具配套 Node 可执行文件。每次复制缓存到本次构建目录。

```powershell
$target = 'web'
$toolArgs = @('--emscripten', $em, '--cache', $cache, '--build-node', $buildNode)
if ($language -eq 'managed') {
    $toolArgs += @('--dotnet', $dotnetExe, '--feed', $offlineFeed)
}
```

分别导出 `development` 和 `shipping` 的 `native` 与 `managed`。原生使用 Wasm 模块和 JS 启动器。托管使用裁剪后的 browser-wasm 解释器及原生桥。检查实际生成的间接调用派发表、链接映射和部署目录。`dotnet publish` 退出码为零仍可能缺少裁剪后的调用形状。后端会检查所需签名是否均在表中。

## 在硬件浏览器验证

按照[运行规程](../../../tests/library/platform/web/README.md)指定桌面 Chrome、测试用 Node、Playwright 和 PNG 解码器。传入四个包和四个已保存的回执摘要。独占 GPU 与浏览器时段，在本地回环地址提供站点，逐件核对实际服务的文件。运行后确认监听和本次浏览器进程已关闭。记录初访、重访、实际响应字节、浏览器合成像素和恢复后的输入与帧身份。发行包不应提供开发观察接口或来源映射。另以单独的托管开发变体复验游戏代码变化。

浏览器硬件后端、真实页面与合成截图均需复核。无头或软件后端只准用于独立诊断。独立复跑另开配置和证据目录。首次加载、复访、离线压缩、编译缓存状态及 GPU 计时可用性分列。桌面运行记录不能替代 Android Chrome、iOS Safari 实机结果。

## 托管异常与恢复

从同版外部工程生成跨端共享的故障输入。沿用 Web 的安装、内容参数和托管工具数组，在新目录编译该变体。保留原标准托管开发包 `$package` 和 `$pin`。测试 Node 需要能加载运行规程指定的 Playwright 模块。

```powershell
python -B tests/library/platform/windows/check_exception.py prepare --project $game --out $faultProject
if ($LASTEXITCODE -ne 0) { throw '准备异常样本失败' }
$built = python -B $driver build --kit-pin $kitPin --profile development --language managed --project $faultProject --base $a --base-pin $aPin --alternate $b --alternate-pin $bPin --out $fault --jobs 2 @toolArgs
if ($LASTEXITCODE -ne 0) { throw '构建异常样本失败' }
$faultPin = ($built | ConvertFrom-Json).receipt
$exception = 'tests/library/platform/web/check_exception.cjs'
$diagnostic = @('--package', $package, '--pin', $pin, '--fault', $fault, '--fault-pin', $faultPin, '--out', $evidence)
node $exception @diagnostic --chrome $chrome --playwright $playwright
if ($LASTEXITCODE -ne 0) { throw '浏览器异常或恢复验证失败' }
```

实跑在独立的桌面 Chrome 进程中依次打开异常包和原标准包。保存输出摘要，由复核方执行 `node $exception @diagnostic --report-pin $reportPin` 离线重放。记录游戏错误、清理、恢复后正常帧与关闭情况，另核对服务端口与本次进程的退出。
