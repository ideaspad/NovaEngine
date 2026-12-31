# RFLOAD-02　右卡局部预览

[预览契约](../../../../specs/011-refactor/contracts/preview.md) · [源工程和首次打开](../README.md) · [任务表](../../../../specs/011-refactor/work.md)

## 独立复测

使用 Windows x64、Python 3.11+、.NET SDK 10、MSVC、CMake 和 Ninja。保留 RFBASE-01 同轮 a07 的 kit、src、windows/sdk 与 sdk.json，以及 RFTYPE-03 完整 types.json 旁的 Nova.Types.g.cs。按[协作流程](../../../../docs/engineering/COLLABORATION.md)先登记新仓外目录。驱动运行期间独占 `Windows-CoreCLR`、`Windows-D3D12`、`device:gpu-10de-24c9`、`device:gpu-01`，自行复测时按实际设备核对。

```powershell
$test = "tests/refactor/load/windows"
$dotnet = "$env:LOCALAPPDATA/NovaEngine/dotnet-10.0.405/dotnet.exe"
$sdk = "E:/NovaRFGame-RFBASE-01/a07/windows/sdk"
$pin = "6dadc5dace0c758f4a94ab627c34290456558be7cbb801aec2ecd15ae3f031f4"
$types = "E:/NovaRefSelection/run2/full/types.json"
$build = "E:/NovaLoadCheck02/build"
$run = "E:/NovaLoadCheck02/drive"
python -B -X utf8 "$test/build.py" --out $build --dotnet $dotnet --sdk $sdk --sdk-pin $pin --types $types
$buildPin = (Get-FileHash -LiteralPath "$build/report.json").Hash.ToLowerInvariant()
python -B -X utf8 "$test/drive.py" --build $build --pin $buildPin --types $types --out $run
$runPin = (Get-FileHash -LiteralPath "$run/summary.json").Hash.ToLowerInvariant()
python -B -X utf8 "$test/inspect_frame.py" $run --pin $runPin
$frame = (Get-Content -Raw -Encoding utf8 "$run/summary.json" | ConvertFrom-Json).frames
python -B -X utf8 "$test/inspect_frame.py" $run --pin $runPin --point $frame 680 258
```

[构建脚本](build.py)只在准备时运行。换机复核已有结果时用独立留存的摘要核对 `report.json`、`summary.json`。不要从待检文件重新生成可信摘要。[驱动](drive.py)把程序和运行时移到独立目录，另建冻结的 `project/` 和可编辑的 `work/`。游戏只收到后者的根路径，使用自有屏外窗口的定向消息。启动与实时编辑都不依赖内容包或导入缓存。

## 一次请求的边界

1. [入口](native_main.cpp)逐行接收 `序号 动作 [x y]`，从 `1 OPEN` 到 `CLOSE`。中间可用 `DOWN x y`、`UP x y`、`TICK`、`RELOAD`。每次重载都显式选择右卡，包含 UI 的 17 号挂点和项目绑定的 Scene 17 号挂点。两份来源互相独立。共享数据 Health 和点击计数继续使用，左卡保留原实例、粒子池、源快照和第 1 代身份。
2. [加载器](../../../../engine/bridges/resources/PreviewLoader.cs)首次读取 11 件。重载按这两个根的传递依赖读取 10 件，包含三份基线、原图和侧车，跳过无关 Health。未变字节及摘要复用，内存中仍校验整图。开帧前复核同一请求和读集。扩大的依赖范围、结构变化或一槽需共存不同图像时须另行完整打开。
3. [游戏](Game.cs)经原版 GameHost 回调运行。[卡片](../CardGame.cs)用上次呈现的布局处理输入，绘制本帧待验证的四张精灵。[设备桥](preview_surface.cpp)从内存解码 PNG，切片 7 绑定槽 0。仅在提交、设备读回和呈现全部成功后确认预览，取消被替换实例的旧手势。旧释放仍消耗，不派发第二次点击。
4. [特效](../PreviewBurst.cs)按卡片代次和请求序号派发实际成功事件。每池首次使用后，后续唯一请求采用 125 ms 固定步长。种子映射到初相角，记录真实 VfxPool 接收数、丢弃数、存活数和到期数。当前画面对照只含卡面和剑。粒子像素、独立模板刷新后的新建实例及发行包同源对照留给后续验证。

## 判定方法

- 每条非关闭请求对齐 `events.jsonl` 中的 RF_GAME、RF_FRAME、RF_REPLY 和 `commands.jsonl`。分别检查 `inputFrame/inputLayout`、`drawLayout`、`layout`。结合 `saves.jsonl` 的原始替换字节复原各版工程。保留 `readbacks/<帧号>.rgba` 供[独立复核](inspect_frame.py)逐帧检查实际画面和绑定。
- 初始工程去掉右剑覆盖。宽度 80 改 120 后，(760,270) 由未命中转为命中，(780,270) 始终未命中。Scene 补回右剑透明度 0.5 后，(680,258) 的贡献包含剑 1017。用根 GUID、放置链 17/4、节点 9、组件 11、字段 2 定位，UI 17 仍为 1。把发射量 12 改为 8 后，再次点击应左 12 右 8。
- 注入半写 JSON、切片 8、空面板、`STALE`、`FAIL_UPLOAD` 和 `FAIL_PRESENT`。空面板是合法布局，但不满足该示例固定四张正面积精灵的条件，预检要指明源字段。迟到用第二次捕获取代第一请求。上传故障少报一个字节，呈现故障在提交前拒绝。拒绝后检查旧视图仍可交互，未提交帧不得有图像。受控拒绝不覆盖设备丢失恢复。
- 用同一时钟的 `(presentQpc - savedQpc) / qpcFrequency` 求从保存到首个正确呈现回执的秒数。故障注入与干净保存分开统计。发射量改变的呈现回执只证明新代次出现，仍须随后成功点击验证发射。本测试未测显示器扫描延迟或其他平台。
