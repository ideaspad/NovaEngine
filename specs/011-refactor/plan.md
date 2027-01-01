# SPEC-011 引擎重构执行计划

**与下一阶段的交接。** [SPEC-012 PLAY](../012-game/plan.md) 用[星潮和星港](../../games/README.md)验证这些能力能否组合。星辉保留原对照和失败输入。双工程复建、独立安装候选、内容迭代和接手可以先验证。RFPORT-04 保留 [Web 尝试记录中止反例](../../reports/architecture-639675f/evidence.md#e7)，已在原写集修复并完成[桌面事务复验](../012-game/evidence/TASK-012-11.md)。Android Chrome 已复验原签发站点，iOS Safari 仍须按[恢复条件](../012-game/contracts/recovery.md)交同批实测。RFPORT-03、04、05 与 RFCUT-01、02、03 的前置和写权均不变。

PLAY 的[分端及切换复核](../012-game/plan.md#legacy)消费原包结果。只有满足原 TEST-011-15 才能推进默认迁移，星辉通过或两款游戏能玩均不授予切换权。独立工具对照和发布审批仍分别判断。

[需求与验收](spec.md) · [架构依据与差距](research.md) · [JSON 数据模型](data-model.md) · [契约索引](contracts/README.md) · [15 个工作包](tasks.md) · [45 个执行子项](work.md)

**从游戏开始。** 先看[完整体验包](../../tests/refactor/consumer/lab/README.md)与[随包入门](../../tests/refactor/consumer/lab/Start.txt)。[星辉商店](../../tests/refactor/consumer/README.md)是使用安装版 SDK 的 Windows 双卡游戏。把试玩目录完整复制到新位置，启动 `Play.cmd`。在 `project/assets/scene.json` 里给右卡 `17` 的嵌套图标加一条 `opacity = 0.5` 覆盖，保存、按 F5。看右剑和宝石是否一起变淡、左卡是否保持原样，再试一次错误引用和修复。按 1、2、3 依次检查禁用、请求失败及成功时的显示和领取结果。新版开发副本还可将发射数从 12 改为 6 并按 F6，在同一窗口重新开局。详见[四类 JSON 的重开与拒绝验证](../../tests/refactor/consumer/reopen/README.md)。[14 包记录](evidence/TASK-011-14.md)区分可试玩的开发副本、包加载、独立观察与工具对照。

| 游戏团队要做什么 | 从哪里进入 | 引擎负责的边界 |
| --- | --- | --- |
| 用已有游戏循环画精灵 | [C++ Direct](../../engine/library/direct/public/nova/direct.hpp) · [链接与对照](evidence/TASK-011-05.md) | 接收准备好的变换和绘制批次，管理显示设备、帧与图形资源。这条路径允许完全跳过原生 World 和实体同步 |
| 开箱使用组件和场景 | [C# 场景 SDK](../../sdk/scene/Nova.Scene.cs) · [源资产接入](../../sdk/scene/assets/Nova.SceneAssets.cs) | World 隔离运行状态，Scene 管理装卸和归属，Prefab 可多次实例化。游戏通过 GameObject、Component 和显式生命周期编写行为，可与直绘共用 |
| 调一处界面或特效 | [源数据约定](data-model.md) · [双卡界面](../../tests/refactor/consumer/game/Panel.cs) | 严格 JSON 按有序树保存，靠稳定身份定位实例。声明和代码首次准备后，普通源数据保存重读即可。生成发布包时另用 Builder |
| 让 Agent 改动并核实结果 | [改写与提交](../../tests/refactor/edits/merge.md) · [对照协议](../../tests/refactor/acceptance/trials/protocol.md) | 开发工具核对来源、影响范围和版本，游戏给出业务结果，渲染端提供实际画面。点击、发奖和像素分别判定，缺一项就明确缺证。游戏运行无需推理模型 |
| 给玩家更换业务规则 | [启动协议](contracts/updates.md) · [各端证据](evidence/TASK-011-13.md) | 固定宿主、SDK 和内容，正在运行的进程保持原规则。下次启动选择兼容候选，确认前失败则恢复。这个过程独立于开发时的 F5 和 F6 |

**状态与范围。** REF 建于 2026-12-30。[工作包](tasks.md)和[执行子项](work.md)维护当前状态，[LIB 交接](../010-library/plan.md)保留原任务、设备和发行复核。两阶段分别计数。原默认模板和正式宿主仍在使用。切换前须同时通过四端执行与渠道复核、外部工程验收以及 TASK-010-14，再完成 15 包的独立迁移验证。

## 本轮交接

2026-12-31 UTC，基线 `22c2d9210b00ccef98041f6439591b8ba08c12de` 加共享工作区差异。已验收 13/15 个工作包、39/45 个执行子项。当前可以在安装版 SDK 的开发副本上改 JSON，验证实例、输入、业务和画面。日常改值不需要 Builder。开发时 F5 更新右卡透明度并保留进度，F6 重开并重置进度。可用[独立 C# 工程](../../tests/refactor/consumer/sourcekit/README.md)在 SDK 外改规则。玩家端更新另在固定宿主重启后验证。

- **工具暂不切换。** [14 包正式对照](evidence/TASK-011-14.md#正式一次对照的结果)两组各 0/60，55 次误报完成。这个包签收的是工程、交互及测量，工具提效没有成立。后续的[公开候选](evidence/TASK-011-14.md#只改变候选顺序会发生什么)只能提议，不能自行确定权限。修改前还应预先列出[允许影响的画面](evidence/TASK-011-14.md#一个字段影响两处画面)。
- **业务更新按平台保留缺口。** [13 包](evidence/TASK-011-13.md)的 Windows 与 Android 执行通过。Redmi 临时时段和端口已归还，Android System WebView 的结果独立保留。[iOS 验证源码包](evidence/TASK-011-13.md#在没有仓库的机器上重建-ios-验证工程)已在脱离仓库的 Windows 副本重建。iOS 还需要 Mac、对应 SDK、签名和 iPhone、iPad 的同宿主实测。[Android Chrome 实测](evidence/TASK-011-13.md)通过同版重载、停站与双页竞争。补测手机宿主缓存损坏和恢复，并在 iOS Safari 运行同一签发版。RFPORT-03、04 仍列 Planned。RFPORT-05 待两端证据和具体发行渠道。
- **默认迁移仍等前置。** [LIB 交接](../010-library/plan.md)与本阶段分别验收。TASK-011-15 仍等 TASK-011-13 和 TASK-010-14。不得将工具对照的失败样例、未核实的移动浏览器和发行条件报成默认切换通过。

## 从这里接手

在项目根检查任务表、预约和差异。先读 [README](../../README.md)、[原交接](../../docs/HANDOFF.md) 与 [SPEC-010 交接](../010-library/plan.md)。实际写入按[协作流程](../../docs/engineering/COLLABORATION.md)用精确路径和独占资源登记。子项编号用于查[范围表](../coverage.md)，拟新增路径待任务实施时创建。

```powershell
python -B scripts/agent_claims.py list --legacy
git rev-parse --show-toplevel
git status --short --untracked-files=all -- .
python -B scripts/board.py --phase LIB
python -B scripts/board.py --phase REF
```

**首轮起点。** 下表保留最初四条并行路线，便于从头复查设计选择。要检验已有交付可直接跳到[按能力复跑](#按能力复跑)。接新任务以 [REF 看板](../../docs/engineering/WORK.md) 的前置、预约与交接为准。

| 第一项 | 从哪份代码或输入开始 | 本次交回什么 |
| --- | --- | --- |
| RFBASE-01 | [Circuit](../../samples/library/Circuit/Game.cs) 与[错误成功的例子](../../docs/architecture/agent-review.md) | 固定游戏、输入、判定值与初始成本，列出普通模板缺少的观察能力。先保留缺测项 |
| RFTYPE-01 | [Halo 声明](../../tests/library/metadata/halo.json)、[Health 和双卡](data-model.md) | 原生与托管样本、字段对应表和冲突输入。确认字段号、默认值、单位与可写范围 |
| RFCORE-01 | [最小原生消费者](../010-library/contracts/first-consumer.md)、[模板的对象同步](../../templates/library/shared/world_objects.hpp) | 不依赖 World 的绘制程序、链接清单和故意引入依赖的失败结果。暂不删除模板同步路径 |
| RFBOOT-01 | [当前语言入口](../../sdk/csharp/Nova.Game.cs)、[更新试验](contracts/updates.md) | 先固定宿主和内容摘要，再生成另一份规则实现。保存启动记录，四端并行准备可用设备和渠道依据 |

## 按结果推进

下图只画 REF 包间依赖与最终的 LIB 汇合。各包另继承[任务表](tasks.md)列出的 LIB 前置。包内附加前置见[子项表](work.md)，包括 UI 快照对特效合成的约束。

```mermaid
flowchart LR
  A["01 普通游戏"] --> J["10 运行观察"]
  B["02 公开声明"] --> C["03 源资产"] --> D["04 直接加载"]
  E["05 原生直绘"] --> F["06 可选 C# 框架"]
  B --> F
  F --> G["07 场景与归属"]
  D --> G
  D --> H["08 UI"]
  D --> I["09 VFX"]
  E --> H
  E --> I
  J --> K["11 局部改写"]
  D --> K
  G --> N["14 双卡与盲测"]
  H --> N
  I --> N
  K --> N
  L["12 业务冷启动"] --> M["13 四端验证"]
  N --> O["15 默认切换与退役"]
  M --> O
  X["LIB 14 发行与迁移复核"] --> O
```

| 里程碑 | 工作包与交付物 | 放行条件与失败处理 |
| --- | --- | --- |
| 普通项目能验错 | 01、10。项目持有结果查询，开发会话提供重置、输入、观察与回执 | 两步箱位相同但胜负相反时能区分。坐标不可用时保留模型级证据，不签收命中和呈现 |
| 修改数据直接反馈 | 02 → 03 → 04。声明导出、源解析、身份转换、开发读取和独立打包对照 | 无内容缓存和构建工具时可修改宽度。坏引用保留旧视图。开发与包的行为不一致时保留旧入口，修好再测 |
| 框架可用且可省略 | 05、06、07。独立直绘、托管组件、场景装卸及混合程序 | 精简链接无多余 World。离屏再出现、跨归属卸载和旧回调拒绝通过。出现双端重复持有状态时停止迁移模板 |
| 同一界面的实际反馈 | 08、09。控件和特效独立开发，用同一快照验证组合 | 用同一套中文、输入、裁剪、爆发与成本样本对比。先保留适配器，逐个替换有明确失败证据的阶段 |
| 可控改写和真实任务 | 11、14。先做影响预检和隔离重载，再做独立游戏与盲测 | 过期、越界和目标歧义均拒绝。自动改错、误报成功或重放业务则暂停写入口，查询和手工编辑仍可用 |
| 业务更新并行验证 | 12 → 13。先验证选择与恢复，随后分端完成执行和渠道矩阵 | 唯一变化为业务模块。缺设备或渠道资格就记录缺口，未通过端不开放下发。其他研发可继续 |
| 交接与退役 | 15。另一个团队从安装包创建项目，迁移一个既有样例，对新制品独立签收 | 13、14 与 TASK-010-14 全部通过后开始。发行剔除检查和退役后复跑有一项缺失，均保留原默认入口 |

里程碑允许交错。04 先用普通的最小视图验证加载，08 再复核完整控件命中。10 可先走当前游戏模板，11 在 04 完成后接入写操作。14 使用独立消费者完成联调，15 才改默认模板与正式宿主。避免给普通数据预览增加临时构建前置。

## 改造和合并顺序

1. **保留可复现输入。** 建立仓外对照目录，记录实际提交、未提交差异、工具链、设备、配置、资产与程序摘要。验证时给每个候选用独立副本、输出和缓存。受测者不接触盲测预期结果。
2. **先加可单独运行的入口。** 现有 SDK、V05、RmlUi、原生 World、发布模板和平台测试继续留作对照。新消费者通过公开接口接入，开发宿主只读项目声明允许读取的文件。先用测试工程验证新入口，再接入正式模板。
3. **同一文件串行合入。** 02 交出字段目录给 03 和 06。03、04、11 依次交接资产工具。06、07 依次交接场景模块。10、11 依次交接 CLI。08 交出不可变布局样本后 09 再做插槽合成。13 各端使用隔离宿主验证装载和恢复，明细见[分端写入范围](work.md#分端写入范围)。15 按正式宿主和渠道重验，隔离样本无法代签。如需并行写同包，先在派工表拆出互斥的路径，未拆前串行。已有 LIB 预约覆盖的 SDK、模板、构建器和平台入口须等交还。
4. **兼容变更整套切换。** 先在副本完成[源数据迁移](contracts/preview.md)，核对身份、图边、局部覆盖、公开声明与默认值。SDK、生成器、宿主、工程源和包作为一组重建。移除旧入口前逐项列替代消费者、失败输入及原验收编号。旧阶段已退出的路径无需恢复。新增声明或 ABI 变化不得包装成只换业务实现的更新。
5. **失败时保留可用组合。** 合入前用受测副本撤销候选。集成失败则切回已验证的源码、工具和内容组合，禁止覆盖他人新编辑或复用退役身份。玩家端回退仅在同一兼容基线内进行，项目自行处理持久数据与外部副作用。平台结果不互相代验。

### 14 包的源图显示边界

[开发直读](contracts/preview.md)要求外部项目能从没有内容包、构建工具或导入缓存的工程启动。[04 包的源图显示](../../tests/refactor/load/windows/preview_surface.cpp)验证了 PNG 解码与失败回退，但包含图形实现私有头。[09 包的合成消费者](../../tests/refactor/effects/compose/README.md)只用安装版接口，原生显示端却须挂载纹理交付。这两条路径都不能独自满足普通开发工程的要求。

**影响与迁移**　给 Windows x64 开发宿主提供显式选装的 `Nova::DirectPreview`。候选位于 `engine/library/direct_preview/`，以独立安装件接收内存中的 RGBA8、切片和有序批次。图像从工程读取、解码和实际生效条件由开发宿主负责。实现与 Direct 的私有图形后端同版构建，借用窗口，独立拥有显示设备和图像寿命。跨库边界只传值、借用缓冲区与不透明标识。旧公开头、挂载语义和现有发行 ABI 保持不变。工程从新安装件编译开发端，交付端仍使用已验证的纹理包和正式 Direct。两条路径各自持有设备，分别检查依赖、部署和同帧行为。

开发侧实测首开、局部重载、纹理新旧代同屏、失败保留、修复与退出。提交、呈现、取图分别判定。按[原生规范](../../docs/engineering/CPP_STYLE.md)和 [ADR-0012](../../docs/adr/0012-stl-boundary.md)检查公共头与私有图形实现，另验交付程序不依赖预览库。开发候选失败时保留 04、09 两组原对照，暂缓该部分验收，原应用及默认模板不变。

### 对照环境候选

[工具对照](../../docs/architecture/agent-validation.md)需要可固定的模型、独立上下文与真实计量。当前协作会话不能逐次导出这些记录。14 包拟在独立的本地进程中评估公开的 [Qwen3-VL-4B-Instruct](https://huggingface.co/Qwen/Qwen3-VL-4B-Instruct-GGUF) 和 [llama.cpp](https://github.com/ggml-org/llama.cpp/releases/tag/b9000)。已保留 [b13842](https://github.com/ggml-org/llama.cpp/releases/tag/b13842) 及 b9000 的 Windows 预编译版初始化失败。候选环境同时评估从官方源码以 MSVC 生成的独立静态版。只在仓外准备评估工具与权重。它们不进入引擎、游戏或安装包。推理不上传工程或记录。先用公开的无关样本核对时间、上下文与图像支持，再冻结输入和执行预算。设备与采集另排时段。封存任务由独立验证者保管，执行方不能读判据。结果只适用于实际受测组合，人工体验单列。工具试跑不计正式盲测。

#### 本地推理环境的预检

**范围。** 在已预约机器上只读公开样本。没有使用未公开的任务、判据或工程，不将此处结果记入对照。引擎、开发 SDK 和游戏无需依赖模型。输入限进程内白名单工具与本机回环，试验不将工程发送给外部服务。

- 从 [Qwen3-VL-4B-Instruct-GGUF](https://huggingface.co/Qwen/Qwen3-VL-4B-Instruct-GGUF/tree/1cd86afb9a95c410a6038ab3b40d8b578c892266) 选用 Q4_K_M（66358cb18bb6b3b1）和 Q8_0 视觉投影（30ba2c7dd3127a45）。对照用固定文件和内置分词器。原始工具记录在 `E:/NovaBench1bc89d64`，SHA-256 核验后复用本地副本。
- Windows 动态预编译候选 b13842、b9000、不同的 CPU、Vulkan 与 CUDA 12.4 组合出现过初始化退出 0xc0000374。保留 s01 至 s15 及 `C:/NovaBenchCuda1bc89d64/s01`。一项额外参数不被支持，另项在测试加载阶段退出。未定位全部退出根因，不推断引擎或特定显卡有问题。
- 使用 [llama.cpp b9000](https://github.com/ggml-org/llama.cpp/releases/tag/b9000) 的 1a03cf47f67be591699d1f0f7ca28e1ed6eb8c7e 和 [上游构建方法](https://github.com/ggml-org/llama.cpp/blob/b9000/docs/build.md)，对照官方目录逐一核验 2686 件源码。MSVC 14.44 静态版在隔离目录内生成。CPU 两次识别纯绿图正确，各 284 个输入及 10 个输出 token，无缓存。核查见 `C:/NovaRefCpuB9000/audit01.json` ccf44929121ec581。
- Vulkan 版的构建依赖在 `C:/NovaBenchCuda1bc89d64` 隔离，来自 [conda-forge](https://anaconda.org/conda-forge/shaderc)。第一次缺 spirv/unified1/spirv.hpp，补入配套 SPIR-V 头后续编。sdk_full.json c60821676bed14a8 记录各包版本与完整摘要。私有脚本 vk/build_vk.ps1、vk/resume01.ps1 分别为 85083ccf10678d86、c249f30da6834c51。Windows x64 服务器 5e6dae3be6248d14，只在测试进程生效。无全局安装。
- RTX 3060 Ti 上运行 `python -B test_static.py gpu01`，三次识别左右色块均为蓝、橙。每次 294 个输入、17 个输出 token，缓存 0。首次请求提示处理约 15.59 秒，随后约 0.19 秒。正式计量前采用各组共享的无关样本统一预热，启动与预热单列。`python -B calibration.py gpu02` 完成三组与游戏无关的柜子库存操作。每组均识别颜色、查库存、取出 2 件、凭实际回执报告余量，未重复出库。9 次结构化回复共 4686 token，累计请求时间 4.055 秒，全部缓存计数 0。gpu02/summary.json 为 1a12d5139c2cbe42。两次试验均已停掉本次进程并释放端口。

#### RFFLOW-03 预先约定的对照方式

[执行协议](../../tests/refactor/acceptance/trials/protocol.md)与[公开练习及离线复验](../../tests/refactor/acceptance/trials/README.md)提供固定模型、实际工具与独立统计的入口。只核对软件逻辑时可以运行以下四组。使用已导出的完整类型表，无需占用 GPU 或再次启动模型。

```powershell
python -B -X utf8 tests/refactor/check.py --types E:/NovaRefSelection/run2/full/types.json --group trial-actions --group trial-tools --group trial-loop --group trial-proof --out C:/NovaRefChecks/public-trials
```

判据由独立方保留。运行方和工具作者不取得判据、预期拒绝集合或封存的题目映射。只用另备的公开材料验证执行环境。先完成 02，再确认独立材料、运行入口、配对与成本记录均可复现，之后封存版本开始正式试次。

| 项目 | 约定 |
| --- | --- |
| 被测对象 | 同一台机器、同一份本地模型、视觉投影、解码设置与工具权限。旧工具组能检查真实工程、作受限编辑和运行项目；增强组额外使用已实现的声明、来源、影响、预览和运行证据。禁止按题号选择实现或交给模型固定答案 |
| 配对 | 12 份预留任务，每份五组配对，每组含一次旧工具和一次增强工具，共 120 个独立试次。同一配对使用相同任务文本、初始状态、材料和随机种子。每轮交错首组顺序，60 对中两组各先执行 30 次。每次用新目录、新对话和独立运行状态，禁用提示缓存，缓存命中必须为零 |
| 工具调用 | 受测模型只接收公开请求、准许读取的材料与已有工具回执。动作限定为公开接口和经校验的参数。每次响应只允许一项动作，结束、拒绝、受阻和求助分列。不接受自由执行命令，不将原始评语、隐藏断言或别的试次结果写进模型上下文 |
| 计量边界 | 预热、创建试次、执行任务和独立判定分开计时。计入执行任务的全部模型请求和工具调用，包括失败、重试和等待。逐次记录真实输入及输出 token、缓存与用时、初次是否成功、拒绝、修改范围、构建及运行次数、主动求助、误报完成。按全部尝试总耗时除以成功数，零成功单列 |
| 证据 | 保留实际原始动作、业务与图像、工程和工具摘要，独立复核者用受测方之外的记录给分。候选组和旧组共用相同业务断言。缺设备、缺材料、超时、运行错误与无效采集须保留在原计数内，不得用其它题替代。登记所有重复测量、区间和最坏结果，不据五次重复宣布统计优势 |
| 停止默认切换 | 出现错误成功、越界写入、误用过期证据或正式包残留控制入口，暂停切换并保留失败现场。工具只操作独立副本。人工体验另列，机器成绩不得代替 Unity 开发者的实际反馈 |

## 运行本机回归

[本机入口](../../tests/refactor/check.py)分进程运行已登记的 unittest。输出必须是新的仓外目录。首次可用 .NET SDK 11 执行 [双卡准备脚本](../../tests/refactor/prepare_cards.py)，也可直接加 `--prepare-cards`。它复用原有声明导出工具，生成 `cards/full/types.json` 与 `cards/project/` 的 11 个可编辑输入。修改普通资产无需重复生成。完整的 ILLink 与程序集边界验证仍按[类型复跑说明](evidence/TASK-011-02.md)执行。Windows 启动组含本地 .NET 探针和受控中止。场景安装组需要 CMake、MSVC 与 .NET，它会在临时目录创建并搬迁 SDK。

```powershell
python -B tests/refactor/check.py --list
python -B tests/refactor/check.py --prepare-cards --group data --group migration --group pack --out C:/NovaRefChecks/start
python -B tests/refactor/check.py --group baseline --group direct --group mixed --out C:/NovaRefChecks/first
python -B tests/refactor/check.py --all --types C:/NovaRefChecks/start/cards/full/types.json --out C:/NovaRefChecks/all
```

`--types` 指向本次生成的声明文件，也可通过 `NOVA_REF_TYPES` 指定。检查 `summary.json` 的 exitCode，0 为所选组全过，1 为失败，2 为跳过或证据不全。报告保留逐组日志、跳过原因和完整声明文件的摘要。整轮开始前记录驱动和选定测试模块的摘要，结束时同时比对磁盘与各子进程读到的版本。`changedTests` 非空时整批不能通过。此项检查不覆盖未登记的间接依赖。设备、独立加载、画面和发布按下列证据逐项复跑。

### 离线重验画面与作用范围

有已封存的 Windows 录制时可指定 `--replay`，每份依次给类型、目录和采集方交付的完整 SHA-256。下面是本轮工作站上六份原始记录。其他机器先复制相应完整目录。只验隔离预览可单用 pair，核对批准、合入和第三进程重读可单用 merge，复验 UI 与粒子合成可单用 composite。frame 和 pack 需用原声明或相同输入重新导出，live 同时需要 frame。不要用待验目录临时计算的摘要替换采集时的值。

```powershell
python -B tests/refactor/check.py --prepare-cards --out C:/NovaRefChecks/replay `
    --replay frame C:/NovaRFLoadDrive02/r08 67e1f774919d062c2ae78599e8119afdd54e6d1dadeadd9a72dfb3139ce15d02 `
    --replay pack C:/NovaRFLoadDrive03/r02 541f51a80837a937eab4dd0f7dda895fa5a82471b7215fc39009654b7a591392 `
    --replay live C:/NovaRFEdit01Live/r01 fd44752398cde04fbcc23b14fc4881cf5fa82c6c17b99b2af1a6ec33d2856ea2 `
    --replay pair C:/NovaRFEdit02Live/r01 74dc7d53d3a1a728f5cb4ba9dfedd9b8690e459bee2f9e02565a73af63187572 `
    --replay merge C:/NovaRFEdit03Live/r01 8a30452bbbb353100f6f32e12e860b72fd2fc52e27c4d53bdd156f5a427523a6 `
    --replay composite E:/NovaRFFxComposeRun/r03 62a429610916aa11781fbb803d15d3e6511aaabd72e80153c48cb195e0902785
```

该命令核对第 04 包的直接读取与包回放、第 09 包的源与包两套合成画面、第 11 包的新旧帧、提案和磁盘重读记录。原图、部署与逐帧记录由各用例复验，外层另核六份 summary.json 执行前后的摘要。它不启动受测窗口，不修改原工程，不签收新硬件。回放 merge 只核对归档记录。查询原操作的当前磁盘状态须按[磁盘复测说明](../../tests/refactor/edits/merge.md)在原路径上执行。

同机对照的计时记录另行复核。使用 `--replay ui` 指定 [UI 正式 CPU 输出](../../tests/refactor/ui/compare/README.md)，使用 `--replay fx` 指定[特效正式输出](../../tests/refactor/effects/compare/README.md)。每个参数同样跟输出目录与独立保存的 summary.json 摘要。前者从 8 个进程的原始步骤重算分布及内存曲线，后者重验两版画面、逐帧工作量、设备计时及无计时对照。两者都拒绝短测，单个 UI 输入窗口的回执另按其独立复核步骤核实。回放不重新采样，也不判定默认实现。

`fx-cost/run.log` 中的 `intervals` 来自[帧间隔诊断](../../tests/refactor/frame_intervals.py)。`outsideTicks` 累计上一帧结束到下一帧开始的时间，除以 `frequency` 得到秒数。`gapsOverOneMs` 列出超过 1 毫秒的位置，以及帧记录或查询结果是否跨过 128 KiB 文件块。这里的 1 毫秒只用于筛查异常。缓冲分界与停顿的位置重合不能证明根因。

```powershell
python -B tests/refactor/check.py --out C:/NovaRefChecks/fx `
    --replay fx E:/NovaRFFxCompareRun/full02 f15c47054fdd6c56631f75addb399274c6fff8b926fcf67f85f601ed0488a013
python -B tests/refactor/check.py --out C:/NovaRefChecks/ui `
    --replay ui C:/NovaUiCompare1d01/full01 aa453cc35c25c0fdd268187b23774ea4552fda76990fa8f053189c371cbf7bb0
```

[托管分配](evidence/TASK-011-09.md#同一工作量下的托管分配)单独比较新旧 SDK 在同一批次内的工作量。此命令重读四份计数和轨迹，核对命令、布局、特效与逐段分配。它没有启动显卡，也不按节省比例决定回放是否通过。

```powershell
python -B tests/refactor/check.py --out C:/NovaRefChecks/allocation `
    --replay allocation E:/NovaFxAllocation-9e418dcc/r02 6823228b9007be62a60eb158507e94c1f652c7765caf2cab1b1a69904a38ae06
```

复用更改后的[完整设备复测](evidence/TASK-011-09.md#复用后的十轮设备测量)使用独立新安装。复查原始合成图与正式成本时用下列同批命令。旧版数据仍可按上面的命令单独复验。新增的 `fxbase` 和 `fx` 一起使用，[按同一路径的相同步骤重算](../../tests/refactor/frame_versions.py)。每份录制先独立通过原检查，各轮比较到双方都跑完的最后一个五步周期。线程分配的相邻读数差有 N−1 项，进程分配总量另按整轮统计。

```powershell
python -B tests/refactor/check.py --out C:/NovaRefChecks/reused `
    --replay composite E:/NovaREF-1bc89d64/frames/cr01 27b58e78fd0e88fd3daa1ec1a4fff66c5d384fda9eb40f1dde06594e9212c1df `
    --replay fxbase E:/NovaRFFxCompareRun/full02 f15c47054fdd6c56631f75addb399274c6fff8b926fcf67f85f601ed0488a013 `
    --replay fx E:/NovaREF-1bc89d64/frames/full01 41d91be6423d5bbc621ce589b8c869379c62941cbeff4de2c8f52ffc01990a0e
```

### 离线重验业务更新

用[业务回放器](../../tests/refactor/test_startup_captures.py)对照[分端证据](evidence/TASK-011-13.md)。每行的摘要对应不同文件，`--list` 可查。win 和 ioshost 对应 result.json，apk 对应 build.json，web 对应 events.jsonl。phone 和 webview 各对应实机 summary.json，分别需要同批的 apk 和 web。其余组可单独复核。传入 web 也会运行桌面回执和移动判定程序的内存反例，变造桌面结果不得算作手机执行。此处只读封存记录，不连接真机。不得把 Apple 目标的 Windows 回执当作 iOS 设备证据，也不以签名 APK 代替安装后的实际进程。

```powershell
python -B tests/refactor/check.py --out C:/NovaRefChecks/updates `
    --replay win 'C:/NovaRFPort01Regress/r01' 768ff654e8dcf528d8a6afd4ed81339aad4e4efe214c1abe32aaae47d206c08d `
    --replay apk 'C:/NovaRefPort02Phone/arm02' 09ebeae694c68fa816745750a50d301bcf0d932bd211931f795bbe926930ab9c `
    --replay phone 'C:/NovaRefPhone1bc89d64/android06' 210069794b366c3f0e1cb4c4c392902d66c7f88a5b3c3142e0df47e55fbeeef4 `
    --replay ioshost 'C:/NovaRefIos03Regress/复核 01' d162187fdb66ccd113985f79d5545df905e7471453dcb23682309356544c0af8 `
    --replay web 'C:/NovaRFPortWeb/run07' a9bc12d38c105f4ff194f8565462b46b1c14acc6b8aaec882dea8f633be319f3 `
    --replay webview 'C:/NovaRefPhone1bc89d64/web01' d0b41be0d90bef9f12f95f90a6ea3cbc0533e32de4f7ce880f4fad514426d9a4
```

复验默认弹窗策略下的[显式开窗](../../tests/refactor/targets/web/ACTIVATION.md)时另用以下一批记录。activation 的摘要对应首次签发的 events.jsonl，repeat 指定同一批包在另一新配置的复跑，需要一起提供首次记录。两者都用桌面浏览器自动化输入，不能据此签收手机或真人点击。

```powershell
python -B tests/refactor/check.py --out C:/NovaRefChecks/activation `
    --replay activation C:/NovaRFPortGesture/run01 28ce24bac630d9ae9b03d171c647294741b99700ed39453d9991bb106b37a56f `
    --replay repeat C:/NovaGestureQa04/r01 772ff9a9ea99af452cf42b224bd3e48ff52325911edef8edc0776a78eeeb793c
```

**原版与修复版的固定宿主缓存。** 上面一轮用原始站点。后续修复了站点恢复在线后仍无法补齐单个宿主文件的问题。以下 activation、repeat 与 cache 是同一批修复版的三份事件档，摘要都对应 events.jsonl。cache 需要此次 activation，换成上一批的站点应拒绝。shell 独立复验原有 WebView 外壳，以 build.json 为准，只在内存里的替身上测试失败与清理，没有连接手机。详见[各次结果和边界](evidence/TASK-011-13.md#固定宿主的缓存缺失与恢复)。

```powershell
python -B tests/refactor/check.py --out C:/NovaRefChecks/host-cache `
    --replay activation C:/NovaRFPortCache/run01 5844c3737e5aa42902662c8a8acd45a3ce03b38027d72d1c8d53d37d99a4a82a `
    --replay repeat C:/NovaRefWebCacheQA/repeat01 756a99496e03454099d18943c4030ed0796f6e02d0e78fb7e542ae52d4607765 `
    --replay cache C:/NovaCacheProbe04/new01 a13689b1ba7dc7d410c0a75d5436066f8440e6419c9e4f4dac0574bb2a8a3240 `
    --replay shell C:/NovaWebShell04/b02 e1fd11d9f2da212155e3dfcee0116ea19a1639f554035baac502fa927d1decee
```

如果手边没有采集档，可执行 `node tests/refactor/targets/web/test_cache_faults.cjs`。本机验证版 Node.js 为 26.15.1。该命令以当前 worker.js 和合成内容测试失败与重试，不访问网络或浏览器。

### 离线重验双卡游戏

[双卡工程](../../tests/refactor/consumer/README.md)在开发时直接读取工程的 JSON 和 PNG。启动包及修改右卡的说明见 [14 包实测](evidence/TASK-011-14.md)。`--replay flow` 使用采集时打印的 summary.json 摘要，从原始记录重验客户端、业务来源和读回图像，需要同时具备两个顺序、交付帧和 A、B 两轮试玩。早期只采一版试玩的 r01 仍可由原采集器单独检查。

```powershell
python -B tests/refactor/check.py --out C:/NovaRefChecks/flow `
    --replay flow 'C:/NovaRFFlowRun/r02' 0306a6a09da84bd2369f7051f8c3be194cf70994c42717f42708ef891b712286
```

两轮试玩使用相同的放置和字段。回放从已固定的父清单取得两份 play.json 摘要，核对[首帧实际变化](../../tests/refactor/consumer/portable/SCOPE.md)。只许改剑时应拒绝，还要求宝石变化时才符合本样例。单独复验该项可以使用[两个范围的命令](evidence/TASK-011-14.md#两种预期分别复验)。

本地单测可用 `--group preview-controls --group flow-client --group flow-edit --group flow-oracles --group edit-regions --group flow-scope --prepare-cards`。本地工程与已采记录分开，复核存档不需要 SDK 或设备。

[试玩包](../../tests/refactor/consumer/portable/README.md)可从独立的开发副本重建。交接整套存档时一并复制 summary.json、两份压缩包及 slim 和 offline 展开目录，另从制作者取得清单摘要。以下命令只校验清单、压缩包和原始展开内容。要试改工程，请先复制或解压到其他目录。

```powershell
python -B tests/refactor/check.py --out C:/NovaRefChecks/kit `
    --replay kit C:/NovaFlowPortable-d39060c2/run01 bd2156fb22c94f571a57da1ad9581d262b606f614d17c8234da01c632f419bef
```

[同进程交互](../../tests/refactor/consumer/interaction.md)使用一份包含原双卡回归的独立录制。回放在临时目录复算三份判据，另做重封错误和写集检查，无需另交工程副本。

```powershell
python -B tests/refactor/check.py --out C:/NovaRefChecks/interaction `
    --replay interaction 'C:/NovaRFFlowRun02/r02' 1d150415b211953c7b2b03511536580a79def104b253763269e939ba707b64d0
```

### 新开发版的重开与交互

[同一窗口重开](../../tests/refactor/consumer/reopen/README.md)可以单用 `--replay reopen` 复查实际保存、失败恢复、28 帧和修改证据后的拒绝用例。与 kit、flow、interaction 合并时，额外核对相应的开发构建、安装、工程和首帧。即使交付档的 buildId 相同，也不能把旧版的交互或试玩包当成本次重开的证据。当前示例使用普通启动修复后的 b03，工程、界面与重开操作保持一致。此前的 k01、r01 与 reopen01 仍按原记录独立复验。

```powershell
python -B tests/refactor/check.py --out C:/NovaRefChecks/reopen `
    --replay kit C:/NovaFlowWake-d39060c2/rev03/k03 1226ccd00d73668eb8de7be30da507de2a9f2a8869e30814d5e43ebb9ad2bc84 `
    --replay flow C:/NovaFlowWake-d39060c2/rev03/r03/regression 3a02a388f9e0207f881c8dc4474a654c5c73a6b70a59db50e376880fd82d547a `
    --replay interaction C:/NovaFlowWake-d39060c2/rev03/r03 1b5fb19d20a47633648708daad50db87418a4c9f4535f38ca29b8ecb01497e34 `
    --replay reopen C:/NovaRefLead1bc89d64/reopen02 01701d51982c85ec4d0b8cbb84d1719f3b7e2f1a49b9f05805bc407af92b2b65
```

### 独立 C# 工程的业务复验

[制作与独立开发](../../tests/refactor/consumer/sourcekit/README.md)使用同一份 b03 和开发版依赖。[体验包](../../tests/refactor/consumer/lab/README.md#为这次开发交付制包)把两套独立工程、七组 JSON 和双卡录制放在一起。`--replay code` 同时复查新旧录制的区分、回执以及画面范围。制包只在交付开发件时执行。游戏团队收到的[随包说明](../../tests/refactor/consumer/sourcekit/GUIDE.md)只依赖解压目录和 .NET 10 SDK。复验端从记录检查源、安装件、内部游戏状态、输入和原图。只传 code 可以单验，合并时另核同批试玩包及原开发交互的 20 张图。修改 C# 需要重编该游戏。上述 JSON 练习无需重编游戏。[普通窗口恢复](../../tests/refactor/consumer/wake/README.md)分别检验临时遮挡、最小化、过期来源和恢复时的输入。早期 source01 需用[同版脚本](evidence/TASK-011-14.md#先区分遮挡最小化错误和读回)重读。

```powershell
python -B tests/refactor/check.py --out C:/NovaRefChecks/code `
    --replay kit C:/NovaFlowWake-d39060c2/rev03/k03 1226ccd00d73668eb8de7be30da507de2a9f2a8869e30814d5e43ebb9ad2bc84 `
    --replay flow C:/NovaFlowWake-d39060c2/rev03/r03/regression 3a02a388f9e0207f881c8dc4474a654c5c73a6b70a59db50e376880fd82d547a `
    --replay code C:/NovaRefLead1bc89d64/source02 6d821be76c521d254cf47bf1850f6ecd39421a6af5147931ffdf48797a3b4f31
```

### 窗口恢复与晚到点击

[受控时序](../../tests/refactor/consumer/wake/README.md)中错误由测试适配器设置。每条成功路径都要同时核实业务结果、隐窗原生消息和 GPU 读回。这个命令独立复核 24 个用例的原始记录。也可以把最后一行加到前两段的合并复验中，和 kit、code、reopen 一起确认使用同一批开发制品。

```powershell
python -B tests/refactor/check.py --out C:/NovaRefChecks/window `
    --replay wake C:/NovaRefLead1bc89d64/wake06 1fbdbfef7d1b384f84aa1fdf0c6b3aa1b0f46cb426de08e84f7a30868872539e
```

### 离线重验公开候选

[公开双卡练习](evidence/TASK-011-14.md#正式测量后单独验证的公开双卡练习)与正式封存试验分开。当前工具能[再次修改已有覆盖](evidence/TASK-011-11.md#已有覆盖与非整数输入的追加验证)，首次预览与拒绝对照须采用更新后的同一份双序输入。以下四份记录分别复查双序预览、授权边界、三次实际模型选择与独立重读、同一工程两次改值。boundary 需要 pair，intent 和 revise 均可单独传入。核对原提交的文件身份需在原工作站保留现场。复验不会调用模型或写入工程。

```powershell
python -B tests/refactor/check.py --out C:/NovaRefChecks/author `
    --replay pair C:/NovaRefStudy1bc89d64/pair02 8ce0b44e92c217f503d5bf04b0f544327ea4596484e7381c575000ee3e711b31 `
    --replay boundary C:/NovaRFBoundaryRegress/r01 3facb0abcb9a89b99e090da13507d1c4a3dbcb55ec3ed5897a4dc7ae2500908f `
    --replay intent C:/NovaRefStudy1bc89d64/intent06 ae901f6530d02b4345999bf556e35d163e4850b63c7d7ace72847fb43360da57 `
    --replay revise C:/NovaRFEdit03ReviseLive/r01 90308f583a990515889fa384313f4c8fc45d7690758913257672b912189f084f
```

[顺序对照](../../tests/refactor/acceptance/placement/README.md#公开顺序交叉检查)用脚本生成的三个真实菜单作为固定输入。contrast 需要同一批 scripted 模式的 intent，不能代入上段的模型档。入口重验全部 30 份原答并将每份提案交给对应录制上的权限检查。用例核对计量完整性和项目权限，不要求某一分数才能通过。这里不建立实际预览或授予写权限。

```powershell
python -B tests/refactor/check.py --out C:/NovaRefChecks/order `
    --replay intent C:/NovaRefStudy1bc89d64/intent05 c9464fc29605c2d76ae436eeb81f342dcdb7080580373731ff3efc31cc136ca7 `
    --replay contrast C:/NovaRefStudy1bc89d64/contrast02 d4a200ea0efd9a881b0a4179aacd80036456e39fdc48aa76d1693bf0e5905b62
```

上面两组命令使用[与原生时钟核对后的公开录制](evidence/TASK-011-14.md#公开练习中的两种时钟)，分别是 intent06、intent05 和 contrast02。旧版的三份录制保留对应的封存验证器和独立摘要。首次集成复核在 `C:/NovaRefLead1bc89d64` 的 author01、order01、tap01。分别通过 34、8、19 项，报告摘要为 8791e1ef9b7f1470、db191521f5d0b880、8c9d3b66e20ee32c。这些录制可以说明特定工具或站点的行为，不改变正式工具对照和各端发布结论。

### 按能力复跑

| 目标 | 复跑入口 | 核对结果 |
| --- | --- | --- |
| 修改右侧实例 | [声明与资产准备](../../tests/refactor/prepare_cards.py) · [直接读取](../../tests/refactor/load/windows/README.md) | 修改普通 JSON 后重新读入。不重新生成类型或生成内容包。坏引用保留上次正确版本 |
| 预览与重读 | [定位](../../tests/refactor/edits/README.md) · [预览](../../tests/refactor/edits/proposal.md) · [提交与查询](../../tests/refactor/edits/merge.md) | 画面、来源、审批和最终源文件相互印证。只向显式批准且满足文件系统条件的仓外副本提交 |
| C# 场景 | [装入、卸载与重载](../../tests/refactor/instances/reload/README.md) | 活局保持原值，显式预览和下个实例可采用新定义 |
| UI 和特效 | [控件](../../tests/refactor/ui/controls/README.md) · [合成](../../tests/refactor/effects/compose/README.md) | 实际命中、业务回执、绘制和像素分开校验。设备运行需要独立预约 |
| 双卡游戏 | [工程与操作](../../tests/refactor/consumer/README.md) · [交互约定](../../tests/refactor/consumer/interaction.md) · [完整重开](../../tests/refactor/consumer/reopen/README.md) | 两张卡共用模板，核对重载、跨版松开、响应与星光到期。第二视口和补采不能重复发奖 |
| Agent 工具 | [公开练习及复验](../../tests/refactor/acceptance/trials/README.md) · [实测边界](evidence/TASK-011-14.md) | 先用预设校验计量、失败保留和独立判分。公开练习不计正式成绩，正式任务另由验证方封存 |
| 更换业务规则 | [启动与恢复](evidence/TASK-011-12.md) · [分端结果](evidence/TASK-011-13.md) | 固定宿主，按下次启动的实际选择核实恢复。设备、分发资格分端独立判断 |

### 在 Windows 上复验最低 Python 版本

默认环境为 CPython 3.15.3。在 `C:/NovaRefLead1bc89d64` 用 `uv --no-config --no-progress python install 3.11.18 --install-dir C:/NovaRefLead1bc89d64/lab311/py --no-bin --no-registry` 准备独立解释器。下列 lab311 路径用 `lab311/py/cpython-3.11.18-windows-x86_64-none/python.exe`，只对该进程及其子进程设置 PATH 和临时目录。

**先保留失败。** 首轮 `--all --prepare-cards` 的 lab311/full01 在 49 组中运行 679 项，3 组未过，summary.json 为 `3fb300880d72f9b48d43c91d8ac4a5715a770897d09b628e19978e95204045e6`。这台机器上 3.11 的单调时钟可能连续多次返回同一值。把脚本跑得快慢当成超时或真实耗时，会让同一个输入产生不同判定。

| 组 | 原失败 | 对合成输入的处理与复测记录 |
| --- | --- | --- |
| android-timeline | 4 项模拟传输未能在规定窗口内形成中断 | [测试](../../tests/refactor/targets/android/test_phone.py)每读一次推进 20 毫秒，另测同刻必须失败，保留 45 秒上限。16 项，`C:/NovaRefClockAndroid/run01/report.json` 为 7bc9ce1283c784df |
| trial-loop | 两次模拟请求耗时为零，连续两轮剩余时间均为 210 秒 | [请求](../../tests/refactor/acceptance/trials/test_model.py)的两个用例每次推进 1 毫秒。[循环](../../tests/refactor/acceptance/trials/test_loop.py)每次推进 125 毫秒，检查同一截止时刻及余量从 209.875 秒变为 208.875 秒。`C:/NovaRefModelClock/receipt.json` 为 4755db088cd607a0 |
| trial-proof | 3 项报错。合成记录中 112/120 的全过程为零，但模型回报用了 1 纳秒 | [合成回执](../../tests/refactor/acceptance/trials/test_audit.py)的各适配器共用每次推进 1 纳秒的时钟，继续拒绝伪造记录。`C:/NovaFlowClockAudit/review.json` 为 b0291e8fe85c1aab |

上述替身只在对应测试范围内生效。手机录制和原始档案均不补时间。公开练习另有[真实时钟不一致的复现和窗口复测](evidence/TASK-011-14.md#公开练习中的两种时钟)。

**既有打包器。** lab311/stable01/02-scripts.log 保留 221 项中 `test_publish_recovery` 无法导入的原错。[pipeline.py](../../tools/project_builder/nova_builder/pipeline.py) 的未闭合字面量提示在 f-string 表达式内使用了反斜杠，3.11 在导入阶段拒绝。把字面量名称先存入局部变量，保持文案、定位与返回结构不变。两版分别以 `python -B -X utf8 -m unittest -v tools.project_builder.test_dx_workflow.FastCheckDiagnosticsTests` 与 `python -B -X utf8 -m unittest discover -s scripts -p "test_publish_recovery.py" -v` 通过 6 和 13 项。lab311 的 before01、after01-311 和 after01-315 各 8 个输入的 cases.json 全部为 c9c02322981755de。独立复核对比 2,000 个边界组合，结果一致，摘要 974865468cd400df。

### 集成实录

Windows 10 19045 x64，默认 CPython 3.15.3，lab311 使用 3.11.18，测试目录均在仓外。以下路径位于本次工作站 `C:/NovaRefLead1bc89d64`。同一用例会在多个范围出现，分列计数。

| 入口与输入 | 结果 | summary.json SHA-256 |
| --- | --- | --- |
| `python -B tests/refactor/check.py --all --prepare-cards --out C:/NovaRefLead1bc89d64/local23` | 43 组，601 项通过，未跳过 | `001fa42b5b1f079e4ed2f736b6fc78193410cb119cf20564a20ca8920a9db144` |
| allProof02，合并本页的 25 项录制输入 | 31 组，195 项通过，未跳过 | `57fcc307a42b24010d182d71529e040fc7f7fa4f7837d64c900be302333ffb84` |

两轮使用相同的类型目录摘要 78940a00adbb5d51。测试输入和录制摘要在运行前后保持一致。重验所有录制时可逐组运行上面的命令，也可将各项 `--replay` 合并到一次调用，每种录制只给一份。allProof02 用 `--types E:/NovaRefSelection/run2/full/types.json`，配对与候选选 pair02 和 intent03，显式开窗选修复后的 NovaRFPortCache/run01 与 NovaRefWebCacheQA/repeat01。以上属于当时的录制。intent03、intent04 与 contrast01 已保留[同版复核命令](evidence/TASK-011-14.md#公开练习中的两种时钟)。旧版站点仍需分开复验。早期 local21 的测试用例缺失 repeat 所依赖的首次签发记录，保留原始失败 c55aae4c5bfba35d。补齐测试输入后另验缺件、摘要互换和顺序，不放宽校验。

**F6 开发副本和分配复用后的复验。** 同一工作站、同一类型目录摘要，输出路径沿用上面的仓外根。下表与前一轮和各子组有重叠，分别计数。所有录制输入、类型目录及登记的测试模块在各自检查前后保持一致。

| 入口与输入 | 结果 | summary.json SHA-256 |
| --- | --- | --- |
| `python -B tests/refactor/check.py --all --prepare-cards --out C:/NovaRefLead1bc89d64/local24` | 46 组，638 项通过，未跳过 | `c16752962f4e7feb9c997e6b988aed311829f3ae7785fa3d2631a0a80482052c` |
| allProof03，合并 28 份录制 | 38 组，209 项通过，未跳过 | `270b54ced8a373667277a3fa56790612bf73e28302f4f5bea5939f8b773ae17b` |
| author03，单独复验公开模型样本 intent04 的四份输入 | 6 组，34 项通过，未跳过 | `279f65ba3f92c1854ced8f66783ed0646205fba9b5b697dc61410d60d6034d68` |
| local25，独立 C# 工程的检查加入后 | 47 组，664 项通过，未跳过 | `7516212b134e7ad3ebc486ae4285036b95bf80fc6c591c93471769ac92c3545d` |
| allProof04，合并 29 份录制，含 b01 的五次 C# 运行 | 41 组，215 项通过，未跳过 | `6d28df01f08d2226603d595d149fe0d3e7e949c409ae2f5f28469f65b556e911` |
| allProof05，29 份录制中换用 b03 同版开发记录 | 41 组，215 项通过，未跳过 | `a81bfcc3b56f5b6f612379a1b3d16b159f45629b988d6a833606eabbb142f382` |
| author04，单独复验 intent04 公开样本和四项输入 | 6 组，34 项通过，未跳过 | `5ec9d5fc5de2924db4724d2ab3922e68607f74d3f9755fc1d5700ed40e71873f` |
| `python -B tests/refactor/check.py --all --prepare-cards --out C:/NovaRefLead1bc89d64/local26` | 48 组，670 项通过，未跳过 | `e8221f6ea75b19104c41e1177f0ad693854fe5f1dc77eabf5ce3e4daa02079b8` |
| allProof06，合并 30 项输入，含 wake06 和同版工程的交叉检查 | 45 组，221 项通过，未跳过 | `0762b250c246160014ef5914a916175f3174eb376af5380f79ce2864c2bb12e4` |
| allProof07，在 30 项输入上加入体验包的两种要求 | 46 组，229 项通过，未跳过 | `9a896d7c8b7b4bbb0a3c044066214ce8b81eef4d42b090ad04d248ff6c46545f` |
| allProof08，在 30 项旧录制上复验修正后的测试准备 | 46 组，229 项通过，未跳过 | `7f73ed635171c511ca7f78eb2225d2b184fa8294b3565a4f2f4a9e12256eb613` |
| lab311/allProof01，在 CPython 3.11.18 离线读同一批旧录制 | 46 组，229 项通过，未跳过 | `9647821dbb7f41621c087da5ed259a4bf49007b383ee0db724fb9499c20bb08c` |
| `python -B tests/refactor/check.py --all --prepare-cards --out C:/NovaRefLead1bc89d64/local28` | 49 组，679 项通过，未跳过 | `48be5c8cf7cfbec849bd18069a835830318a7453cc744fac129aeb7442760959` |
| author05，公开模型 intent06 与四项输入 | 6 组，34 项通过，未跳过 | `4fbdcaf071a501f6a99e3a8ec28d1024426f6d9286af7906f594fb4f6d20a2dd` |
| lab311/author06，公开模型 intent08 与四项输入 | 6 组，34 项通过，未跳过 | `b5b3caae38ebe3bc732f67c80e7d25af8c0001d1c9029d021c1c1d1f19341640` |
| author07，补齐错配拒绝报告后复验 intent06 | 6 组，34 项通过，未跳过 | `1a6cb02c5eef8e976b823756e238c0450616b67f7055b0cedc5f4bdb0537921d` |
| lab311/author08，补齐错配拒绝报告后复验 intent08 | 6 组，34 项通过，未跳过 | `a92ee5d65b0203afce0f8ad571488cb8ac810a3c8fb3f0e59424e418e9550b57` |
| lab311/full03，最低版本重新生成类型目录后执行 --all | 49 组，688 项通过，未跳过 | `77539e4567d162111d534d479233bc66b0e77107eb8b9a90dcffe294ed8fa9f9` |
| local30，默认版本重新生成类型目录后执行 --all | 49 组，688 项通过，未跳过 | `08219b3822ce5365a08a0e323c40c80620f885fee06a3183df08dfba3cc2613b` |
| lab311/allProof03，最低版本离线重验 30 份录制，含来源校验 | 46 组，229 项通过，未跳过 | `7546f2d312b768a642202062ab59e3c40cce02b99ddb35dad1ced411e5984e40` |
| allProof10，默认版本离线重验同一批 30 份录制 | 46 组，229 项通过，未跳过 | `be67852a2f9c5c5849fc8572376f3b2a7cf1e787ca6b54ba251a0fe045963e48` |

合并时沿用 allProof02 的声明、配对与显式开窗版本。新版候选使用 intent05 与其对应的 contrast02。按[画面与作用范围](#离线重验画面与作用范围)选择 cr01、fxbase 和新 full01，另加分配录制。最新合并使用 kit、interaction、flow、reopen、code 和 wake 的[同一批开发制品](#新开发版的重开与交互)。author05、author07 在 3.15.3 下回放由 3.11.18 采集的 intent06，lab311/author06、lab311/author08 在 3.11.18 下回放由 3.15.3 采集的 intent08。历史 author03、author04 保留原对照结论。通过回放只能证明证据与预期相符，[正式盲测](evidence/TASK-011-14.md#正式一次对照的结果)仍是两组各 0/60。

[安装示例](evidence/TASK-011-06.md#用安装件检查游戏代码示例)已经按文档原文编译运行。[同一窗口重开](evidence/TASK-011-14.md#重开和恢复的实测结果)已经独立重建，对四种失败分别验证旧局可用。[完整帧成本](evidence/TASK-011-09.md#复用后的十轮设备测量)中配对区间的托管分配减少约 63.42%，B 长稳的慢帧反而增加，保持现有选择。

**源码检查。** 本次改动中的 330 份 Python 脚本分别用两版解释器读取原始字节并编译。另用 `python -B scripts/library/check_lib_stl.py --root . --json` 为 85 份原生文件逐个传入 `--target`，自有实现 19、公共头 10、测试 56，缺件和违规均为 0。输入和结果见 `C:/NovaRefLead1bc89d64/source16/files.json` 与 native.json（fa9fbb544d7f9ddb）。静态检查不替代公共头编译、独立链接、第三方隔离或整包测量。另用 `python -B scripts/library/check_lib_readiness.py --root . --gate-mode engineering --json` 复查工程 14/14，通过。改用 `--gate-mode release` 返回 2，保留阻塞项。两份报告均为 25736577791440df，目录为 `C:/NovaRefStudy1bc89d64/lib07`。

## 批次与实测记录

- [01 普通工程对照](evidence/TASK-011-01.md)
- [02 声明与可写字段](evidence/TASK-011-02.md)
- [03 结构化源资产](evidence/TASK-011-03.md)
- [04 文件预览与包加载](evidence/TASK-011-04.md)
- [05 独立原生绘制](evidence/TASK-011-05.md)
- [06 可选 C# 组件框架](evidence/TASK-011-06.md)
- [07 场景、模板与异步归属](evidence/TASK-011-07.md)
- [08 控件、布局与动作](evidence/TASK-011-08.md)
- [09 特效计划和界面合成](evidence/TASK-011-09.md)
- [10 普通工程可观测性](evidence/TASK-011-10.md)
- [11 可验证的局部改写](evidence/TASK-011-11.md)
- [12 冷启动选择与恢复](evidence/TASK-011-12.md)
- [13 各端业务装载验证](evidence/TASK-011-13.md)
- [14 双卡端到端与盲测](evidence/TASK-011-14.md)

## 如何交证

- 按 [E10–E14 与现有预算](../../docs/roadmap.md) 先记录对象量、硬件、计时边界、采样批次和适用阈值。容量、帧耗、分配、首帧、包体与正确性分别判读。冻结输入后再跑候选，缺对照只报原始数据。另测保存到正确显示帧、读取文件、启动进程、跨语言调用、受影响实例和用户干预次数。
- 在各包的 `evidence/TASK-011-xx.md` 按[证据模板](../../docs/templates/EVIDENCE.md)写实际命令、环境、版本、反例、恢复操作、原始结果位置、未覆盖条件与复测人。父包和每个子项各有一行，验收号取同一包的 TEST-011-xx。表头沿用[LIB 证据格式](../010-library/evidence/TASK-010-01.md)的七列，依次为复核对象、用例、源码基线、制品标识、运行号、独立复核人、结论。复核人与执行者分开，未独立通过的项不得填 Done。
- 文档改动执行 `python scripts/check_docs.py` 与 `python -B -m unittest discover -s scripts -p "test_*.py"`。再分别查看 REF 与 LIB 看板，确认无环、没有替旧阶段提前关闭验收。这些检查只验证文档与调度。实现仍需完成[工程完成标准](../../docs/engineering/DEFINITION_OF_DONE.md)、[验证指南](../../docs/engineering/TESTING.md)和目标环境的真实测试。

本计划不预设交付日期。各包在取得第一组对照成本、可用设备和实际开发者后按依赖排期。业务后端无可行路径、须改变公开能力范围或突破原预算时，保存失败记录并按 [RFC](../../docs/rfc/README.md) 和 ADR 重审相应决定。
