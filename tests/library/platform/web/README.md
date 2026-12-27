# 桌面 Web 正式应用验收

适用范围为 SPEC-010 的 TASK-010-13、LBSHIP-03、FR-010-13 和 TEST-010-13。使用 [平台矩阵](../../../../docs/architecture/target/platforms.md)与 [Web 性能口径](../../../../docs/engineering/PERFORMANCE_BUDGET.md)。本工具只启动自己创建的有窗口 Chrome 进程。不要指向个人配置、移动浏览器或共享调试端口。

## 准备与运行

在已排定的 Windows GPU 环境使用 Node.js 26、桌面 Chrome、playwright-core 1.62 和 pngjs 7。两个依赖参数均指向各自含 `package.json` 的绝对目录。每个应用目录须含外部构建器的 `receipt.json` 和 `app/`。从独立交接记录取回执的首读 SHA-256。浏览器只访问在首读核对通过后保存在内存的原始制品。每次输出用已存在的仓外父目录下的新目录。

在项目根的 PowerShell 中将以下变量换成已登记的绝对路径和摘要。

~~~powershell
$test = 'tests/library/platform/web'
$deps = @('--pngjs', $pngjs)
$browser = @('--chrome', $chrome, '--playwright', $playwrightCore)
$apps = @('--case', $devNative, '--pin', $devNativePin,
          '--case', $devManaged, '--pin', $devManagedPin,
          '--case', $shipNative, '--pin', $shipNativePin,
          '--case', $shipManaged, '--pin', $shipManagedPin)
node "$test/test_verify.cjs" @deps --output $negative
node "$test/run.cjs" @deps @browser @apps --output $out
node "$test/verify.cjs" @deps @apps --output $out --sha256 $summaryPin
~~~

- `--case` 与 `--pin` 一一对应。单包诊断只传一对。整批四个组合必须唯一且来自同一语言 SDK。二次复核从首次运行的独立日志取 `summary.json` 摘要，用相同制品做只读校验。执行后仍要检查退出码。单包诊断、构造反例和离线复读各自留证。
- 每次启动均使用独立 Chrome 临时配置。HTTP 服务与调试连接分别使用系统分配的 IPv4 回环端口。Playwright 核对本次 Chrome 主进程 PID 与自动生成的配置目录，通过该目录的调试端口重新连接同一 PID，保留浏览器原生焦点行为。浏览器退出后核对临时配置已回收。
- 先首次访问并退出游戏，再用同一浏览器上下文的新页面访问同一 URL。两次均检查真实下载或缓存读取、应用启动、首帧、键鼠换装、缩放、切换标签、丢失及恢复 WebGL2 上下文、恢复后下一次有效输入和按钮退出。旧输入代次、已按住的键和鼠标捕获都须撤销。开发包核对只读观察结果与停机失效，发行包核对没有该入口。完整验收须观测第 120 帧或之后的普通帧。
- `--repeat N` 每组启动 N 个独立浏览器，默认 1。启动调查可用单个 `--case` 和 `--pin` 加 `--repeat 20 --startup-only`，离线复核时相应加 `--startup-only`。短测只测初始画面、Space 按下换装、释放和退出，仍分首访与重访，不能替代完整验收。组内首个失败会停止该组并记录未运行数，其他组继续。复跑失败组时须使用新输出目录并保留原件。
- 单独诊断 [Game.cs](../project/Game.cs) 的 `TargetOpacity` 从 `1.0f` 改为 `0.5f` 时，执行和离线复核命令都加 `--variant-half`。该模式只接受单个托管开发包，并核对改动后的 C# 文件摘要。游戏把半透明量化为 128，与不透明黑底按源 Alpha 混合后，红色和绿色通道峰值应为 128，合成结果 Alpha 仍为 255。此诊断不计入默认四包复验。
- 测试程序在新页面中只持有画布和 GL 实例的外部引用并监听真实事件。按键、鼠标和标签切换经浏览器操作，丢失与恢复由浏览器的 `WEBGL_lose_context` 扩展触发，禁止直接调用应用恢复函数。退出后再观察两次动画帧，确认画布及清理结果。

## 证据与限制

`summary.json` 固定命令、环境、工具摘要、每次原始记录摘要与统计，按配置和首访或重访分别给出样本数、P50、P95、P99 与最大值。分位数采用升序第 ⌈n × p⌉ 项。各次 `raw.json` 固定浏览器品牌与完整产品版本、启动选项、独立配置、进程、服务关闭、响应摘要、资源时间线、浏览器观测、逐帧日志与 PNG 摘要。测试中的故意错误样例只验证复核逻辑。

- 应用 BuildId 从启动日志核对，语言 SDK BuildId 取自首读固定的构建回执，实际挂载的资源 buildId 和 contentRevision 来自 P、Q 两份交付目录与帧回执。
- 页面时间从导航起算。每次截图核对色块内 9 点与黑色背景 16 点，同时检查应用中心像素读回。首个正确反馈以首次换装后的 Chrome 合成截图核对，`navigationToScreenshotMs` 是截图完成时间上界，包含初始截图及驱动开销。另计首次绘制、首次按键、按键至首次正确读回与按键至合成截图的时间。截图只能证明合成结果可见，不能给出显示器扫描时间。
- `first` 使用新配置，`repeat` 复用同一上下文的 HTTP 缓存。服务端正文量、浏览器资源传输量和缓存命中线索分列。不能由重访直接推断 WASM 编译缓存命中。默认一轮运行不足以判断冷启动预算。
- 浏览器关闭后按首访实际请求的 WASM 逐件统计原始字节和 Brotli 压缩字节，固定 quality 11、lgwin 22，记录 Node 所用 Brotli 版本。部署目录总量包含现成压缩副本，未压缩文件小计剔除 `.gz` 与 `.br`。本地 HTTP 服务传输原始文件，离线压缩值不能当成下载量。
- 分列带读回与不带读回的应用 Tick 墙钟耗时，保留语言调用、复制、分配、回调、GC 和加载阶段的内存采样。SDK Batch 按每帧 0、1、2 行分别取累计计时差。回调为每次 Deliver 和 Settle 的累计时长差，不含首次空帧和退出取消。每项记录时钟频率和零刻度样本数。零刻度可能源于精度限制，不能证明零成本。
- JS 堆采样不涵盖操作系统进程驻留、显存和完整 WASM 堆。没有 GPU 计时查询、硬件显示时间戳、热稳定性、移动设备或发行审批证据。不得据此判定这些指标达标。
