# PLVIEW-04 星潮徽章到账后的星光

[表现契约](../../../../specs/012-game/contracts/view.md) · [单局循环](../../loop/flight/README.md) · [代次与报告](../generations/README.md) · [到账与恢复](../../../../specs/012-game/contracts/recovery.md)

[BadgeFeedback](BadgeFeedback.cs) 是星潮的表现组件。[整局验收](FlightTrial.cs)驱动真实的机库、战斗、HUD 和原生粒子，到账结果由固定测试回执提供。它只验证 CPU 命令和状态。真实账本、窗口显示、GPU 回读和设备验收另行取证。

## 游戏侧接入

- 每个游戏会话持有一份 `Live.BadgeFeedback`，在游戏线程使用并随会话释放。提交申请时记下 `fx.Generation`。成功到账后将原代次、账本的正整数序号和到账状态传给 `fx.Receive(owner, serial, credited)`。接口沿用单调递增的事件序号，重复或更早的序号不会再发射。仅胜利、待核对和拒绝都不能当作到账。
- 结算后战斗停在第 25 秒。表现时钟仍可走。每个表现子步调用一次 `fx.Advance(++step, elapsedUs, paused)`，步号从 1 开始，非暂停步长最多 1 秒。一个子步至多处理一个排队事件。暂停或零步长保留待发事件。重复子步返回 `Advanced == false`，不累加请求。统计时按代次与子步读取，避免重复累计同一快照。
- 胜利面板绘制完成后调用 `fx.Overlay(ref frame)`，或用 `fx.Draw(ref frame, view)` 投影到另一视口。绘制只读同一份 `fx.Snapshot`。在 960 × 540 设计坐标中，锚点 (712, 171) 对齐胜利面板右侧的星标。使用[原工程](../../../../games/Starfall/nova.project.json)的 `spark` 纹理槽 5，命令标签从 3500 开始。出生时十二颗星重叠，约 125 毫秒后分离。绘制命令数不能直接用作实际可见亮点数。
- `fx.Last` 返回表现时钟、原始事件号、请求数、实发数、粒子池丢弃数和存活数。`fx.LastDraw` 逐视口记录已提交、裁剪、隐藏和绘制预算丢弃。当前精灵接口不能局部裁剪纹理，跨越裁剪边界的四边形整颗剔除。
- `fx.Enabled = false` 清掉排队反馈、隐藏存量，期间新到账不会发射。重新启用不会补发。重开或只换种子时在安全点调用 `fx.Reopen()` 或 `fx.Reopen(seed: 43)`，成功后换代并清空粒子，保留本会话已处理的最大到账序号。坏依赖保留旧播放器。新账本序列使用独立会话。

## 复跑

在仓库根使用 Windows x64 的 MSVC 开发终端、CMake、Ninja、Python 3.11+ 和 .NET SDK 10.0.405。下例的 `--candidate` 为[安装复验](../../loop/install/verify.py)生成的 S3 目录，`--runtime-pin` 取本次安装的外部回执。`--out` 必须是新的仓外目录。

~~~powershell
$out = "E:/NovaS3-FxRun/replay"
cmake -S engine/vfx/library -B "$out/native-build" -G Ninja -DCMAKE_BUILD_TYPE=Release "-DCMAKE_INSTALL_PREFIX=$out/native"
if ($LASTEXITCODE) { throw "configure" }
cmake --build "$out/native-build" --target install --parallel 2
if ($LASTEXITCODE) { throw "install" }
python -I -B -S -X utf8 tests/play/view/feedback/run.py `
    --candidate E:/NovaS3-typefactory/candidate2 `
    --runtime-pin 5ad950ba3d03babfce2c8819ff511aacfbd8ef32e761b7bb18e6d6e41c95d8bd `
    --dotnet C:/NovaRFFlowRun/private/dotnet.exe --native "$out/native" --out "$out/check"
~~~

已有原生安装可从 Python 命令开始，将 `--native` 指向安装前缀。应用目录同时需要原生 `bin/NovaEffects.dll` 和配套的托管 `Nova.Effects.dll`，后者按项目和预览、发行档分别生成。[驱动](run.py)先核对运行时 SDK、会话和表现库，再编译两档。发行进程只从 `catalog.json` 和 `startup.pack` 读游戏内容。仅复测 S2 时将 `--candidate` 与 `--runtime-pin` 两项换为 `--types E:/NovaS2-1dc/types3`，使用安装后的[托管特效源码](../../../../sdk/presentation/vfx/Nova.Effects.cs)与四个项目程序集，覆盖[单独反馈用例](Program.cs)，不含 S3 转场。

## 本机记录

2027-01-01，Windows 10 19045 x64，Python 3.15.3，.NET 10.0.16。结果在 `E:/NovaS3-FxRun/proof 03/summary.json`。原生库位于 `E:/NovaS3-FxRun/native/bin/NovaEffects.dll`。预览和发行各冷启两次，每轮 768 帧，逐帧再重绘一次。四局各暂停、恢复一次，触发四次结算回调。每轮仅两次发射。

| 路线与固定结算回执 | 观测 |
| --- | --- |
| `LRLRLRLR`，8 颗，即时到账 | 第 190 帧发射 12 颗。第 191 帧重复回执请求 0 颗。第 194 帧达到 500 毫秒，全部回收 |
| `LRLRLRRL`，6 颗，拒绝 | 胜利，发射 0 颗 |
| `LRLRLRLL`，7 颗，延迟到账 | 先等待 125 毫秒，旧代回执失效。第 576 帧当前代到账，发射 12 颗。带存活粒子返回机库，旧回执无效 |
| `LRLRLLRL`，5 颗，战斗失败 | 结果面板发射 0 颗 |

`*-flight.jsonl` 逐帧保留输入、场景、帧回执、到账序号、状态和命令摘要。先核对各轮会话、线程和内容版本稳定，再排除这三个运行间允许不同的标识比较其余字段。四轮匹配。另测粒子池容量 5 时实发 5、丢弃 7，原因是 `particle_capacity`。绘制只剩 5 个命令时仍存活 12，另报 `sprite_budget` 丢弃 7。半平面裁剪提交 3、裁掉 9。重试恢复完整画序，旧报告换代后返回 `Stale`。错误 SDK 摘要和跨档替换托管特效库都在编译前被拒绝。
