# 审查探针复跑说明

[证据与判断](../evidence.md) · [架构结论](../README.md)

这些测试保留 `639675f` 的观察结果，**部分断言要求复现错误**。脚本返回 0 表示重现了相应对照，不能作为发布合格结论。修复后应将正反条件翻转并移入对应正式测试。示例中的输入位置可替换。使用干净的同版源、可信工程与本机独立工具副本，输出必须是新的仓外目录。共享 GPU 和设备按[协作规程](../../../docs/engineering/COLLABORATION.md)分时使用。无需连接个人账号、真实付费系统或在线模型。

## 1. 桌面与 Agent 提案

在仓库根以 Windows x64、PowerShell 和 Python 3.11+ 执行。[开发工程](../../../tests/refactor/consumer/sourcekit/README.md)提供 `StarlightCode`，也可使用[体验包](../../../tests/refactor/consumer/lab/README.md)中同名目录。`--kit` 指向有 `Counter.csproj`、`sdk` 和 `project` 的目录。`--dotnet` 使用独立的 .NET 10 SDK 根，内含 `dotnet.exe`。各可选项互相独立。

~~~powershell
$p = 'reports/architecture-639675f/probes'
$kit = 'E:/audit/input/StarlightCode'
$net = 'E:/audit/tools/dotnet10'
$out = 'E:/audit/results/new-run'
python -B -X utf8 "$p/replay.py" --kit $kit --dotnet $net --out $out
~~~

完整复验另选一个新输出目录。`--installed` 指向已解压并含 `nova.py` 的 V05 SDK。`--extractor` 使用独立的 .NET 11 SDK 或已配置的本地 .NET 11 安装，供 [Roslyn 提取器](../../../tools/binding_generator/managed/ExportDeclarations.csproj)使用。`--presentation` 需要微软雅黑 UI 与随包原生库。`--gpu` 要求可用的 D3D12 设备和 Windows 会话，打开隐藏测试窗口，注入的是该窗口的消息。预留约 1 GB 仓外空间存放重复回放、编译产物和日志。

~~~powershell
python -B -X utf8 "$p/replay.py" --kit $kit --dotnet $net --out 'E:/audit/results/full' --installed 'E:/audit/input/v05' --extractor 'C:/Program Files/dotnet' --presentation --gpu
~~~

| 范围 | 实际动作 | 输出相对路径 |
| --- | --- | --- |
| 默认 | [Review.cs](Review.cs) 复用随包 Cards 和公开框架，测试放置、同源多局、提交前后、换关、分配。[seed.py](seed.py) 检查实际包内原文 | `core.log`，`seeds.log`，`pack/` |
| 默认 | [cases.py](cases.py) 生成五对固定的离线工程。[study.py](study.py) 核对[规范化提案](proposals.jsonl)与预设 | `cases/protocol.json`，`cases/manifest.json`，`score.log` |
| `--installed` | 检查 SDK、两个初始模板、Windows 内容导出和跨规格反例 | `sdk.log`，`init-*.log`，`export-*.log`，`cross.log` |
| `--extractor` | [typed.py](typed.py) 构建 [Mover](mover/Mover.cs) 与[独立应用](mover/Program.cs)，先用随包库，再仅换读取库 | `shipped.log`，`matched.log`，`mover/binaries.json` |
| `--presentation` | [中文与合成](TextProbe.cs) 两种宽度组合，[特效](EffectProbe.cs) 两种种子顺序 | `labels.log`，`labels3.log`，`effects.log`，`reverse.log` |
| `--gpu` | 先编译未改动的原始游戏运行六对回放。另编带 [View.cs](View.cs) 的测试副本，比较 F5/F6、后续模板修改与两种画序 | `replay.log`，`pixels/diff.json`，`view.log`，`live/*.rgba` |

`commands.json` 逐步记录命令与退出码，`inputs.json` 记录输入摘要。交叉构建和初次自有类型读取预期各返回 2，分别伴随 `identity_mismatch` 与 `catalog_digest_mismatch`。B 题 F5 会把预期的 `reload_scope` 写入 `view.err`。首版收集器曾把 V05 的失败码按 1 处理，已按实际 CLI 修正为 2，保留错误种类检查。其余阶段失败先查看同名 `.log` 和 `.err`。

