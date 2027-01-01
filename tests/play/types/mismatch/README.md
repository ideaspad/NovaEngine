# PLTYPE-01 · 错配读取库与恢复

[任务与判据](../../../../specs/012-game/work.md) · [TEST-012-03](../../../../specs/012-game/spec.md) · [E1 原记录](../../../../reports/architecture-639675f/evidence.md#e1)

用 [原探针](../../../../reports/architecture-639675f/probes/typed.py) 构建独立控制台应用 MeadowGame。项目使用自己的 [Mover](../../../../reports/architecture-639675f/probes/mover/Mover.cs) 和 [Program](../../../../reports/architecture-639675f/probes/mover/Program.cs)。只替换仓外测试副本中的 `Nova.Assets.dll`，检查错库是否在构造 Mover 前被拒绝，再恢复配套库并实际加载、改值、修复。本项只覆盖开发源加载，未验收双游戏自动生成工厂、发行裁剪、窗口或设备。

## 复跑

使用 Windows x64、Python 3.11+、应用 SDK .NET 10 和提取器 SDK .NET 11。在仓库根执行。将 `--kit` 指向从[原体验包](../../../../reports/architecture-639675f/probes/README.md) 解压的 `StarlightCode`，将两个 SDK 参数指向各自的 `dotnet.exe`。脚本会先核对原探针、两份 C# 源、四个随包 DLL 和示例类型目录。输出须为仓库、工具及输入目录以外的新目录。每次重跑更换 `--out`。

~~~powershell
python -B -X utf8 -m unittest discover -s tests/play/types/mismatch -p "test_*.py" -v
python -B -X utf8 tests/play/types/mismatch/run.py `
  --kit C:/NovaFlowLabPack-d39060c2/lab01/StarlightLab/StarlightCode `
  --dotnet C:/NovaRFFlowRun/private/dotnet.exe `
  --extractor "C:/Program Files/dotnet/dotnet.exe" `
  --out E:/NovaS2-E1/r02
~~~

[单元测试](test_mismatch.py) 用合成记录检查判定器，包括错误位置不符、拒绝前已构造、缺少正例、错误恢复和两组同时缺少 DLL。[实测入口](run.py) 独立构建两轮，结果分别放在 `original/` 和 `counted/`。第一轮完整保留原始应用与组件。第二轮只在仓外的 Mover 源副本中增加构造器，每次进入向标准错误打印一行 `Meadow.Mover.ctor`。两轮间只有 `Game.Types.dll` 变化，脚本逐项比较声明、错误、实例状态和快照。每轮内部的换库则要求其余五个 DLL 逐字节一致。

## 实测与复查

2026-12-31，负责人 `s2-e1`，基线 `1dcaa0d` 加 S1 工作区，仓外记录 `E:/NovaS2-E1/r02/`。Windows 10 19045 x64，Python 3.15.3，应用 SDK 10.0.405、运行时 10.0.16，提取 SDK 11.0.101、运行时 11.0.1。MeadowGame 1.0.0，五项引用均为 1.0.0.0。上列命令均退出 0，单元测试 9/9。两轮各 12 条子命令均符合预期。

| 阶段 | 退出码 | 计数轮 Mover 构造次数 | 观察 |
| --- | --- | --- | --- |
| `shipped` | 2 | 0 | 旧库在 `nova.project.json` 的 `/declarations/sha256` 返回 `catalog_digest_mismatch`，无活动实例 |
| `matched` | 0 | 4 | 单次启动依次读取速度 4、8、−1、6 和省略字段，半秒位移为 2、4、4、3 和 0.75 |
| `rollback` | 2 | 0 | 在配套目录换回旧库，重启复现相同错误，场景输入不变 |
| `restored` | 0 | 4 | 在同一目录换回配套库，用同一启动命令恢复，五步记录与 `matched` 逐条相同 |
| `bounds` | 0 | 3 | 0 与 20 得到 0 与 10，21 被拒仍保留 20 与 10，修复为 6 得 3 |

类型目录版本均为 1。示例摘要为 `78940a00adbb5d51a612ef85c7b8e723a7eb34e3a7e66eb3cdc6e0f830c77ab8`，Meadow 为 `d11cb191dbcd065f59c7fa8d699a919abd5af229fb84564da351066b1a42e46f`。字段 `d639000000000001/1` 对应 `Meadow.Mover.Speed`，源名 `speed`，类型 `float32`，范围 0 到 20，默认 1.5，权限为 `create`、`prefab`、`read`。−1 与 21 都在 `assets/meadow.json` 的 `/children/0/components/0/fields/speed` 返回 `field_out_of_range`，原实例仍存活。省略字段的值来自目录默认值。

根目录的 `inputs.json`、`versions.json` 保存输入与工具身份。每轮的 `commands.json` 记录工作目录、参数和退出码，按表中阶段查看同名 `.log` 与 `.err`。比对 `mover/binaries.json` 中的 `MeadowGame`、`Game.Types`、`Nova.Language`、`Nova.Scene` 和 `Nova.SceneAssets`。原始轮该清单与历史 E1 归档同为 `130763b6136637f2de83a70661e4cf9bd582a450b8d4fd387257c8e1c06eb2c3`。本次 `result.json` 的 SHA-256 为 `ca5b1bd42938102f80cfc84ca1f1be3e9e62730b62fe00f82a2cabdb5e363b84`。复验以当前批次同轮对照为准。
