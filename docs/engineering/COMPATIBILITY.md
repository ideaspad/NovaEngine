# 版本兼容、迁移与回退验收

适用于 [PRD-001、002、004、005、007](../product/PRD.md) 的离线二维交付。按 [D5](../design-review.md) 逐个版本组合判定。长期 ABI 兼容窗口、公开 SDK 支持年限和宿主最低版本待负责人确认。下表列出专项记录与复测条件，未覆盖的组合标为未测。

按 [ADR-0020](../adr/0020-core-scope.md) 与 [ADR-0024](../adr/0024-four-platform-delivery.md)（取代 [ADR-0021](../adr/0021-drop-native-windows.md)），升级验收覆盖 **Windows、Android、iOS、Web（桌面和移动浏览器分别运行同一 Web 包）** 四个正式交付与开发验证目标（当前尚未重建/落地的原生导出与运行壳诚实标未测）。已移出的小游戏适配层、鸿蒙模板与自研动画数据不构成当前兼容承诺。旧项目若显式依赖移出能力，升级前列出依赖和改造步骤，拒绝不支持的配置时须保留旧包。

## 图形制品与内部接口

按 [RFC-0013](../rfc/0013-rendering-architecture.md) 和[原生设计](../rfc/0014-native-graphics.md)规定目标组合。此表用于迁移验收，不记录已通过的运行结果。

| 边界 | 同版组合 | 不兼容处理 |
|---|---|---|
| 预热清单 | [工程声明及生成规则](../architecture/SHADER_PACKAGE.md)统一 `shaderPasses` 输入与预热清单 v2。内置入口、生成器和宿主均按同一规则处理 | 正式入口拒绝 v1 和未知版，旧工程将非空 `shaderVariants` 和 `requiredShaderVariants` 迁移成显式配对的源声明后重新导出。保留旧版工具与对应包用于回归 |
| Shader 载荷 | Web（ESSL）、Android（GLES3 ESSL / Vulkan SPIR-V）、Windows（D3D12 DXIL）使用 NVSH v1。iOS Metal 目标库使用 NVSH v2 | 版本正确仍须匹配语言、目标、方向、入口与摘要。错配拒载，禁止套用另一端载荷 |
| 内部 C++ | 管线描述尾部增加版本化可选引用，设备虚表及外部 C ABI 保持不变 | 引擎、后端、运行壳、工具、直接与间接调用者和测试代理同版重编。禁止跨二进制边界按旧尺寸读取 |
| 设备命令和缓存 | 流、屏障表、上传区间及完成令牌限同构建、同设备代次 | 排空或走丢失流程，销毁旧派生缓存。只凭 CPU 侧资产与包描述重建，不能回放失效流 |

切换时保留上一组可用的生成器、宿主、引擎、清单与制品。校验新组合后原子替换。失败保留有效挂载或恢复完整旧组合，随后复核同一画面和下一次输入。

## 兼容矩阵

| 边界 | 已有样本与限制 | 变更时的验收条件 |
| --- | --- | --- |
| C++ API | [实体句柄桥](../../tests/entity_handle_compat/evidence.md) 在 x64、wasm32 验过同会话一基索引转换，旧数据迁移未验 | 用旧消费者源码单独包含新公共头，干净重编并运行。签名、所有权或错误语义改变时给出替代调用和迁移示例。对象布局改变须重编全部使用方 |
| C ABI | [ABI-COMPAT-01 至 05](../../tests/abi_compat/evidence.md) 覆盖静态 C99 插件与 v1.0、v1.1、v1.2 测试表，[SUST-03](../../tests/sust03_compat_migration/evidence.md) 已专项验证 WASM 静态插件和 Windows 动态库装卸 | 同主版只追加尾字段。用未重编的旧插件验证新宿主，反向测试缺少必需函数、前缀过短和版本不符时拒载。WASM 静态插件核对旧版对象与新宿主链接后的版本协商、拒载与回滚 |
| 资产格式 | [COOK-03、06](../../tools/asset_baker/evidence.md) 沿用 v1，旧读者容量为 256 项，新读者已读取 1,108 项 | 先升级读者，再发大包。对照 256、257 项及损坏包，检查 GUID、依赖闭包和摘要。超限拒载须保留活动包，退回旧读者时配套恢复旧目录 |
| Schema 与脚本绑定 | [RELOAD-01 至 03](../../tests/reload_dascript/evidence.md) 在 daScript 0.6.6 验过字段迁移与整批撤回，0.5 未测 | 按 [字段身份](../architecture/DATA_MODEL.md) 保留 TypeGUID 与 stableFieldId。新增字段验默认值，改名验旧值，类型冲突或绑定签名失配须拒绝整批。重生成绑定并核对目标布局、API 摘要和调用结果 |
| 工具链与宿主 | 句柄桥使用 GCC 15.1.0、Emscripten 3.1.41-git、Node 26.8.1。历史第三款游戏已验证桌面 Headless Chrome 158。原工程已退役，后续须按新制品重新核对 | 工具升级后从同源输入重新烘焙、编译、导出。按系统、设备、浏览器和 GPU 版本分列首帧、中文输入、暂停恢复和回放。移动浏览器单独留证 |

