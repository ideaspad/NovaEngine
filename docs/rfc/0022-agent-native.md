# RFC-0022 从游戏内容的可验证修改出发重构 NovaEngine

状态：架构方向已采纳，执行与验收按 [SPEC-011](../../specs/011-refactor/plan.md) 跟踪

## 范围与授权

2026-12-30，项目负责人将前述架构取舍交由设计方决定，要求把讨论成果纳入文档体系并制定详细重构计划。依据这项授权，采纳 [ADR-0034](../adr/0034-csharp-game-api.md) 的可选 C# 场景框架与冷启动业务更新边界、[ADR-0035](../adr/0035-agent-native.md) 的外部 Agent 开发与验证职责。资产编写和编码按 [ADR-0036](../adr/0036-data-assets.md)、[ADR-0037](../adr/0037-structured-assets.md) 执行。

保留 [ADR-0033](../adr/0033-engine-library.md) 的库式交付与游戏主导权。复核基线为 `22c2d92` 加 2026-12-30 共享工作区。项目负责人允许重选 UI 与 VFX 的库和实现。现有适配器作为首轮路径，替换须满足[同一批表现验收](../../specs/011-refactor/contracts/presentation.md)。上述决定不构成实机验证或发布许可。

## 资产编写入口的决定

2026-12-30，项目负责人明确不引入 TSX，也无需用 C# 代码描述 UI、VFX、Scene 和 Prefab，沿用传统数据资产。希望处理流程保持一致，允许保留 Builder，随后进一步明确不接受每次编辑都多一步构建。按 [ADR-0036](../adr/0036-data-assets.md)，普通数据修改到预览之间不要求运行 Builder。构建留在发布等明确需要产物的环节。加载实现、平台成本及其余架构调整仍待验证。

