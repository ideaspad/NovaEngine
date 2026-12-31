# SPEC-010 开发交接

**第一次接手**　先看当前 [工作包](tasks.md) 和 [子项](work.md)。在全新 LIB 基线上，从 [LBBASE-01 仓外消费者](contracts/first-consumer.md)开始，按[登记示例](contracts/dispatch.md)取得精确写权。已有进展时以实时看板和交接证据为准。原有 [CORE 复核](../../reports/core/CORE-FINAL-AUDIT.md)和[平台状态](../../docs/engineering/PRODUCTION_READINESS.md)不证明这套架构已运行。

## 当前交接（2026-12-30 北京时间）

本次基线为 `22c2d9210b00ccef98041f6439591b8ba08c12de` 加共享工作区变更。先看[托管探针](evidence/TASK-010-07.md)和[平台交付](evidence/TASK-010-13.md)末尾的本次记录。中文路径的配置、增量编译与 SDK 搬迁见[原生消费者](evidence/TASK-010-01.md)、[构建回归](evidence/TASK-010-09.md)及[已有工程迁移](contracts/sdk.md)。早期盘符、摘要和设备记录只对应各自批次。

**主机已复验，发布仍受阻。** CMake 3.31.6 普通模式与 4.5.2 中文仓库优化模式各完成 42 步、1,686 个不同的 Python 测试，含库测试 1,401 个。工程检查 14/14 通过。发行模式返回 2。桌面运行、Android 构建、iOS 主机验证和重建历史输入分别留证，不相互代验。

**从本次材料继续。** 本机仓外目录为 `E:/NovaRecheck30`。主机交接包 `SPEC-010-host.zip` 和对应的 `.zip.json` 保存当前源码快照、制品与回放输入。接收时先从交接方独立取得 ZIP 摘要，核对后完整解压到新目录。用 Windows、Python 3.11+ 和 Node 运行下列命令。回放输出写在包外，不启动浏览器或设备。重新执行测试按[主机回归说明](../../ci/library/README.md)准备环境和历史输入。

```powershell
python -B -X utf8 "$bundle/replay.py" --desktop
if ($LASTEXITCODE) { throw '交接材料复验失败' }
python -B -X utf8 "$history/replay.py" --repo .
if ($LASTEXITCODE) { throw '重建的历史输入复验失败' }
```

`$bundle` 与 `$history` 分别为主机包和 `SPEC-010-history.zip` 的解压根，第二条命令从匹配的项目根执行。历史包 SHA-256 为 `b6ac21aca1b41b6363e2dbda573251487c6308406b5586be3f0dd0276dddd52e`，覆盖 9 条 Web 和 5 条 Android 回归。未取得原冻结盘，保留 `originalFrozenBytesVerified=false`。

本机 PowerShell 7 可用 `& 'E:/NovaRecheck30/Use-NovaHost.ps1' -VerifyInputs` 加载现有 .NET 10、编译工具、历史材料和已移出临时目录的 Android SDK、JDK。追加 `-CMake331` 选择 CMake 3.31.6。脚本只设置当前进程，仍依赖本机已有的工具目录。需要复查 APK 签名与原始运行时包时，在主机回放命令后追加 `--android-tools "$env:ANDROID_NDK_HOME" "$env:ANDROID_HOME" "$env:JAVA_HOME" --android-packs 'E:/NovaOff29/and/offline'`。

**下一次有设备时按以下顺序交证。**

