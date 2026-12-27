# Web Halo 消费验证

本项目供 TEST-010-06 与 TEST-010-10 交叉检查。CMake 在仓外编译同一个 Web 宿主，分别将它链接为无托管 VM 的 Emscripten 程序和 .NET 10 browser-wasm 的静态导入库。原生对照直接用 [native.cpp](../../desktop/render/native.cpp)，托管基线直接用 [Game.cs](../../desktop/render/Game.cs)。两者都使用 [项目文件适配](../../../resources/project/io.cpp) 和 V05 的 Web shipping 数据。独立的单常量对照只在仓外修改源副本。

## 准备和构建

在仓库根目录使用 PowerShell。沿用[上级 Web 项目](../README.md)的工具路径、预填充缓存、离线 NuGet 源、Node 和 NovaLanguage 生产目录 `$provider`。`$graphics` 是本轮图形样本根目录，包含 b/sdk、b/sdk.json、b/results.json、data/argv.json 和 data/out/s/web/v05 四件交付物。`$root` 指向新的仓外输出根。CPU 与 WebGL2 两种构建可分开执行，不启动窗口。每个构建限制为一个编译工人。

~~~powershell
$repo = (Get-Location).Path
$sample = 'tests/library/language/web/render'
$kit = @('--repo', $repo, '--graphics', $graphics, '--provider', $provider, '--emscripten', $em,
         '--build-node', $buildNode, '--cache', $cache, '--feed', $feed, '--variant')
python -B "$sample/build.py" @kit --work "$root/cpu"
if ($LASTEXITCODE -ne 0) { throw 'CPU 构建失败' }
python -B "$sample/build.py" @kit --webgl --work "$root/gl"
if ($LASTEXITCODE -ne 0) { throw 'WebGL2 构建失败' }
~~~

分别保留两条命令输出的 built.json 摘要作为 `$cpuPin` 与 `$glPin`，独立复核时从构建方取得。脚本逐文件比对两批 Runtime 和 shipping Halo，重新安放所选 SDK，以含空格的前缀配置 CMake。暂存后移开 SDK 和工程副本，再用 dotnet publish -warnaserror 发布。最终核对链接图、安装归档、11 个 API 和 Bind 的解释器派发表、基线源码、V05、部署树和输入的复用情况。

## CPU 运行和独立负例

~~~powershell
$cpu = @('--build', "$root/cpu", '--pin', $cpuPin)
python -B "$sample/run_cpu.py" @cpu --node $node --work "$root/cpu-runs"
if ($LASTEXITCODE -ne 0) { throw 'CPU 运行失败' }
~~~

在八个新目录依次运行原生、托管、修改版托管、恢复基线托管、损坏清单原生、恢复原生、损坏清单托管、恢复托管。损坏用例在独立交付副本上改变 delivery.json 首字节，必须在资源挂载时拒绝，释放 Runtime 并以 11 退出。后一次原始部署必须恢复成功。将运行时输出的 summary.json 摘要记为 `$runPin`。以下命令只需 Python，分别复验原始记录和在内存中修改记录测试拒绝逻辑。

~~~powershell
$review = @('--audit', "$root/cpu-runs", '--summary-pin', $runPin)
python -B "$sample/run_cpu.py" @cpu @review
if ($LASTEXITCODE -ne 0) { throw 'CPU 回执复验失败' }
python -B "$sample/reject_cpu.py" @cpu @review --out "$root/negative"
if ($LASTEXITCODE -ne 0) { throw 'CPU 回执负测失败' }
~~~

## WebGL2 运行计划

先只读核对两个部署和四次运行的资源。原生路径只服务入口、纯 Emscripten 模块和四个资源文件，托管路径从 .NET 启动清单选择对应模块。离线核对不验证图形输出。

~~~powershell
$gl = @('--build', "$root/gl", '--pin', $glPin)
python -B "$sample/run_window.py" @gl --check
if ($LASTEXITCODE -ne 0) { throw 'WebGL2 部署有误' }
~~~

以下第一条命令需要桌面 GPU、实际 Chrome 窗口与回环端口的独占时段。`$chrome` 为 Chrome 可执行文件，`$playwrightCore` 指向 playwright-core 包目录，`$port` 为本轮预约端口。四次启动使用独立临时配置，只在 127.0.0.1 服务已核对摘要的文件。用成功命令输出的摘要作为 `$windowPin`。第二条命令只读回放，第三条只在内存和临时副本上修改记录。两条离线命令都要保留采集时的 window.mjs 版本。

