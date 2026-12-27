# 06 安装后消费者 · Web

另见[使用安装包绘制 Halo](render/README.md)，从同一份 Windows 游戏源码生成无 VM 原生对照和托管程序，分别核对 Node CPU 与有窗口的 WebGL2。

用 .NET 10 browser-wasm 发布与 Windows CoreCLR 消费者同源的 Game.cs。只依赖已安装的 wasm32 Runtime、同目标的 shipping Halo、由这两包构建的 NovaLanguage、V04 样本和本机工具。支持 Node 离线运行和可选的桌面 Chrome 同制品复验。

## 构建与离线运行

在项目根以 PowerShell 设置路径。`$webCPU` 指向 [Resources](../../resources/README.md) 的 consumer-sdk，保留同级 consumer-sdk.json。`$em` 指向 Emscripten 工具目录，`$buildNode` 指向配套 Node 可执行文件，`$cache` 指向同版预填充缓存，`$feed` 指向含对应版本 ILLink.Tasks 的本地 NuGet 源。`$node` 指向执行用 Node 可执行文件。`$provider`、`$work` 和 `$run` 使用三个仓外全新目录。已有三份同版安装时可直接提供安装前缀，从发布步骤开始。

~~~powershell
$test = 'tests/library/language/web'
python -B "$test/build_sdk.py" --root (Get-Location).Path --sdk $webCPU --node $buildNode --emscripten $em --cache $cache --out $provider
if ($LASTEXITCODE -ne 0) { throw '语言包构建失败' }
$runtime = "$provider/sdk/runtime"
$halo = "$provider/sdk/shipping"
$language = "$provider/sdk/language"
$kit = @('--emscripten', $em, '--build-node', $buildNode, '--cache', $cache, '--feed', $feed)
python -B "$test/run_web.py" --runtime $runtime --halo $halo --language $language @kit --work $work --strict
if ($LASTEXITCODE -ne 0) { throw 'Web 构建失败' }
$pin = (Get-FileHash -LiteralPath "$work/published.json" -Algorithm SHA256).Hash.ToLowerInvariant()
python -B "$test/verify.py" --app $work --pin $pin --node $node --out $run
if ($LASTEXITCODE -ne 0) { throw '离线执行失败' }
~~~

本次环境使用 Windows x64、Python 3.14、CMake、Ninja、.NET SDK 10.0.403、browser-wasm 10.0.14、Emscripten 3.1.56 和 Node 26.13.0。复核时从构建方独立取得 $pin。另行复制消费者时，可通过 --game 和 --vectors 显式指定同源 Game.cs 和含 vectors.h、v04.h 的夹具目录。加 --strict 会要求发布无警告、三个异常的行号与游戏源码对应。

## 覆盖范围

- CMake 导入 Nova::Language 和对应依赖，依次改动隔离副本中的 C# 生成源、C 头、静态库各一个字节。要求查包在配置时拒绝且原样恢复后可重新配置。
- 单独暂存 C# 源、入口和所选归档，移开 SDK 副本和源目录后再执行 dotnet publish。用最终链接图复核四个 Nova 归档及关键符号。
- Mono 解释器的间接调用需要生成匹配的派发表。带 float 的 haloSetOpacity 通过实际的强类型导入和缺令牌拒绝用例保留相应签名。游戏继续调用公开 Session。signatures.py 按安装清单核对全部 API 和绑定入口所需签名。升级 .NET 时一并复核生成表格式。
- 两次独立 Node 启动，每次依次改动和还原全部 202 个 ABI 协商字，再运行正常帧、坏表、启动抛错、帧抛错和第 22 条 V04 结果错误。四次拒绝后各做一次正常重开。校验同时覆盖 UTF-8、回调结算、组件透明度、八代实例的清理和发布树摘要。

## 桌面 Chrome 复验

复用上面的严格发布及构建方提供的 `$pin`。先登记桌面浏览器独占时段和回环端口 `$port`。`$chrome` 指向 Chrome 可执行文件，`$playwrightCore` 指向含 package.json 的 playwright-core 包目录，`$chromeRun` 使用仓外全新目录。驱动按本机 Chrome 159、Playwright Core 1.62.1 和 Node 26.13.0 验证。工具升级时需复核 .NET 的启动资源表和 Playwright 的进程退出记录格式。

~~~powershell
python -B "$test/run_chrome.py" --app $work --pin $pin --check
if ($LASTEXITCODE -ne 0) { throw '发布树不一致' }
python -B "$test/run_chrome.py" --app $work --pin $pin --node $node --chrome $chrome --playwright $playwrightCore --port $port --out $chromeRun
if ($LASTEXITCODE -ne 0) { throw '桌面浏览器复验失败' }
~~~

驱动只在本机 127.0.0.1 服务发布树的原始字节。两次独立启动临时配置的无头 Chrome，禁用 GPU、缓存和 Service Worker。以浏览器收到的响应、服务端发送记录和发布清单交叉核对文件长度与 SHA-256。分别保存页面错误、控制台来源、结束标记之后的两帧、进程退出和临时目录清理记录。场景判定沿用 verify.py。

保存成功命令输出的 `summary.json` 摘要，独立交给复核人作为 `$summaryPin`。以下命令只需 Python，不启动浏览器、不占端口。迁移时保留 `$work` 下的 published.json、manifest.json、consumer/Game.cs 和 publish/wwwroot 全部文件，以及 `$chromeRun` 下的 summary.json 和两轮的 plan.json、process.json、observed.json、console.log、driver.log。离线复核要求原始回执和本地发布文件均匹配，负测在内存中逐项改变证据。

~~~powershell
$review = @('--app', $work, '--pin', $pin, '--audit', $chromeRun, '--summary-pin', $summaryPin)
python -B "$test/run_chrome.py" @review
if ($LASTEXITCODE -ne 0) { throw '回执复核失败' }
python -B "$test/reject_chrome.py" @review
if ($LASTEXITCODE -ne 0) { throw '回执负测失败' }
~~~

本项覆盖托管调用、异常定位、重开与资源一致性。正式 LBSHIP-03 还需同版桌面及移动浏览器的图形、输入、恢复、资源和性能证据。
