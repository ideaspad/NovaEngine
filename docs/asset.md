# 资产管线与资源管理系统规范（Asset & Resource System）

> **REF 源数据入口**　[结构化源格式](adr/0037-structured-assets.md) 采用可读字段、稳定身份和显式引用。[开发预览](../specs/011-refactor/contracts/preview.md) 直接读普通数据，按需构建内存索引。下文离线烘焙与打包流程保留用于原链路、发行或确需处理的素材。

> **[ADR-0033](adr/0033-engine-library.md) 后续开发**　[源身份与烘焙](architecture/target/assets.md)定义目标契约。工程输入允许直接编辑。位置、内容摘要和 GUID 分开判断。运行时版本发布、旧租约与设备失效按[资源加载](architecture/target/delivery.md)执行。

> [方案评审稿](./design-review.md) · **所属总纲**：[architecture.md](./architecture.md) · **平台 VFS**：[platform.md](./platform.md) · **底层 RHI**：[rhi.md](./rhi.md) · **当前交接**：[HANDOFF.md](./HANDOFF.md) · **工程欠项**：[TECH_DEBT.md](./engineering/TECH_DEBT.md)<br>
> **核心原则**：资产生命周期与实体生命周期彻底分离；本地纯离线工具链，输入与输出均可在本地复现；同一份 `AssetHandle` 在加载前、水合中、加载后、失败回退及热重载全过程保持句柄稳定。

---

## 1. 完整资产数据流（开发离线烘焙 + 运行时异步水合）

下图和 §2 的接口片段为概念示意，§3 列出格式边界。本期以 §5 的「12 实施决定」和实际源码名称为准，正式目标为 Web（WASM + WebGL2）。

```text
[开发 / 离线烘焙管线 — tools/asset_baker/]
  Source Assets (.png / .atlas.json / .slang / .das / .rml / .rcss / .scene.json)
        │  1. 读取持久 AssetGUID 和导入配置
        ▼
  Asset Processor / Baker (纹理 NRG1、图集 NAT1，脚本与 Shader 由各自工具处理)
        │  2. 内容哈希缓存 (仅改动资产增量重烘)
        ▼
  Derived Asset Cache (.cache/derived/<platform>/<guid_hash>)
        │  3. 构建 Web 包，记录输入与制品摘要
        ▼
[运行时资源系统 — engine/asset/]
  Local Game Bundle (manifest.json + 资产文件)
        │  4. PAL::IAsyncVFS (res:// 异步读取)
        ▼
  AssetManager + Hydration (纹理占位 -> 安全提交点替换 -> RHI 延迟释放)
```

---

## 2. 运行时核心契约：`AssetHandle<T>`、状态机与异步水合

