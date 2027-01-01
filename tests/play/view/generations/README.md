# PLVIEW-04 · 效果换代与多视口读取

[表现契约](../../../../specs/012-game/contracts/view.md) · [E4 原始探针](../../../../reports/architecture-639675f/probes/EffectProbe.cs) · [C# 接口](../../../../sdk/presentation/vfx/Nova.Effects.cs) · [CPU 对照](Program.cs)

## 游戏侧迁移

新建、重开和仅改种子都用 `new EffectPlayer(plan)`。同一份已加载的托管 SDK 为自动创建的实例分配互不相同的非零代次，允许跳号。先准备好候选及其资源，在安全点换入。准备失败时丢弃候选，继续使用原播放器。切换后旧视口可继续持有已经复制的快照，结束使用旧播放器后调用 `Dispose()`。

每个模拟组在每个子步只推进一次。把同一次 `Step` 的返回值交给各视口，或只复制一次快照后共享。

~~~csharp
using var player = new EffectPlayer(plan);
var report = player.Step(tick, deltaUs, eventId, x, y);
var frame = player.Read(report);
// 重绘时直接使用 frame。需要独立的可复用存储时再读一次。
player.Read(report, states, particles);
~~~

- `states` 和 `particles` 分别至少包含 `plan.Emitters.Count` 和 `report.Live` 个元素。下一次成功推进后，旧报告失效，已复制的快照不变。跨线程或跨帧呈现时先取得快照。
- 原有 `new EffectPlayer(plan, generation)` 继续支持外部编号。外部调用方仍负责更换编号。手工编号可能与自动序列重合，异步回调须校验当前实例并保留原始报告。不要只根据代次数值接收回调。
- `EffectReport` 的五个公开字段仍可用于 JSON 记录和相等比较。两个值相等的报告可能来自不同的播放器。两种 `Read` 都只接受本实例最新一次成功推进发出的原始报告或其值副本。旧实例、过期 tick、手工重建与反序列化的报告会抛出 `EffectException`，状态为 `Stale`。读取已释放的播放器会抛出 `ObjectDisposedException`。
- 托管报告增加了私有来源信息。同步重建托管 SDK 和游戏，避免把托管结构的内存映像用作文件格式。原生 [ABI 1](../../../../engine/vfx/library/public/nova/effects.h) 不变。

## Windows x64 复跑

使用 .NET 10、已经安装的 [NovaEffects 原生库](../../../../engine/vfx/library/CMakeLists.txt) 和同一项目的类型产物。在仓库根执行，输出目录须为新的仓外目录。

~~~powershell
python -I -B -S -X utf8 tests/play/view/generations/run.py `
    --dotnet C:/NovaRFFlowRun/private/dotnet.exe `
    --native E:/NovaS2-FxRun/replay01/native `
    --types E:/NovaS2-1dc/types3/preview-Starfall `
    --out E:/NovaS3-VfxCs/replay-preview
~~~

将 `preview-Starfall` 换为 `pack-Starfall` 并更换输出目录即可测发行档。默认通过 [安装脚本](../../../../sdk/presentation/vfx/install.py) 使用当前 SDK 源码。浅克隆缺少旧提交时用 `--legacy` 传入归档的 `1dcaa0d` 版 `Nova.Effects.cs`，驱动核对文件摘要。

验证已交付的程序集时，把 `--types` 指向含 `client/` 和 `session.json` 的项目目录，追加 `--managed` 指向对应的 `Nova.Effects.dll`。驱动核对其同目录 `presentation.json` 中的会话、资产库、场景库和效果库摘要。两案两档可按下列方式复跑。

~~~powershell
$root = 'E:/NovaS3-typefactory/candidate2'
foreach ($profile in 'preview-Starfall','pack-Starfall','preview-Starport','pack-Starport') {
    python -I -B -S -X utf8 tests/play/view/generations/run.py `
        --dotnet C:/NovaRFFlowRun/private/dotnet.exe `
        --native E:/NovaS2-FxRun/replay01/native `
        --types "$root/$profile" --managed "$root/presentation/$profile/Nova.Effects.dll" `
        --out "E:/NovaS3-VfxCs/replay-candidate2/$profile"
    if ($LASTEXITCODE) { throw $profile }
}
~~~

`summary.json` 保留输入摘要与两次测量。`before` 在固定代次 17、tick 3、126,000 微秒和 12 个存活粒子下，验证种子 42 换成 43 时，原始反例能错误读取新轨迹。`after` 使用同一份原生 DLL，核对两种读取的 `Stale`、坏候选恢复、两视口逐粒子一致、暂停重绘、重复事件和 501 毫秒后归零。另测 32 个并发构造的自动代次。这里验证的是 CPU 模拟和读取，画面、可见呈现及移动设备另行验收。

2027-01-01 本机使用 .NET SDK 10.0.405、运行时 10.0.16 复核第二版候选。两案两档配对后，四组观测结果一致。固定 `--types` 并将 `--managed` 依次指向其余三份程序集，12 个错配均由测试驱动在构建前拒绝。每次错配使用新的输出位置，预期进程失败、日志包含 `managed effect and project do not match` 且输出目录未创建。播放器的运行时拒绝结果另见 `after.reused.collision` 和 `after.automatic.collision` 中的 `snapshot`、`buffered` 两项。