## 每次升级怎样验收

**迁移旧工程。** 旧版[构建器](../../tools/project_builder/nova_builder/pipeline.py)在根配置和 `runtime2d` 均缺少 `simulationMode` 时会选 `default-sandbox`。本轮[驱动选择](../architecture/GAME_BOUNDARY.md)要求构建器与[宿主](../../engine/runtime_2d/runtime_app.cpp)显式选定驱动。缺模式且无自定义实例时拒载，不能隐式进入沙盒。以下是迁移与复测条件，[ADR-0017](../adr/0017-game-boundary.md) 仍为提案。

- 在旧工程副本中盘点依赖内建模拟的计分、角色和关卡规则，先将所需行为移到工程侧。Web 脚本工程在 `nova.project.json` 根层设置 `simulationMode` 为 `script-driven`，消除与 `runtime2d.simulationMode` 的冲突。用 `entryScript` 指定导出 `on_step` 的脚本，将入口和依赖列入 `requiredProjectFiles`。按[导出说明](../packaging.md)重新编译，核对清单、[模板](../../templates/web/runtime2d_main.cpp.tmpl)编入的模式和首步轨迹。仅更改 `runtimeMode` 或构建档无法选择玩法驱动。
- 自行装配的宿主通过 `ProjectConfig.simulation` 提供 `IGameSimulation`，保持实例存活至退出完成。分别移除驱动、制造声明冲突、破坏脚本入口，核对构建阶段能识别的错误均阻止替换输出，启动阶段发现错误时不推进首步。旧包不得静默改按纯脚本解释。

**核对状态边界。** 本轮保留[公共快照布局](../../engine/runtime_2d/runtime2d_types.hpp)、字段 ID 和 C ABI 表布局。[解释档](../../engine/runtime_2d/script_bridge_das.cpp)和[静态档](../../templates/web/runtime2d_nano_aot_host.cpp.tmpl)均容纳 16 个脚本字段。满载覆盖已有 ID 应成功，新增第 17 个 ID 返回 `OutOfCapacity`。在同一步先改旧值再超限，核对导出状态与上次提交一致，修正后重试只提交一次。静态档改脚本须重新编译。

**隔离插件候选。** [C ABI 宿主](../../engine/extension/nova_extension.c)每个宿主只有一个活动令牌。签发新令牌会替换旧令牌，入口失败清理新增注册和分配不会恢复旧令牌。需要保留旧局时，在独立宿主中准备候选并隔离插件状态，禁止向活动宿主提前签发替代令牌。注入注册失败后清理候选，用旧实例再调用并验证最终可销毁。若无法隔离，保留旧包，改用整包重启切换。SUST-03 的专项结果不能证明同宿主双令牌并存。

**验证升级和撤回。**

1. 提供方与消费者按[接口目录](../architecture/API.md)冻结旧版 A 和候选 B 的源码、依赖锁、工具、运行壳、内容及摘要。逐项登记 A 读 A、B 读 A、B 读 B、A 读 B 的预期结果，可选兼容、显式迁移或拒绝。破坏性变更先按 [RFC](../rfc/README.md) 说明替代方案和撤回条件。
2. 在独立目录准备候选，保留原件。注入迁移中断和最后一项绑定失败，核对活动摘要、字段和订阅不变，再执行一次旧操作。[E08](../roadmap.md) 可用得分 10 的旧局验证，升级成功再命中应得 30，升级失败再命中应得 20。
3. 演练提交后回退。按[交付约束](../packaging.md)核对签名、吊销与最低安全版本。停止分发 B，将入口切回允许使用的 A 目录，逐项核对 A 的清单、宿主脚本、WASM 和资源摘要。冷启动并重放 A 的首个有效输入，对照旧轨迹。禁止在 B 壳内补默认驱动或混装 A 的资源。旧版不可用时进入修复流程。按[证据模板](../templates/EVIDENCE.md)记录实际版本对、输入、预期、实测、首次差异、恢复结果与独立复核人。