快速复核五对提案既不调用模型，也不需要显卡。两组同一题的四个决策字段相同，回放只执行一份等价修改。文件数来自自报，未保存整份回答或系统级读取记录。重新招募或重新发题是另一批实验，不能用重新打分充当新样本。

~~~powershell
python -B -X utf8 "$p/cases.py" $kit 'E:/audit/results/cases-only'
python -B -X utf8 "$p/study.py" 'E:/audit/results/cases-only' "$p/proposals.jsonl"
~~~

## 2. Python 编辑规模

仅需仓库和 Python，无需 C# 工程。按 0、100、1,000、4,000 个无关模板测试，另测数量上限和失败恢复。每次计时外单独统计调用，输出 `preflight.json`、各规模的计时、`results.json` 与 `SHA256SUMS`。对比确定性部分，勿把本机耗时当作发布预算。

~~~powershell
python -B -X utf8 "$p/scale.py" --repo . --out 'E:/audit/results/scale' --sizes 0 100 1000 4000 --repeats 5
~~~

## 3. Web 更新尝试记录

使用 [RFPORT-04 工具目录](../../../tests/refactor/targets/web/README.md)，含 `dotnet/`、wasm-tools、browser-wasm 运行包和 `feed/`。使用项目测试签发器新建材料。无头 Chrome、临时配置、随机本地回环端口。只对临时站点的一次尝试记录注入主动中止，不占满磁盘，不操作已有浏览器。首次实验因清理顺序导致连接关闭报错，定版先处理服务退出。最终三轮均复现，临时配置均移除。

~~~powershell
python -B -X utf8 "$p/web_signed.py" --root . --kit 'E:/audit/tools/web' --chrome 'C:/Program Files/Google/Chrome/Application/chrome.exe' --out 'E:/audit/results/indexed-db'
~~~

检查 `result.json` 中 `rows.abort.before`、`writes`、`receipt` 和 `after`，以及全部七次启动的版本选择。签发材料、浏览器进程及会话会变化，复验看选择与业务结果。合成站点、早期 Node 对照和桌面 Web 的结果不能互相代签。

## 4. 指纹与解释边界

下表记录本次实物摘要，供定位来源。输入换行、设备、字体、签发与编译环境变化时，先重查具体行为。每个试验只覆盖对应路径。探针不包含 .NET 安装、商业字体、产品密钥或下载器。

| 对象 | SHA-256 |
| --- | --- |
| StarlightLab.zip | `6c9f63e3dfba1c8c20c7c37f285dee62171234e349d7423f067d81bcce63c4a6` |
| Windows 与 Web 的 V05 SDK ZIP | `9f05027e664290538e0e11bcb888c7b8ef860da52e8b6c18cf62f2f35c7c210d` |
| 五题预设 | `78691d9bbd17a8ae8e5ce799c7b0e560c13fc73e069bd34c89da578ea1f795f5` |
| 五对工程输入清单 | `bd30b1301caac365fcc2b814ad3f056112bd7da1ecb1c96959625c94f9b41cd8` |
| 六对回放的 diff.json | `81db999781e7b83fd2aace154815df52f8fabc108383d139f5e7cff9752f3621` |
| 画序与 F5/F6 记录 view.log | `fcb53bfcdafd885e47230b4337f87b3ebee77cf9fcf1b351c38c13261cb3c335` |
| 编辑规模确定性结果 | `925ed1dad3a71e1625fc17b3dd82f0589a09214585e3d67003be6c6ea63f4f8a` |
| 完整 Web 集成复验 result.json | `575290fd75099163866343f7c1443cd4aae055b6ed9d8a96687fc5599bb94a80` |

两关短跑、原生列表边界、迁移分类反事实来自独立专项复核。上述命令不执行这三项。两关样本是证明“借用旧类型也能运行”的对照，正式的自有声明实验在 `--extractor` 路径。原生列表输入见[触底用例](../../../tests/refactor/ui/controls/cases.hpp)。迁移依据见[原分类器](../../../tests/library/audit/inventory_legacy_callers.py)及[退役复核](../../../tests/library/audit/check_legacy_retirement_plan.py)。