~~~powershell
python -B "$sample/run_window.py" @gl --node $node --chrome $chrome --playwright $playwrightCore --port $port --window "$root/window"
if ($LASTEXITCODE -ne 0) { throw '窗口复验失败' }
python -B "$sample/run_window.py" @gl --audit "$root/window" --summary-pin $windowPin
if ($LASTEXITCODE -ne 0) { throw '窗口回执复验失败' }
python -B "$sample/reject_window.py" @gl --audit "$root/window" --summary-pin $windowPin --out "$root/window-negative"
if ($LASTEXITCODE -ne 0) { throw '窗口回执负测失败' }
~~~

逐项核对四窗的相同工具、部署根、版本和独立临时配置。负测覆盖响应字节和 MIME 类型、帧记录、回读边界、画布身份、浏览器退出与清理。另取副本改错工具、启动参数和字段类型，同步重算相关摘要后也必须因内容不符而拒绝，并在还原后通过。实际验收仍须从采集方独立取得原始摘要。离线复验不会重新启动或鉴定一台机器上的硬件。

## Windows 和 Web 同源对照

在同一台 Windows 机器上保留[桌面实测](../../desktop/render/README.md)的构建与采集目录，`$win` 指向其根目录。以下命令只读已有回执，不启动游戏、VM 或浏览器。使用各轮采集时独立保存的 summary.json 摘要。桌面 CPU、桌面 D3D12、Node CPU 和 WebGL2 分别使用 `$winCpuPin`、`$winD3dPin`、`$runPin`、`$windowPin`。若目录名有变动，传入本轮实际目录。

~~~powershell
$pair = @('--windows-build', "$win/build")
python -B "$sample/compare.py" @pair --mode cpu --windows "$win/cpu" --windows-pin $winCpuPin --web-build "$root/cpu" --web "$root/cpu-runs" --web-pin $runPin
if ($LASTEXITCODE -ne 0) { throw 'CPU 跨端对照失败' }
python -B "$sample/compare.py" @pair --mode graphics --windows "$win/d3d" --windows-pin $winD3dPin --web-build "$root/gl" --web "$root/window" --web-pin $windowPin
if ($LASTEXITCODE -ne 0) { throw '图形跨端对照失败' }
~~~

每次先重放两侧原始记录。脚本比对两版 Game.cs、无 VM 对照、文件适配源码和实际切片所在的纹理记录。两平台有独立的目录和发布标识。四组共同用例共比较 16 次回调对应的绘制，图形组还逐字节比较 16 对 RGBA8 回读。V05 的 2 × 2 纹理全红，颜色一致无法单独证明相邻纹理坐标取样正确。

## 判据

- 两代 Runtime，每代三帧，重建服务、资源挂载和语言路由，拒绝上一代的完成票据。帧 1 和 2 提交 Halo 属性，完成回调在下一帧携带读回值。第一帧不绘制。帧 2、3 各提交一条 World DirectDraw。CPU 组逐次核对纹理 0xc300000000000012、localId 7、左上角红色切片和 RGBA。基线两次 alpha 为 64、255，TargetOpacity 从 0.25f 改为 0.50f 后为 128、255。
- 图形组要求有窗口的 Chrome、可识别的硬件 WebGL2 后端、64 × 32 真实画布和递增 RAF，并持续检查画布与上下文身份。每轮读取四张完整的 8192 字节 RGBA8 图，逐字节检查左上 16 × 16 红色和其余不透明黑色。另验 First、提交、呈现、队列完成值和两代清理。CPU 的 device 为 0，图形队列必须有独立的非零设备号。
- 独立运行只需对应构建的 built.json、inputs.json 和两个 publish-*/wwwroot 树，以及本目录的运行脚本。复核启动记录还要保留相应运行目录。完整构建包含 archived-source、archived-sdk 或发布输入时，检查其记录的文件与摘要。CPU 用例和图形构建不能证明浏览器已运行。即使桌面图形通过，也不涵盖移动端、物理上屏时刻、设备丢失恢复、性能或 TEST-010-13 验收。
