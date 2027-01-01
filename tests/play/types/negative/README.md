# PLTYPE-02 / PLTYPE-03 双工程构建拒绝与恢复

[验收用例 TEST-012-03](../../../../specs/012-game/spec.md) · [项目安装契约](../../../../specs/012-game/contracts/install.md) · [任务表](../../../../specs/012-game/work.md)

[实测入口](run.py) 先在仓外复制[星潮](../../../../games/authoring/Starfall/nova.project.json)与[星港](../../../../games/authoring/Starport/nova.project.json)，用同一份项目 SDK 分别构建 `preview` 和 `pack`。每次都用[项目生成器](../../../../tools/binding_generator/project_types.py)报告的原始 `build.json` 摘要复验。发生错配时不能从受测目录重新取摘要，否则整个目录被同样自洽的另一套产物替换后会漏报。

## 复跑

在仓库根使用 Python 3.11+、.NET SDK 10.0.405 和[已安装的项目 SDK](../../../../tools/binding_generator/project_sdk.py)。下例给出本机路径，替换为本次受测安装物、安装时记录的 `installPin` 和全新的仓外输出路径。完整 SDK 调用随包的生成器，`--libraries-only` 安装物调用仓库的生成器。[单元测试](test_negative.py) 独立验证判定逻辑。

~~~powershell
python -I -B -S -X utf8 -m unittest discover -s tests/play/types/negative -p "test_*.py" -v
python -I -B -S -X utf8 tests/play/types/negative/run.py `
  --sdk E:/NovaS2-1dc/ProjectSDK2 `
  --sdk-pin 539a60d28175b229fb823e585d44e8ea4074a5109869f95c3067a48fcb3b0d81 `
  --dotnet C:/NovaRFFlowRun/private/dotnet.exe `
  --out E:/NovaS2-TypeQA/r07
~~~

若只改了[场景加载代码](../../../../sdk/packaging/authoring/SceneClient/ProjectScene.cs)，以下命令复用本机上次完整运行的两套星潮类型构建。先用原清单摘要复验，再编译两套消费程序并跑权限差异用例。完整运行已包含该用例。每批会复制并记录共同使用的消费程序和场景加载源，避免构建期间源文件更新影响比较。