1. [LBPORT-03](../../tests/library/managed/ios/README.md) 在 Mac 上用同批源码构建、裁剪并签名 NativeAOT 探针，在 iPhone 和 iPad 验证入口、数组回调、暂停恢复与释放。独立复核通过后再按 [LBSHIP-02](../../ci/library/ios/README.md) 运行正式四包和 Metal 场景。
2. [LBSHIP-04](../../ci/library/android/README.md) 使用本批 8 个 APK，分别验 GLES3、Vulkan 1.1 和同一 Vulkan 包的 1.3 增强档。[LBSHIP-05](../../ci/library/mobile_web/README.md) 复用本批桌面 Web 的 4 个归档，按 Android Chrome、iOS Safari 分开采集会话和截图。两端均可独立推进。新批次目前分别为 0/12、0/8，勿沿用其他摘要下的运行次数。
3. 按[分端交接约束](contracts/dispatch.md)，07 和 13 都关闭后才启动 14 的 LBAUDIT-01 和 LBAUDIT-02。保留旧生产入口、独立签收及退役后的实机复跑要求。看板状态未提前上调。

## 接手时先做什么

1. 按 [仓库入口](../../AGENTS.md)核对当前交接、任务、未提交差异和预约。读 [ADR-0033](../../docs/adr/0033-engine-library.md)、[总纲 §3–5](../../docs/architecture.md)、[公共契约](contracts/README.md)和自己的详设。接口变化先列调用方及影响，沿用已有编号。
2. 在含 `AGENTS.md`、`engine/`、`scripts/` 和 `specs/` 的 NovaEngine 根运行下列只读检查。将工作包、子项、候选写集与实际可用设备对照。看板判断前置，精确写权另按[协作规程](../../docs/engineering/COLLABORATION.md)登记。表格和共享构建入口由集成负责人串行更新。

```powershell
git rev-parse --show-toplevel
git rev-parse HEAD
git status --short --untracked-files=all -- .
git diff --stat -- .
git diff --cached --stat -- .
python -B scripts/agent_claims.py list --legacy
python -B scripts/board.py --phase LIB
```

3. 从[验收表](spec.md)选与包同尾号的 FR 和 TEST，核对[范围](../coverage.md)中对应的 LB 组。先写外部消费者或失败输入，再做最小实现。拟新增路径按包内职责划分，若已有等价实现优先接入。改动共享头、脚本入口或其他包文件前先交接范围。