构建时处理与运行时反序列化可以并存。Unity 的构建输出包含序列化文件，Godot 支持装载场景资源后实例化，Unreal 将内容转成平台适用格式。Nova 的目标是统一字段、引用、校验和实例化语义。开发从文件取得数据，发行从包中取得数据。[Unity 构建内容](https://docs.unity3d.com/6000.0/Documentation/Manual/build-content-output.html) · [Godot PackedScene](https://docs.godotengine.org/en/stable/classes/class_packedscene.html) · [Unreal 内容转换](https://dev.epicgames.com/documentation/en-us/unreal-engine/cooking-content-in-unreal-engine)

## 历史实验与影响边界

以下记录用于复核取舍。该实验已退出正式候选，不要求安装其依赖。

以“同一模板放两次，移除第二处独有的附图，另做奖励按钮与火星数量的修改”为输入。构建期 TSX 生成可独立检查的 Prefab、UI 与 VFX 描述。构建器验证后再交给现有消费者。开发侧能按稳定身份找回调用处，运行时无需 TSX。检查重复 ID、坏引用、错误表达式、失败后重试、冷构建一致性和另一实例不受影响。

实验以独立目录运行。`tools/authoring` 只接收可信作者工程，仓外安装锁定的编译依赖。`tests/authoring/agent` 走现有构建器，另把 C# 消费器和 SDK 源编在同一程序集，使用内部帧构造。不能据此认定外部消费者只需公开 SDK。V05 只验证原有嵌套与独立附图的移除，未证明新增切片或覆盖嵌套叶子，场景、UI 和特效的验证范围分别报告。正式工程、原生 ABI、部署入口、现有身份账、预算和发布状态均保持原样。移除实验入口即可撤回，既有消费者继续按原契约运行。

## 第二轮审查

[实际技术框架审查](../architecture/agent-review.md)补充了普通游戏接入、业务结果判断、提案基线、TSX 条件与字段精度的反例。第一轮验证纳入项目声明的状态条件、可复现输入和独立断言。评测固定源格式，单独观察[新增工具能力](../architecture/agent-validation.md)的收益。

## 问题与目标

现有引擎已将应用控制权交给游戏，能追踪一部分原帧来源，工程资源也有稳定身份。风险集中在接缝处。显示结果的来源能否指向一次放置，能否只改那个字段，能否证明其它实例没变，能否在正式目标运行同一份业务。只换编辑器、换脚本语言、加一个模型插件都无法单独回答这些问题。

[目标架构](../architecture/agent-native.md)按 PRD-001 至 PRD-009 划分职责。PRD-006、PRD-008、PRD-009 的共同验收是能找到一次放置、限制修改范围、证明业务与画面符合预期。现有 FR-010-01 至 FR-010-14 保留原验收和状态。新增断言见 [SPEC-011](../../specs/011-refactor/spec.md)。

## 调研如何影响设计

以下前半句是原资料的机制，后半句是针对 Nova 的判断。没有根据框架流行度推断性能与开发效率。面向游戏客户端的比较要保留中文、设备、资源占用、冷启动与失败恢复。

### 内容从编写到执行

- Godot 的 PackedScene 保存节点时考虑所有权，Unity Entities 将创作数据在烘焙阶段转换为运行数据。我们可以共用 Scene 与 Prefab 的创建计划，单独定义装载、激活和卸载所有权。两者均不能直接证明 Nova 所需的跨场景引用行为。[Godot PackedScene](https://docs.godotengine.org/en/stable/classes/class_packedscene.html) · [Unity Entities Baking](https://docs.unity3d.com/Packages/com.unity.entities@1.3/manual/baking-overview.html)
- OpenUSD 可以引用其它层并叠加局部意见。开启场景图实例共享后，对后代的独立编辑受到约束。Nova 要在合并共享数据之前解析放置覆盖，不能为了节省一份数据而吞掉右侧覆盖。[引用与局部修改](https://openusd.org/release/tut_referencing_layers.html) · [实例共享的限制](https://openusd.org/release/api/_usd__page__scenegraph_instancing.html)
- TypeScript 允许指定 JSX 转换的导入源。React 也明确将 `key` 视作特殊属性。实验用自有 `jsxDEV` 构造器捕获位置，第一次直接使用 `key` 时资源键缺失，改用 `assetKey` 并增加反例。JSX 给出语法与工具支持，生命周期、绑定和执行时机要自己定义。[TypeScript jsxImportSource](https://www.typescriptlang.org/tsconfig/jsxImportSource.html) · [React 特殊属性](https://react.dev/warnings/special-props)
- 标准源码映射解决生成位置与原位置的对应。一个调用点循环生成多个放置时，还需记录资产、放置链、数据行键、参数层和版本。封闭构建需要明确工具和输入，依赖固定版本、冷构建比对与执行隔离各解决不同问题。[ECMA-426](https://tc39.es/ecma426/) · [Bazel Hermeticity](https://bazel.build/basics/hermeticity)
- Roslyn 增量生成器能按输入组织生成过程。建议把公开声明先投影为契约数据，再分别生成静态工厂、资产字段校验规则与工具说明，避免运行游戏才能得到目录。[Roslyn 增量生成器](https://github.com/dotnet/roslyn/blob/main/docs/features/incremental-generators.cookbook.md)

### Web 前端有价值的部分

- json-render 用目录限定可用组件和动作，Storybook 将组件与示例信息输出为可读取的清单。Nova 默认给每个导出控件一组可以运行的状态，包括空、加载、错误、禁用和长文本。Agent 可先查当前项目的组件，再写候选。资产描述同样要能在离线工程里直接维护。[json-render Catalog](https://json-render.dev/docs/catalog) · [Storybook Manifests](https://storybook.js.org/docs/ai/reference/manifests)
- 设计变量可以用类型、引用和分组表达。建议项目持有主题，控件库持有键盘、焦点、复用和禁用行为。允许游戏复制修改外观，而交互测试继续适用。主题变更要能列出受影响的控件和重新布局范围。[Design Tokens Format 2025.10](https://www.designtokens.org/tr/2025.10/format/)
- React Native 把生成、提交和挂载区分开。Yoga 只解决盒子的位置与尺寸。Nova 借鉴分阶段提交，复用现有图形后端、文本和设备测试。自有 UI 方案需另外证明输入、布局缓存、文字测量与嵌入画面的一致性。[React Native 渲染过程](https://reactnative.dev/architecture/render-pipeline) · [Yoga 的范围](https://www.yogalayout.dev/docs/about-yoga) · [RmlUi 项目](https://github.com/mikke89/RmlUi)
- Three.js TSL 将着色计算写成可组合节点，区分构建语言的控制流与目标执行逻辑。Nova 只借用这种表达方式。粒子速度、取样时间和分支要形成显式节点，不能在构建时随机一次就让所有粒子相同。[Three.js Shading Language](https://github.com/mrdoob/three.js/wiki/Three.js-Shading-Language)
- Playwright Trace Viewer 将操作和前后快照联系起来。MCP 工具可声明结构化输入与输出。Nova 应保留游戏原帧、输入、命令和来源的对应关系，再把同一操作投影为 CLI 和可选工具协议。协议本身无法证明游戏结果或授予写权。[Trace Viewer](https://playwright.dev/docs/trace-viewer) · [MCP Tools](https://modelcontextprotocol.io/specification/2026-07-28/server/tools)

### 业务更新的真实约束

Native AOT 官方限制包括动态程序集加载。微软说明 .NET 11 的 MAUI iOS CoreCLR 配置使用 ReadyToRun 与解释器。裁剪依赖构建时能看见的代码。候选方向是预编译宿主、显式保留允许调用的 API、验证受限业务模块。MAUI 的事实不证明 Nova 自定义宿主能在裁剪后的设备包加载未见过的程序集。需在旧包构建完成后再制作新业务样本。[Native AOT 限制](https://learn.microsoft.com/en-us/dotnet/core/deploying/native-aot/) · [iOS 解释器](https://learn.microsoft.com/en-us/dotnet/maui/macios/interpreter?view=net-maui-11.0) · [动态加载与裁剪](https://learn.microsoft.com/en-us/dotnet/core/deploying/trimming/incompatibilities#dynamic-assembly-loading-and-execution)

Apple 审核指南 2.5.2 对下载、安装或执行会引入或改变功能的代码有明确限制。Google Play 限制自行更新及从 Play 之外下载可执行代码，对解释运行的代码也有条件。冷启动、签名和解释器均不能自动获得渠道许可。实际发布要按具体分发场景复核，不满足时关闭入口并登记该能力缺口。[Apple 审核指南](https://developer.apple.com/app-store/review/guidelines/#software-requirements) · [Google Play 设备和网络滥用政策](https://support.google.com/googleplay/android-developer/answer/16559646?hl=en)

## 用同一组问题比较备选

所有方案都用两卡、长列表、程序化关卡与领奖状态序列验证。必须能说明编辑是否局部、失败是否保住旧版本、工程代码在哪执行、对四端性能和维护有什么影响。以下为待验证判断。

| 方案 | 局部修改与正确性 | 成本与信任边界 | 升级、撤回和建议 |
| --- | --- | --- | --- |
| 传统数据资产 | 可直接定位字段、资源引用及覆盖层，允许批量工具生产 | 不必为读取数据执行项目代码，需维护格式和迁移检查 | 采用。引擎自有结构化资产默认严格 JSON，沿用身份账与引用校验，按[数据模型](../../specs/011-refactor/data-model.md)迁移 |
| 构建期执行 TSX | 组合灵活，生成结果与源表达式可能多对一 | 额外工具链、隔离、失效计算与回写成本 | 已排除，保留实验反例 |
| 构建期执行 C# 描述资产 | 可共享类型，仍需查明产生数据的调用和运行条件 | 需要执行创作代码，原生项目也要考虑构建侧托管依赖 | 不作为资产入口，保留 C# 游戏代码及按需程序化创建 |
| 静态解析受限 TSX 或在玩家端执行 TSX | 前者需维护另一种语言，后者会把交互逻辑分散到两处 | 增加工具或运行时的长期维护成本 | 已排除 |

### 选定路径与复核条件

1. **场景层归属。** 全部原生化会让直接路径依赖 Store。全部交给项目会重复生命周期测试。引擎交付可选 C# 场景框架，原生 World 独立使用。用相同输入比较对象量、调用次数、持有成本、回调差异和空项目依赖。
2. **表现选型。** 先验证现有 RmlUi 与粒子路径。若无法解释布局、命中或发射结果，或超出设备预算，再比较替代实现。保留同一批长文本、输入法、嵌入特效及真机成本证据。
3. **自动改写上限。** 在写入授权和基线有效时，只自动修改独占字段或明确的放置覆盖。共享模板整项改动需明确指定影响范围。外部数据行和程序化对象分别报告来源与可改范围。无法唯一指向可写源时先拒绝。
4. **业务后端。** 首期仅替换已有公开契约内的业务实现。解释器、预编译和裁剪组合要分别拿到桌面、移动设备、浏览器和渠道结果。平台无法满足时重审分发策略，保留原验收定义。

## 影响、撤回与下一次评审

生产者为原生模块、SDK 和项目作者。直接消费者包括声明生成器、前端、烘焙器、发布工具、宿主、游戏与外部工具。跨模块变动聚焦于声明目录、内容计划、来源索引、提交与开发会话。具体实施依赖、复现命令、环境、数据所有人和删除旧路径的条件见[实测及迁移](../architecture/agent-validation.md)。维持 [ADR-0030](../adr/0030-pre-release-iteration.md) 的未发布期成套重建规则。切回已验证实现时保留工程源、身份历史和失败用例，不要求双写资产。

本轮不追加通用编辑器、模型训练服务、新的游戏 AI、存档、联网、物理、导航、三维或其他已排除系统。工程操作不能推导出上传项目或发布客户端的权限。当前实验对正式依赖、公共 ABI、默认构建、发行预算零变更。后续新增正式依赖需明确版本、许可证、包体、可替换边界和维护责任。

按[重构计划](../../specs/011-refactor/plan.md)复核声明目录和可验证修改。保留同一任务的基线与新路径数据、首次无法解释的反例和四端业务更新清单。按[普通工程验收](../../specs/011-refactor/contracts/agent.md)分别标记通过、失败和缺证。