~~~powershell
python -I -B -S -X utf8 tests/play/types/negative/run.py `
  --sdk E:/NovaS2-1dc/ProjectSDK2 `
  --sdk-pin 539a60d28175b229fb823e585d44e8ea4074a5109869f95c3067a48fcb3b0d81 `
  --dotnet C:/NovaRFFlowRun/private/dotnet.exe `
  --permissions-only E:/NovaS2-TypeQA/r07/result.json `
  --out E:/NovaS2-TypeQA/replay
~~~

## 拒绝条件

| 故障 | 要求 |
| --- | --- |
| 两个不同的 C# 类声明同一 GUID | `catalog_failed` 给出 GUID 和两份源文件 |
| 保留另一个合法类型，删除预制体要求的类型 | `unknown_type` 精确指向预制体、`/children/0/components/0/type` 和 UTF-8 字节偏移 |
| 声明可导出的结构体，无法作为场景组件构造 | `factory_failed` 给出缺工厂的类型名和 GUID |
| 只保留有参构造函数 | `compilation_failed` 包含 `ProjectFactory.g.cs`、组件名和 `CS0310` |
| 把失败的构建指向上次可用目录 | `output_exists` 且原目录文件集合与内容均不变 |
| 删除项目工厂或类型库，只交换另一游戏的工厂、类型库、资源读取库或场景适配库，只交换另一档的两个读取库之一 | 每例仅一份 DLL 不同，`--verify --pin` 返回 `file_mismatch` 和具体路径 |
| 整体换成另一游戏或另一档的有效构建 | `receipt_mismatch` 指向被替换的 `build.json` |

每作运行五项构建拒绝。每作每档运行八项单文件拒绝和两项整包拒绝。错误必须退出 2，失败构建不得产出新目录。脚本保留所有注入输入、命令及标准输出，原始项目和 SDK 结束时再次核对。

## 类型和字段相同，只有权限变化

星潮普通版和只读版具有相同的类型 GUID、字段号、字段名和预制体，声明目录仅差 `update`。在两个方向分别替换一份 DLL，先看交付清单，再让 C# 消费程序独立加载错配库。首帧前必须拒绝，场景未激活，实例和代次均未建立。换回配套文件后在同一路径重启，核对两次实例值和位移。

| 更换的 DLL | 预期运行时错误 |
| --- | --- |
| `Game.Types.dll` | `types_digest_mismatch`，位置为 `Game.Types.dll` 的 `/Catalog/Digest` |
| `Game.Factory.dll` | `factory_digest_mismatch` |
| `Nova.Assets.dll` | `catalog_digest_mismatch`，位置为 `nova.project.json` 的 `/declarations/sha256` |
| `Nova.SceneAssets.dll` | `adapter_digest_mismatch`，位置为 `Nova.SceneAssets.dll` 的 `/Nova.Catalog` |

另在同一进程依次尝试匹配、错配、再匹配的项目目录。错配必须保留原世界、帧、代次、实例、声明和字段，恢复后代次只增加一次。证据在 `Starfall/swap/writable` 与 `Starfall/swap/readonly`。

## 正例和对照

- 两作原始构建及 [C# 消费程序](../consumer/Probe.csproj) 在故障注入前准备好。故障发生后先启动保留的旧程序，再修复构造函数并重新构建。四套修复结果各自与原始清单摘要相同，场景内容版本和逐实例数据一致。发行档通过 [REF 打包](../../../../tools/asset_baker/nova_baker/ref_delivery.py)独立读取 `delivery`，核对内容摘要及按 GUID 编排的文件路径。
- 发行档按[项目 SDK 的封包约定](../../../../tools/binding_generator/project_sdk.py)从已固定的 `build.json` 读取 `files["bin/Game.Factory.dll"]` 作为 `buildId`，逐一核对构建目录和[安装目录](../../../../sdk/packaging/authoring/SceneClient/Program.cs)中的工厂文件。用整份构建清单的摘要冒充工厂标识，读取器必须在 `/buildId` 拒绝，代次保持 0。换回正确标识后在同一进程加载。
- 星潮仅去掉 `Thruster.speed` 的 `update`，仍应读到两个速度 40、半秒位移 20 的实例和声明默认值 15。原权限下放置 16 可从 40 规划到 80 并逐字节恢复。删权限后，[放置补丁](../../../../tools/asset_baker/nova_baker/placement_patch.py)和[恢复操作](../../../../tools/asset_baker/nova_baker/placement_edit.py)仍能读取已存在的 80。新增覆盖、改写覆盖、删除覆盖均应在 `address.field` 返回 `read_only`，输入保持不变。
- 星港的两个按钮均为宽度 378，放置 16 和 17 各自保留状态 0 和 2。

输出的 `commands.jsonl` 记录每次生成与校验，`result.json` 汇总两作诊断、清单、权限和场景读数。每作的 `original`、`previous`、`mixed`、`reopen`、`repaired` 分别保存原始类型构建、旧消费程序与包、错库副本、故障后旧版读取、修复后重建与读取。这里的删声明与缺 DLL 只覆盖构建和交付检查，真实 ILLink 裁剪另见[测量用例](../measurement/run.py)。验证范围限于本机无窗口进程和内存中的资产编辑候选。

## 本机记录

2026-12-31，负责人 `s2-typeqa`，基线 `1dcaa0d` 加当次工作区。Windows 10 19045 x64、Python 3.15.3、.NET SDK 10.0.405。八项判定测试通过。原始记录保存在仓外。

| 批次 | 验证内容 | 结果文件 SHA-256 |
| --- | --- | --- |
| `r07` 采用上列 SDK2 | 89 条命令，31 次成功、40 次单库拒绝、8 次整包拒绝、10 次构建拒绝。两作双档故障后旧版均能加载。重建后的清单、内容版本和实例数据一致。同 GUID 双向错库、改权、恢复及只读字段三种写入全部重测 | `b49f34d4e3b9db265335b9946dff5676ae5f54932382974f6fcacf0d52dea007` |
| `r05` 旧版对照 | 两作双档 81 条命令，31 次成功、50 次预期拒绝。封包时误用清单摘要，修正见下文 | `69b5cb4689428ab271724ed3ac1e11c6db6815a20565e649e3dc3d2d27827082` |
| `r06` | 场景加载代码修复后按 `r05` 原摘要重验。四次成功校验、八次错库拒绝。运行时八次错库均在首帧前拒绝，逐一换回后恢复。两个方向切换项目的代次均为 1 → 1 → 2 | `186938aa0a9c549540c6921a5ad14a4e7665518b88f8682dac2ae9a497c9b4f8` |

`r07` 的四份类型构建与独立签发目录 `E:/NovaS2-1dc/types2` 共 72 个文件逐字节相同。用签发方的原始回执摘要调用安装版 `--delivery` 重新封装，每作四份文件都与测试产物相同。两作原版和重建版共四次用构建清单摘要冒充工厂标识，均在 `catalog.json` 的 `/buildId` 拒绝。同进程换回正确标识后，首次加载成功、代次为 1。完整记录位于 `E:/NovaS2-TypeQA/` 下的 `r07-cross.json`、`r07-delivery/summary.json` 和 `r07-audit.json`。

| SDK2 工程 | `buildId`，工厂 SHA-256 | `contentRevision`，`delivery/catalog.json` 的 SHA-256 |
| --- | --- | --- |
| 星潮 | `6bd2ca15ecf64bc4ffb6e76046f1a53ae26963332a97f52e722388cb70cece2f` | `c8658d9b230163ab6dacdf6ad44ecc7d10f8d6c0fa29bb0a2dafd265577d04d1` |
| 星港 | `3e403f8b82511e2db83b186bd909df982779562ce3217671a61d4e62c3233d76` | `156f4a9d6be804adcf8d9b81ab9cf2a798f3dd9bbcb3a2c6dc8e611f91d8f51f` |

`r05` 与 `r06` 使用安装物 `f633eafc…`。`r05` 冻结的消费程序早于同 GUID 权限修复，封包和读取两端还曾同时误用整份清单摘要作为 `buildId`。用同一安装物的 `--delivery` 重新封装两份原始发行构建后，旧内容包与正确工厂标识、正确内容包与旧标识均在 `/buildId` 拒绝。正确组合恢复成功，见 `E:/NovaS2-TypeQA/factory-id/summary.json`。