4. 若看板范围与其他任务重叠，先查[各阶段登记](../../docs/TASKS.md)和[分端细分](work.md#分端写入范围)。`--legacy` 不覆盖所有阶段的任务表。候选写集、任务表状态和本地预约缺一不可。另核对[手工登记的重叠](contracts/dispatch.md#先排除手工登记的重叠)。旧模板、根 CMake、全局交接或其他有主文件仍由原负责人处置。

## 首次交付

**输入**　空应用、两个 Host 实例、独立输出目录、无内容目录。读[生命周期](../../docs/architecture/target/runtime.md)、[装配](../../docs/architecture/target/modules.md)以及 [CMake 构建入口](../../CMakeLists.txt)。以现有 [Runtime2D](../../engine/runtime_2d/runtime_app.cpp) 查找可分离的生命周期逻辑，避免把现有游戏驱动结构直接导出。

**交付物**　LBBASE-01 在 `engine/library/public` 和 `engine/library/src` 分开提供公开头和最小实现，从 `cmake/library/` 独立配置，交付库目标、导出规则和放到仓外构建的消费者测试。先实现创建、启动泵、请求停止、查询清理和释放。首个消费者只依赖公开安装产物。LBBASE-02 再交付应用帧、状态、身份、错误和跨语言批次的共享样本与验证器。帧行为实现交给 LBFRAME，托管加载交给 LBLANG。首包不得依赖这些后续实现。

**样本交接**　02 和 03 都使用 01 的[启动清理与传输样本](contracts/language-sample.md)。02 的最后一项在 03 的实例交付后做组合验证，03 不等待帧实现。03 装配先用手工写出的最小公开声明，04 再用生成物重复验证。05 的创建与直提可先用小型内存资源及受控目录测试，不依赖 09 导出和 10 真机驻留。07 使用 01 的互操作样本，06 交付正式 SDK 路径。11 可先查询已注册类型并控制无头应用，截图和来源由 12 集成。

**避免等待尚未交付的实现**

- 05 在内存里记录绘制命令及顺序。06、11 可以先用 02 的无头 Host、04 的项目类型和 01 的批次，走真实的 SDK 和会话，不等待 05 或 10。11 用无内容实例时明确目录不适用。
- 09 同一工程分开验证[工具烘焙与最小原生链接](contracts/project-sample.md#空缓存输入)，无需先实现 10 的加载。10 再把 05 的场景接到 09 的目录，使用包内测试 Host 和实际设备验证恢复。
- 12 在自己的测试范围内用真实 Native 窗口和浏览器宿主接入图形、输入与观察。可以复用已交付的宿主能力，不必等 13 的正式导出壳。13 必须以正式制品重复验证。缺真机时允许交回部分记录，不能关闭要求真机的项。

**通过条件**　按[最小可复跑验收](contracts/first-consumer.md#最小可复跑验收)从空目录配置、编译、链接并执行。两个实例独立停启，释放其中一个不影响另一个。用错版消费者验证首次副作用前拒绝。检查编译依赖、链接图与产物，确认无隐含的 VM、窗口、图形、编辑器、游戏字段或私有头依赖。把实际可复跑的命令、日志和残留资源计数交回。未产出目标前不预设其名称、开关或安装位置。

## 详设与交付范围

每篇详设描述最终组合行为。下表给出各包能够独立提交的最小证据和需要下一包才能验证的部分。主责领域沿用[原编号](../../docs/architecture/EXTENSIONS.md)，同一成果引用一份证据。

| 包号 | 主责领域 | 当前包提交什么 | 在哪里验证组合结果 |
| --- | --- | --- | --- |
| 01 | 22 | 原生库、最小宿主和[传输样本](contracts/language-sample.md) | 02 验证帧行为，07 验证各端托管执行 |
| 02 | 22 | 应用生命周期、输入与完成回调 | 11 在真实会话复核，13 验证平台壳 |
| 03 | 04 | 工具与运行目标分开装配，手写小型扩展验证失败清理 | 04 接生成物，05 接 World，09 验证移除扩展后资源诊断 |
| 04 | 19 | 公开声明、生成器和能独立链接的最小原生 SDK | 06 验证 C# 调用，09 验证工程分发，14 验证裁剪 |
| 05 | 06 | 实例、组件、数据创建与直接批次共同工作 | 10 换真实目录，12 验证截图与来源 |
| 06 | 21 | C# SDK、CoreCLR、领域 20 的回调与更新边界 | 13 使用同一项目验证各端正式接入 |
| 07 | 20 | 各端实际执行托管样本及互操作的结果 | 13 复核完整游戏壳，不能用样本替代 |
| 08 | 12 | [资源样本](contracts/project-sample.md)、源身份、退役记录、引用解析与冷扫描 | 09 从实际包读回 GUID 与依赖 |
| 09 | 25 | 项目构建图、代码与内容产物、独立工程导出 | 10 验证运行时加载，13 验证正式目标 |
| 10 | 12 | 加载、驻留、丢设备、目录切换与恢复 | 12 验证首次实际使用，13 分端复测 |
| 11 | 24 | 公开查询、同一实例输入、单步与真实回执 | 12 补图形证据，14 检查发行隔离 |
| 12 | 23 | 冻结观察记录、GPU 读回、来源反查和换图验证 | 13 分端核对同一场景 |
| 13 | 22 | 正式壳与 SDK 适配、入口保留、实际执行和分端证据 | 14 复核旧入口是否可以移除 |
| 14 | 26 | 独立查发行隔离、实际调用者和测试迁移 | 旧生产入口退役后重建并复跑受影响的 13 用例，产品放行另判 |

## 按依赖推进

| 可以开始的工作 | 前置与汇合点 |
| --- | --- |
| 01 库与样本 | 成功后解锁 02 帧、03 装配、07 多端托管验证和 08 资源身份。07 的 Web 风险与原生首接同步调查 |
| 04 类型与 SDK | 接 03。02 和 04 同时具备后可做 05 场景、06 语言、11 真实会话。04 和 08 汇合后开始 09 构建 |
| 10 加载与切换 | 05 和 09 提供真实消费对象与目录。10 和 11 汇合后 12 做截帧、改图及来源复验 |
| 13 各端交付 | 共用前置为 06、10、12。Windows、iOS、Android、桌面 Web 和移动 Web 分别等待 07 同端子项。移动 Web 还须使用 13 桌面 Web 的同一批制品 |
| 14 隔离与清理 | 各包可提前静查隔离。14 等 07 和 13 均整包通过后独立复核，摘除旧入口后重新执行隔离核对 |

2026-12-27 起按[分端表](work.md#分端写入范围)执行。桌面 Web 的托管验证归 LBPORT-05，移动真机仍在 LBPORT-02。正式 Web 桌面与移动分别为 LBSHIP-03 和 LBSHIP-05。此轮把两条 Web 任务各拆为两项，LIB 由 37 增至 39 个子项，保留原 14 个父包和全部设备要求。早期调查不能替代正式验收。13 整包仍须等 07 关闭。

这是依赖关系。不同包若写集有交集，或使用同一台机器、进程、端口或输出位置，依次移交。多端分项独立留证，同包同范围禁止同时写。只缺 iOS 原生工具链时，Web 仍可在已取得的浏览器环境复验。如果缺的是唯一一台 iPhone，iOS 原生和 Web 的移动 Safari 都缺证，不能因看板显示可准备就判两项通过。07 与 13 有分端子范围，使用不同设备的不同端可并行。未具备某端环境时明确记录缺口，不影响已解锁的独立任务。正式状态与新增前置以[子项表](work.md)为准。

## 交付和复核

- 每次按[完成标准](../../docs/engineering/DEFINITION_OF_DONE.md)提交[证据](../../docs/templates/EVIDENCE.md)。包含包号、子项、FR、TEST、源码基线和差异、实际命令、依赖与开关、设备、制品标识、预期与实得、反例、恢复后的下一次有效操作、未测项和独立复核人。复用原失败输入。
- 常规检查在仓库根运行 `python scripts/check_docs.py`、`python -B -m unittest discover -s scripts -p "test_*.py"` 和 `python -B scripts/board.py --phase LIB`。涉及 C++ 时按[编码规范](../../docs/engineering/CPP_STYLE.md)和 [ADR-0012](../../docs/adr/0012-stl-boundary.md)分层检查。按[测试指南](../../docs/engineering/TESTING.md)补真实消费者、专项与目标实机测试。构建、缓存和测量输出各自放在仓外。
- 子项完成须有实际消费者、失败路径和独立复核。只有全部子项和包级场景通过才关闭父包。证据按[一包一份验收记录](contracts/dispatch.md#一包一份验收记录)与任务表一起登记。性能报告列原始样本、负载、分位、峰值与缺测。没有已定阈值时先报告实测，不能据此自行承诺达标。
- 文档校验只证明结构和引用可解析。实现进度、领域等级、发行门禁依 [ADR-0019](../../docs/adr/0019-production-gates.md)分开维护。保留所有旧结论的适用版本。进入产品终审时使用[现行证据与退场映射](../../docs/engineering/PRODUCTION_VALIDATION.md#发布检查)。本地终审尚未接入独立批准输入，不能把工程通过解释为已放行。

## 本次变更与后续维护

基线 `92fec07`。初次交接新增 [RFC-0020](../../docs/rfc/0020-engine-library.md)、ADR-0033、总纲十篇详设与本规格。LIB 增加独立的看板筛选与依赖检查。原 45 包、461 个子项和 25 领域的历史统计保持独立。冷启动复核保留 14 个包，单列 Android 的 LBSHIP-04，当时共 37 个子项。该次文档交接未修改引擎或制品。

2026-12-27 分端后共 39 个子项。看板按端细分互斥范围，检查关闭任务的复核记录。当前实现和实测见[工作包及证据](tasks.md)。后续合并全局交接时引用本页，避免拷贝一份易过期的状态表。