[Godot 加载器](https://github.com/godotengine/godot/blob/4.5-stable/core/io/resource_loader.cpp#L382-L424) 与 [PixiJS Assets](https://pixijs.com/8.x/guides/components/assets) 将加载、缓存和释放联系起来。启动 PNG 与烘焙资产可以有不同解码入口，但[上传租约](../engine/asset/hydration.cpp)的所有者、失效条件和恢复来源必须明确。[Web 启动模板](../templates/web/runtime2d_host.js.tmpl)还可单独读取 PNG。文件摘要只证明输入字节，复核时要追踪替换请求、最后一个读者和释放时点。旧上传完成晚于新版本时，只能释放旧请求持有的资源。

### 2.1 强类型代际句柄与资产表

[AssetManager](../engine/asset/asset_manager.hpp) 使用清单中的 `AssetKey` 和 `Content`。调用方先根据资源域、GUID、类型和变体解析条目。运行时句柄不写入场景文件。

| 动作 | 实际调用 | 处理方式 |
|---|---|---|
| 请求 | `manager.Load<Texture>(key, content)` | 检查 `Result<Request<Texture>>` 后取出 `handle`、`subscription` 和 `started`。已配置读取回调时由管理器发起，未配置时仅在 `started` 为真时派发一次。 |
| 完成 | `manager.Complete(ticket, bytes)` 或 `manager.Fail(ticket, error)` | 使用订阅的原票据。完成候选在所有者线程的安全提交点调用 `Publish(ticket)`。取消单个订阅调用 `Cancel(subscription)`。 |
| 查看 | `manager.Inspect(handle)` | 检查返回值，再读取状态和已发布版本。`AssetHandle<T>::IsValid()` 要求代次非零且索引不是 `UINT32_MAX`。通过这一检查后仍要核对管理器中的代次。 |
| 读取 | `manager.Acquire(handle)` | 成功返回 `ReadLease`。在租约有效期间使用 `Bytes()`，通过 `Ticket()` 确认版本。不能将字节视图留到租约结束后。 |

### 2.2 纹理占位与提交

[Hydration](../engine/asset/hydration.hpp) 负责单项可视纹理。先用 `Rebuild(device)` 建立设备资源，调用 `RequestTexture(key, content)` 申请纹理。首次等待期间通过 `Visual()` 或 `VisualView()` 取占位图。在可上传时检查 `Upload()` 的结果，按原票据调用 `Finish(ticket)`，后续绘制才使用已提交的版本。设备丢失后须重建。场景、脚本、输入配置和玩法判定数据不使用占位图，校验通过才允许启动。

### 2.3 并发、引用与取消

- 同一资源域按 `(guid, variant)` 索引，类型必须一致，版本和内容元数据相同才合并请求。Handle 为弱引用，场景、文档和常驻清单用 `ReadLease` 持有。新记录在本次提交前临时固定，调用方须在释放点前获取租约。卸载后旧句柄失效，复用槽位时分配新的 generation。借用不能跨提交点。
- IO 和解码回调仅写完成队列，携带 `(mountEpoch, index, generation, requestSeq)`。切包、释放、取消和重试会使旧票据失效。主线程核对四项和设备代次后再发布，先到的旧请求也不能覆盖最新请求。GPU 资源由上传桥创建，确保上传排在首次采样前，旧对象跟踪至最后一次 GPU 使用结束。
- 对输入字节、解码尺寸、并发任务、待提交字节及每帧上传量设上限。计算像素字节数前检查溢出。超限先推迟低优先级任务，必需资产无法满足时明确失败。GPU 恢复重建 payload，保持逻辑句柄不变。
- 并发预算分开核对调用方输入、复制中的临时载荷、待提交载荷和已发布常驻数据。复制前应有可核对的字节预留或等价的并发限制。预留转为待提交时只计一次，取消、换代、复制失败和发布后逐项核销。已入队字节不包含未入队的并发副本。
- 满队列同时完成多份候选，记录拒绝前后的真实分配峰值、旧票据被拒与释放后重试。另在 4,096 项全部可回收和部分有租约两种情况下，记录扫描次数、持锁时间、释放顺序及复用代次。验证挂载成功时全部固定的测试不覆盖全量回收。
- E09 反例包括 A/B 重载逆序完成、卸载复用槽、同名路径切包、解码失败和录制后立即释放。断言只发布最新版本、无旧回调写入、实体与 AABB 不变、引用最终回到基线。

---

## 3. 资产源格式与发布格式

| 资产类型 | 本地直接加载 | 离线烘焙发布格式 |
| :--- | :--- | :--- |
| **2D 纹理与图集** | PNG 由 Runtime2D 解码，图集描述由 Baker 导入 | Web 烘焙纹理 `NRG1`、图集 `NAT1`，RGBA8。现存 PNG 入口按 §5 迁移 |
| **着色器** | 离线 `Slang -> SPIR-V / GLSL ES 300` + `remap.json` | 统一二进制 `.nshader` 包（含多后端字节码 + 反射布局 + 校验 Hash） |
| **脚本** | `.das` 源码（`options gen2`） | `.das` / `Standalone Context AOT` C++ 静态产物 |
| **UI 界面** | `.rml` + `.rcss` 文本 | 预验证精简 `.rml/.rcss` 或二进制 AST |
| **场景 / Prefab** | 人类可读 JSON（便于 Git Diff 与 AI 编辑） | 开发期 JSON + 发布期紧凑二进制 `.nscene`（支持 Prefab Variant 差量覆盖） |

---

## 4. 本地 Game Bundle 规范（解耦引擎壳与游戏内容）

### 运行时容量与重建边界

针对 TASK-004-03 和 E09，旧版源清单因 64 个槽和单字依赖位图限制，在挂载前拒绝第 65 项。新版本支持 4 MiB 以内的 v1 源清单，每个资源域最多 4,096 项。清单条目、闭包与租约在堆上按需分配，运行时每页 64 槽，回收后复用槽位，页随资源域销毁。稀疏依赖图和最小堆确保每一步先绑定已就绪的最小 GUID。每个资源域保留独立容量和失败边界。候选解析、分配或绑定失败不能替换当前挂载，卸载后的旧票据仍须被拒绝。

本次扩容沿用 v1 JSON、单项 16 个直接依赖、句柄和票据字段、可选项环校验及同级排序。按 [ADR-0030](adr/0030-pre-release-iteration.md)，更换资产契约时同步更新生成器、读取端和夹具，重编全部消费者，从源全量生成清单并重新烘焙各目标包。挂载前拒绝异代输入，保留当前有效挂载。源清单及其运行时挂载与离线 CookedBundle 索引是两条路径，分别计数和验证。容量测试不承诺真实贴图驻留预算或设备帧耗。

按 [脚本构建模式](./scripting.md) 验证源码入口和静态入口，按 [运行壳成本矩阵](./roadmap.md) 另测完整库和独立读取端的序列化程序。开发解释器壳可以挂载和编译本地源码包。纯静态壳只接受已链接的程序及同代数据包。平台共用内容源，具体 Shader、可执行文件与分包清单允许不同。以下为现行开发包的字段示例，哈希在导出时由工具计算。

```json
{
  "bundleFormatVersion": 1,
  "engineAbiMajor": 1,
  "engineAbiMinorMin": 0,
  "scriptMode": "source",
  "requiredFeatures": ["scene", "ui-layout"],
  "gameId": "com.nova.bundle_sample",
  "title": "Bundle Sample",
  "logicalResolution": [720, 1280],
  "fixedTickHz": 60,
  "entryScript": "res://scripts/main.das",
  "initialScene": "res://scenes/main.scene.json",
  "assets": [
    { "guid": "0x0001", "path": "res://scripts/main.das", "type": "Script", "preload": true },
    { "guid": "0x0002", "path": "res://scenes/main.scene.json", "type": "Scene", "preload": true },
    { "guid": "0x1001", "path": "res://textures/player.png", "type": "Texture", "preload": true, "width": 64, "height": 64 },
    { "guid": "0x2001", "path": "res://ui/hud.rml",          "type": "UIDocument", "preload": true },
    { "guid": "0x2002", "path": "res://ui/hud.rcss", "type": "UIStyle", "preload": true }
  ]
}
```
- **清单预检**依次检查格式、ABI 主版本与最低次版本、能力子集、分辨率、固定频率、入口及其依赖闭包。当前 [v1 读取器](../engine/asset/bundle.cpp) 的最低次版本字段只表示 ABI 门槛。契约换代须核对格式和 ABI 身份，编号相同时还要比对布局与语义摘要，禁止仅凭最低次版本放行前代包。拒绝重复 GUID、规范化后同路径异名、类型不符、缺依赖与强依赖环。发布清单另含 API schema 哈希，各文件大小与内容摘要。摘要用于一致性检查，不能证明来源可信。
- **入口互斥**。由 [ScriptServer](./scripting.md) 显式分派。`source` 要求 `entryScript` 与 `compileSource`。`static` 要求 `resolveStatic`，用 `programId`、`programHash` 匹配预链接表，不读取外部脚本。缺入口或同时出现多种入口字段时拒载。布局壳可提供 ui-layout，纯模拟只使用独立声明的玩法入口或派生清单，禁止静默忽略必需能力。
- **程序恢复入口**。`serialized` 要求 `restoreProgram`，独立声明 `programAsset`、格式版本、上游提交、目标 ABI、注册模块/注解、策略、API 与依赖闭包摘要。能力不匹配即拒载，不能自动改走源码并计为序列化成功。它与 `source`、`static` 三选一。
- **区分内容同源与二进制相同**。逻辑清单关联玩法源码、场景、输入、资源 GUID 与规范语义；平台派生清单关联目标 Shader、脚本表示与压缩资产。跨平台比较逻辑清单和权威轨迹。同平台换包则比较运行壳、可执行模块与胶水哈希，要求它们在 A、B 两次运行中逐项相同。
- **切包失败**。候选根目录独立校验并准备必需数据，在无活动借用的边界切换挂载代次、资源域和 World。失败保留原包。记录并存峰值。若并存超限，原子热切换项失败，分析可共享只读资产、暂存字节和退休队列。独立的冷启动测量不计入热切换结果。
- **E09 换包反例**。A 构建后才提供 B 的新玩法逻辑。在同一运行壳内往返加载 A→B→A，逐次核对资产来源、场景和脚本执行轨迹。若 A 的晚到纹理覆盖 B、B 依赖预编译白名单中的专用函数、或需要替换 JS 胶水，判为失败。E09 允许重建 World，原世界的状态迁移另按 E08 判定。
- **跨模块提交**。本地换包与场景切换按[场景 §4.1.1](./scene.md)串行。上一 World 的 LoadPlan、按键捕获和脚本回调不能绑定到同槽位的新世界。资源域内可继续共享未改变的不可变字节，借用对象和上传票据不得跨域。发行热更新另按[打包 §6](./packaging.md)核验内容提交和回退，仅切换内存挂载不能作为发行更新成功证据。

## 5. 领域 12 工业化验收

### 已有证据与缺口

[COOK-03、06](../tools/asset_baker/evidence.md) 在 Windows 与 Node/WASM 读取同一批 1,108 个产物。[CHECK-02](../tests/check02_asset_evict/evidence.md) 记录并发暂存零超调，[CHECK-03](../tests/check03_bundle_peak/evidence.md) 用 NullDevice 验证双包峰值和 54 处分配失败恢复。[二维烘焙联测](../tests/e2e_asset_bake/evidence.md) 待复跑。[工程导出器](../tools/project_builder/nova_builder/pipeline.py)校验 PNG 的数据块、CRC、压缩流和扫描线。[回归用例](../tools/project_builder/test_runtime2d_builder.py)要求截断至 24 字节、缺失 IEND、错误 CRC 和损坏的压缩流均不能覆盖有效导出。

项目 PNG 切片表按完整纹理 ID 复制，初始化后可释放输入。[主视口和离屏视口](../engine/runtime_2d/runtime_project_textures.cpp)共用同一查询规则。显式 UV 优先。已声明表时找不到索引会撤销本次脚本步。同尺寸替换和设备重建保留表，带表改尺寸会拒绝。卸载成功后新注册的同 ID 纹理不继承旧表。项目 PNG 和烘焙图集分别验证。

### 12 实施决定

**现状。** [DATA-01](../tests/data01_cook_runtime/evidence.md) 已用独立驱动验证增量烘焙、双包切换和失败重试，上传验证用 NullDevice。正式 [Web 宿主](../templates/web/runtime2d_host.js.tmpl) 仍将 PNG 字节交给 [WASM 入口](../templates/web/runtime2d_main.cpp.tmpl)，再经 [Renderer2D](../engine/runtime_2d/renderer_2d.cpp) 直接解码上传。该路径无法证明正式游戏使用了烘焙包、租约或淘汰机制。以下是 DATA-01 接入正式游戏的实施顺序，沿用既有接口、格式和预算。

1. **先固定资源图和身份。** 在 [bundle.cpp](../engine/asset/bundle.cpp) 保留 GUID 到条目下标的哈希索引、反向邻接表和入度计数。全图按 Kahn 算法用最小堆取当前最小 GUID，逆拓扑标出入口场景、脚本及预载项的依赖闭包。源清单顺序不得影响绑定结果。可选项也查环，缺项或环报告 GUID 引用链。设条目数为 V、依赖数为 E，哈希均摊下排序耗时 O(E + V log V)，空间 O(V + E)。[烘焙索引](../engine/asset/cook/cooked_bundle.cpp) 维持独立限额和依赖在前的顺序，按 GUID 映射所需闭包。先按 §4 核算运行时容量，超限拒绝候选，禁止截断。路径只用于定位文件。
2. **合并加载，可插拔校验，保留版本高水位。** 在 [asset_manager.cpp](../engine/asset/asset_manager.cpp) 沿用每个 `(session, mountEpoch, world)` 独立的分页表和 `FlatHashMap`，查找均摊 O(1)。同一身份、类型、版本、尺寸及摘要只发起一次读取，复用已发布版本或共享在途票据。按 [RFC-0012](rfc/0012-p0-lean-playable-web-core.md) 保持“同键并发订阅合并、取消末位订阅才中止加载、超限显式失败”的行为契约而不锁死槽内固定 `readers[16]` 布局；将硬编码 6 假魔数的 `Valid()` 升级为可插拔校验器以放行真实 `.das`/`.rml`/`NAT1`/`NPF1`/JSON；**保留 `slot.expected` 版本高水位（严禁失败或取消后回退到旧版，保障 `test_asset.cpp:406-480` 中被取代的迟到 v3 必被 `StaleLease` 拒收）**，区分“已发布可读旧版”与“允许新请求的高水位”；`ReadLease` 独立载荷引用计数避免旧版钉死新版。
3. **在读取派发与完成之间排队。** 运行时按需接入 PAL `IAsyncVFS`（Web 宿主经 `fetch` + SHA-256 Producer 驱动），在派发前预留任务位、完成位与暂存额度。锁内只改索引、订阅与账目（避免持自旋锁分配与大范围扫描），锁外执行读取、解码与回调。沿用 `Complete` 的复制前预留与核销机制。所有者在安全点复核完整 `LoadTicket` 后执行 `Publish`。
4. **统一资产边界与破除依赖倒挂。** 按 [RFC-0012](rfc/0012-p0-lean-playable-web-core.md)，剥离零生产消费的 `BundleRuntime`/`Mount` 对 `nova_scene` 与 `nova_rhi` 的 `PUBLIC` 依赖，使资产核心真正不依赖场景或 GPU 后端。`CookedBundle` 使用紧凑 CSR 边表，`AtlasView` 解除 64 图块硬限并采用二分查找，运行时完整保留 `Tile` UV 与 `Premultiplied()` 语义，禁止丢弃图块信息后重包合成 `NRG1`。
5. **分开 CPU 发布与画面切换，明确 `Texture + TextureView` 单一所有权。** 按 [RFC-0012](rfc/0012-p0-lean-playable-web-core.md) 演进共享多纹理 `TextureHydrator`，统一持有并延迟退役成对的 `Texture + TextureView`（禁止 `Hydration::Drop()` 静默丢弃因活视图导致的 `DestroyTexture` 错误或由渲染器双头销毁），并在单份 CPU 像素载荷上核算全局每帧上传与 GPU 显存预算。设备丢失清空失效 GPU 对象，直接从有效 CPU 内容重建。切包依次走 `Prepare → Bind → AtomicCommit`，任一必需项失败仅回滚候选。
6. **沿用侵入式 LRU、驻留分级与事务热重载（Wave 9 `44e2f9d`）。** 命中或发布时移到尾部，O(1)。[asset_manager.hpp](../engine/asset/asset_manager.hpp) 支持三档 `AssetResidencyTier`（`Evictable` / `HighPriority` / `Pinned`）与 `SetAssetResidencyTier` / `GetAssetResidencyTier` 及可选 `Limits::totalBudgetBytes` / `Limits::maxPinnedBytes`：`Reclaim()` 按档优先回收 `Evictable`、次回收 `HighPriority`、绝不回收 `Pinned` 及加载中或仍有租约/上传固定引用的槽，预算预检失败关闭保持 **0 B 瞬时超调**，达到目标字节即停，最坏 O(V)。移除身份索引后槽位入空闲链。事务性运行期热重载提供 `ReloadTransaction` 与 `BeginAssetReload` / `CommitAssetReload` / `RollbackAssetReload`：暂存期预算预检与内容校验期间不触碰旧活载荷与现有 `ReadLease`，提交原子发布、推进版本高水位并安全退役旧载荷，回滚释出暂存字节且保留原活载荷与高水位。另提供零分配分类驻留统计 `QueryResidencyBreakdown()`（`ResidencyBreakdown` / `CategoryResidencyStats`）与 `InspectMemory()`，分开报告可淘汰载荷、各档固定字节、旧租约持有字节、页表驻留和 GPU 延迟释放，**不能把逻辑淘汰量当作进程 OS RSS 降幅**。无法满足预算时报告缺口，禁止强制回收活跃绑定。回归覆盖见 [test_asset.cpp](../engine/asset/tests/test_asset.cpp)。

**合入反例。** [资产单测](../engine/asset/tests/test_asset.cpp) 覆盖同键并发、取消最后读者、槽位复用，以及 v3 上传未完成时另一读者发起 v4、失败并同版重试。旧完成不得替换画面或退还新请求的额度。[CHECK-02](../tests/check02_asset_evict/evidence.md) 复测满队列与 4,096 槽全可回收、部分固定两组扫描成本。[CHECK-03](../tests/check03_bundle_peak/evidence.md) 与 DATA-01 注入坏包、末项绑定失败和上传内存不足。再从同一 Web 导出游戏验证直读 PNG 与等价烘焙纹理的像素、命中、得分和释放量。切换 A→B 失败后 A 仍响应输入，解除故障后可重试 B，随后回到 A。按 [REC-07、REC-08、REC-13](architecture/FAILURE_RECOVERY.md) 和 [性能预算](engineering/PERFORMANCE_BUDGET.md) 分列桌面、移动浏览器结果。

### 正式游戏验收目标

按[工业化验收总表](engineering/PRODUCTION_READINESS.md)执行 GAME-02、CHECK-02、CHECK-03 与 E09。

1. 从待验工程的 `nova.project.json` 入口按 GUID 展开依赖，报告缺项和环的引用链。缓存键包含源摘要、导入配置、工具与格式版本、目标平台及依赖摘要。改一张图，仅重烘该图及受影响的下游。损坏缓存后自动重建，同目标清单和载荷摘要须与干净构建一致。
2. 发布前按目标解码规则完整校验 PNG、图集边界和引用类型。截断图片、越界帧或缺失依赖均须阻止发布，报告路径、GUID 和原因，已有同代有效包仍可启动。
3. 按设备预设 CPU 暂存和 GPU 驻留两项字节上限，另限每帧上传量。异步复制和上传前分别预留，逐帧记录新旧资源与在途量，禁止瞬时超调。帧边界复核票据并切换，旧租约释放且 GPU 围栏完成后才回收。
4. 用同一导出程序在真实后端换图，留存包摘要、输入轨迹、前后帧及预算曲线。确认精灵变化、命中和得分一致。逆序回调或预算耗尽时保留最新有效画面，下一次输入生效，解除限制后重试成功，卸载排空后计量回到基线。
