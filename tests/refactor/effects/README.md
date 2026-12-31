# RFFX-01 · 原生发射器与实例时钟

本目录验证 [TEST-011-09](../../../specs/011-refactor/contracts/presentation.md) 的 CPU 模拟部分。游戏决定是否发奖、何时播放、选择哪个时钟。服务批量准备和推进发射器，交出一份可重复读取的局部粒子快照。宿主持有纹理资源，负责把快照放到世界视口或 UI 的有序插槽。原生消费者可以单独使用服务。

## 从资产到实例

- 原生工程通过 `find_package(NovaEffects CONFIG REQUIRED)` 链接 `Nova::Effects`，仅引入 [nova/effects.h](../../../engine/vfx/library/public/nova/effects.h)。Windows x64 的导入库和运行库分别在安装前缀的 `lib/NovaEffects.lib`、`bin/NovaEffects.dll`。运行库随应用交付。CPU 目标私下复用现有发射器、粒子列及 VfxSystem，安装接口不需要编辑器、资产编译器、UI、图形后端或 CLR。
- 使用 C# 时另装 [Nova.Effects](../../../sdk/presentation/vfx/Nova.Effects.cs)，工程导入 `share/NovaEffects/Nova.Effects.props` 并引用已装的 Nova.Assets。`EffectPlan.FromGraph(graph, effectGuid)` 接收已校验的资产图。开发重载可直接读 JSON，发行读取启动包。SDK 保留声明顺序和纹理引用，每次推进、读取各跨一次原生边界。高频读取可向 `Read` 传入复用数组。
- `NovaFxCreate` 接收 ABI 1、非零代次、1 至 64 个发射器和至多 512 条显式依赖，按声明顺序深度优先访问，先执行前置项，共用项只执行一次。依赖只约束顺序。发射器 `localId` 非零且组内唯一。寿命为正整数毫秒，容量为正，组内容量之和至多 65,536。原生 `count` 和 `seed` 均允许完整 uint32 范围。零纹理 GUID 表示无纹理，此时切片必须为零。非零 GUID 配零切片表示整图。
- 创建成功后输入数组可释放，宿主保留 `localId` 到纹理的映射。先准备新实例和所需资源，全部成功再切换并更换代次。失败保留原实例。每个句柄串行使用，参数缓冲互不重叠，最终调用一次 `NovaFxDestroy`。C# 对应 `EffectPlayer` 和 `Dispose`。

## 原生提交与时钟

每个实例由调用方选择世界或 UI 时钟，随 `NovaFxStep` 传入该时钟的增量。一次调用对应一个模拟子步，`tick` 非零且严格递增，允许跳号。正常步长为 1 至 1,000,000 微秒，坐标必须有限。暂停也可发布新 tick，须设 `paused=1` 且增量和事件号均为零，时钟、粒子和随机流保持不变。单纯重画无需提交。

1. 游戏只在成功后提供新的非零 `eventId`。同一代次的成功序号必须严格递增。无事件传零。传入小于或等于已接收最大值的非零序号时，报告 `duplicate=1`，本步仍推进时间，发射请求为零。跨代重放、业务请求和失败重试由游戏负责。
2. 先推进旧粒子，年龄达到寿命即回收，再在步末从锚点发射，出生年龄为零。v1 固定采用 **DropNewest**，只接收各发射器空位能容纳的数量。即使全丢弃也消费事件号。每步逐发射器返回 `requested = accepted + dropped` 及当前 `live`。依赖缺项、重复边或环在创建时拒绝。过时代次、过期 tick、非法输入、容量不足均通过返回码报告。拒绝的提交不消耗 tick 和事件号，修正后可原号重试。
3. `NovaFxRead` 仅接受最新成功报告的代次与 tick。状态数组按执行序排列，粒子数组依次连续存放各状态的 `live` 行。短缓冲拒绝整次复制。已复制内容独立于后续提交及释放。行号仅在本次快照中有效。位置是局部中心，宽高为完整尺寸，颜色为 `0xRRGGBBAA`，年龄为浮点秒。用整数微秒的 `clockUs` 与存活数核对过期边界。

## 复测

在仓库根运行，用新仓外目录替换 `$out`。首两项使用 MSVC v143、CMake 和 Ninja，最后一项另需独占 Windows-CoreCLR、.NET 10 SDK 和 RFTYPE-03 完整产物 `types.json` 及相邻的 `Nova.Types.g.cs`。示例中的工具和输入位置为本机路径。

```powershell
$out = "E:/NovaRefFx01/replay"
python -B tests/refactor/effects/install.py --out "$out/native" --vs-root D:/UnityBuildTools2022 --consumers
python -B tests/refactor/effects/test_install.py --out "$out/negative" --vs-root D:/UnityBuildTools2022
python -B tests/refactor/effects/managed/run.py --out "$out/managed" --native "$out/native/sdk" --dotnet "$env:LOCALAPPDATA/NovaEngine/dotnet-10.0.405/dotnet.exe" --types E:/NovaRefSelection/run2/full/types.json
```

- [原生消费者](native/consumer.cpp) 比较暂停和继续运行的两个实例，同一份快照按两种视口顺序投影到 CPU 缓冲，复读核对重画前后数据。这里只检查颜色和几何，不采样纹理。
- [故障用例](faults/main.cpp) 检查上限及越界、坏依赖、旧事件、短读、细步过期和腾空后重发。保留失败输入，修复后复跑。
- [托管消费者](managed/run.py) 自动安装并移位 C# SDK 与读包器，用四个真实启动包对照原版、换种子、缩容量和先决发射器。两次冷启动应给出相同报告。可额外传入 `--sdk` 指向用 `python -B sdk/presentation/vfx/install.py --prefix <新前缀>` 安装并移动后的前缀。

## 采样和对照

[星光样本](../data/card_fixture.py) 使用发射器 `9007199254740992`、纹理 `c300000000000012` 的切片 7、种子 42、容量 48。成功时出生 12 颗，从出生后再推进 500 毫秒应归零。初始尺寸 8×8，白色，按种子和局部标识采样径向方向，标称速度为每秒 100 个局部单位，随年龄缩小淡出。

[原生方向采样](../../../engine/vfx/emitter.cpp) 将角度约至 ±π/2，以七次和八次多项式近似正弦、余弦。两项截断误差分别受 `(π/2)^9 / 9!`、`(π/2)^10 / 10!` 限制，合成向量误差小于 0.000163。理想圆半径为 12.5 时，初试测到 12.4985646，种子 0 另测到 12.4982799，均超过绝对误差 0.001。保留原有方向算法。原生消费者对本样本每 125 毫秒采样一次，出生点精确比较，后续对理想半径 `r` 的偏差限为 `0.00017 × r + 0.0001`，包含截断与本次投影前的浮点误差。此范围仅用于理想圆比较。同轨迹的分步坐标对照仍用 `0.0001 + 0.000001 × abs(reference)`。同一快照重画、相同输入重放和离散计数均精确比较。

RFLOAD 的等角分布样本继续保留。比较合成器时两端须使用同一份快照，避免把方向采样差异归因于合成。裁剪、中文前景、命中及设备成本分别留给 RFFX-02、RFFX-03，本文结果不用于切换默认实现。
