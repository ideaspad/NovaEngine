# AI-Native 与本地 QA 闭环规范（Local AI Probe）

> **[ADR-0033](adr/0033-engine-library.md) 后续开发**　[开发会话](architecture/target/devtools.md)定义目标契约。应用帧单步与同会话回执取代强制模拟步。保留旧协议作对照。编译在工具侧，实际控制仅开发目标可用，逻辑热更按项目能力选择。

> [方案评审稿](./design-review.md) · **所属总纲**：[architecture.md](./architecture.md) · **脚本集成**：[scripting.md](./scripting.md) · **UI 自省**：[ui.md](./ui.md)<br>
> **核心理念**：不依赖任何云端模型服务、云端编排或云端沙箱；通过 6 个本地确定性控制原语与机器可读语义快照，打通 **“AI 读文档 -> 写 `.das + .rml` -> 编译诊断 -> Headless/GPU 操控与 DOM 检查 -> 保留状态热更 -> 回归验收”** 全链路。

---

## 1. 为什么专门设计 `ProbePlugin`（而非让 AI 盲猜像素）

1. **精准弥补 `daScript` 语料短板**：大模型对 `daScript` 的预训练语料密度不及 TypeScript/Python；通过锁定 `options gen2` 现代花括号风格 + 提供自动生成的精简 `DAS_GAME_API.md` + **`CompileCheck`** 结构化 JSON 报错，测量首次通过率、修复轮数与人工干预。
2. **语义 + DOM + 像素三重观测**：不仅支持 GPU 离屏截帧（看画面），更原生导出实体 AABB、所有脚本 `[observe]` 业务状态以及 **`RmlUi` DOM 计算框与越界列表**，纯模拟壳检查玩法，布局型 Headless 另查 UI 排版与命中，真实 GPU 确认最终像素。
3. **共用固定步进路径**　目标是通过 Runtime2D 开发壳驱动游戏原有固定步。当前 `LocalProbe` 通过独立世界的 `StepFixedTicks` 步进，正式接入要求见下文「24 实施决定」。

---

## 2. 六项控制原语与会话管理接口草案（`engine/ai_probe/`）

开发态观察必须关联请求、会话、世界、设备和提交帧。回读期间切换世界或设备时，旧请求作废，不能把新一帧标成原操作的反馈。采集失败不得重放模拟。采集正确性与独立盲测效果分别判定，后者按 [PILOT-03](../specs/009-industrial/work.md)保留真实分母。

以下为设计草案。实现以[进程内接口](../engine/ai_probe/ai_probe.hpp)与[本地 CLI](../tools/qa_cli/nova_qa.py)为准。草案中的签名和 stdin/stdout JSON-RPC 不作为已交付接口。

```cpp
namespace nova::probe {

struct CompileCheckReport {
    bool                                     ok = false;
    double                                   elapsedMs = 0.0;
    Array<scripting::ScriptDiagnostic> diagnostics; // file / line / column / code / message
};

struct StepReport {
    uint64_t    startTick          = 0;
    uint64_t    endTick            = 0;
    bool        ok                 = true;
    uint32_t    nanDetections      = 0; // 自动扫描 Transform/Velocity 是否出现 NaN / Inf
    uint32_t    scriptExceptions   = 0; // 捕获 daScript 运行时异常
    uint32_t    capacityOverflows  = 0; // PersistentPool / DeferredQueue / ScriptHeap 超限
    uint32_t    assertionFailures  = 0;
    uint64_t    stateHash          = 0; // 确定性状态指纹（供 Replay 回归比对）
    Array<String> errors;
};

struct LocalPatch {
    struct FileUpdate { String virtualPath; String newContent; };
    Array<FileUpdate> files; // 支持 .das / .rml / .rcss / .json 配置补丁
};

struct HotReloadReport {
    bool        committed         = false; // false 表示未发布。旧版本是否正常需另行验证
    uint32_t    migratedInstances = 0;
    uint32_t    preservedFields   = 0;
    uint32_t    droppedFields     = 0;
    double      reloadTimeMs      = 0.0;
    Array<scripting::ScriptDiagnostic> diagnostics;
};

class IAIProbe {
public:
    virtual ~IAIProbe() = default;

    // 1. 静态语法与类型检查（daScript 编译前端 + RmlUi 模板解析，不修改运行态）
    virtual CompileCheckReport CompileCheck(Span<const StringView> virtualPaths) = 0;

    // 2. 驱动完整 C++ Core + daScript 固定步长模拟（若传入 expectedFixedDt 不匹配则拒绝执行防静默偏差）
    virtual StepReport StepHeadless(uint32_t ticks, Optional<double> expectedFixedDt = {}) = 0;

    // 3. 导出完整语义快照 JSON（实体 + [observe] + RmlUi DOM + 帧/内存统计）
    virtual String InspectSceneJson() const = 0;

    // 4. 协议层先验 session、权限、请求 ID 和来源，再按目标 tick 走正式路由
    virtual Result<void> InjectInput(WorldKey world, uint16_t playerId,
                                     Span<const pal::InputEvent> events) = 0;

    // 5. GPU 离屏截帧（纯 CPU Headless 必须明确返回 ErrorCode::UnsupportedPlatform，严禁伪造截图！）
    // 返回任务号，完成事件带 frameId、tick、deviceEpoch、PNG 或错误
    virtual Result<uint64_t> CaptureFramePng(uint32_t maxWidth = 720) = 0;

    // 6. Tick 边界事务热重载（保留 [export]/[observe] 状态，失败回滚旧版本）
    virtual HotReloadReport HotReload(const LocalPatch& patch) = 0;

    // 会话管理操作，独立于六项原语。回放组合 Reset + InjectInput + Step
    virtual Result<void> ResetWithSeed(uint64_t seed) = 0;
};

} // namespace nova::probe
```

---

### 2.1 调用边界与失败语义

仅开发档提供本地标准输入输出，禁止远程访问。日志走 stderr。会话开始协商协议版本、构建档、功能位、sessionId、WorldKey、Bundle 摘要和当前 tick。请求包含 id、会话、世界代次、方法和参数，响应以 id 对应结果或结构化错误。变更请求串行，拒绝过期版本与重复 id。Reset 使旧世界引用和未完成请求失效。

| 操作 | 可用条件 | 完成判据 |
| --- | --- | --- |
| CompileCheck | 带前端的工具进程 | 在候选资源域内检查，返回逐文件诊断，不改活动 World |
| InjectInput / StepHeadless | 可控模拟会话 | 校验目标 tick 和总步数，失败返回最后完成 tick 与首个失败原因 |
| InspectScene | 已发布快照 | 附带 tick 与能力，缺少 DOM、GPU 或耗时用 null，禁止伪填 0 |
| CaptureFrame | 真实 GPU 且支持回读 | 请求返回任务号，提交完成后关联实际 frameId、tick 与 PNG，超时或设备重置返回错误。同步包装仅供非渲染线程工具使用 |
| HotReload | 开发档且具备对应内容能力 | 核对基线与补丁根目录，准备和提交分离，在 tick 间隙返回实际结果。暂停时允许无活动借用的控制泵提交，不能隐式推进玩法 |

**截图来源**　[QA 工具](../tools/qa_cli/qa_core/session.py)的 `headless` 记录 `captureSource=none`，`offscreen` 记录 `software_offscreen`，两者均为 `gpuReadback=false`。它们只验证命令、归档和软件回放。显式选择 `gpu` 而无真实回读能力时返回 `UnsupportedPlatform`，不输出替代像素。旧记录缺少来源时不得推断为硬件截图。

真实截图须能从 PNG 追溯到构建和内容摘要、会话、世界、输入序号、tick、布局版本、设备代次与提交帧号。使用该帧消费的快照比对命中框、得分文字和画面，不能拿回读完成时的最新状态配图。跨局、设备重建前遗留或未完成的请求均不能通过。回读证明该帧的像素，实际呈现时间另行测量。

InjectInput 与 [Input §4](./input.md) 使用同一规则。显式 tick 不接受 0，批次全量预检后才入队，排队成功和实际消费分别记录。注入后 Reset 再复用相同槽号，旧输入必须取消。受控会话隔离真实设备输入，布局壳点击必须对照命中元素、动作序号与得分变化。纯模拟只接收可映射事件或权威回放，缺少 DOM 时拒绝界面点击。测试存档按会话独立分区，切包后还要校验 gameId。

本地补丁仅允许当前测试包的允许目录与扩展名，限制文件数、大小、步数、诊断和输出体积。禁止任意原生路径、命令执行、加载原生插件和写真实玩家档。未审查的生成内容应在独立受限测试进程内运行，设置外部超时、内存上限与可销毁的数据目录。编译期宏也需要隔离，语言策略无法单独阻止进程卡死。Probe 不采集令牌、真实存档或未经筛选的用户文本。

### 24 实施决定

**现状**　[LocalProbe](../engine/ai_probe/ai_probe.cpp) 自建计分世界，已按设备代次检查 GPU 帧号。[Runtime2D](../engine/runtime_2d/runtime_app.cpp) 提供 `Snapshot`、`QueryHudLayout` 和按需回读。布局查询只返回矩形与统计，无法单独证明该帧的中文文本。下列步骤沿用 PROBE-01–08，供开发壳接入与复核，实测范围见 §5。

1. **先隔离控制入口。** 仅本地开发壳装配 [Probe](../engine/ai_probe/CMakeLists.txt)，Shipping 不链接实现或注册命令。CLI 负责编排、归档，测试程序裁决。世界所有者串行校验会话、世界代次、递增请求号与能力，拒绝重入。输入走原路由，每会话最多排队 64 项，整批拒绝超限。一次步进 1–600 个固定步。脚本补丁仅在安全边界提交。采样、轮询和失败重试均不得驱动额外模拟步。
2. **再关联游戏提交帧。** 在开发壳对接 Runtime2D 的实际固定步和 HUD。布局完成后、提交该帧时，按任务号保留会话、世界代次与键、包摘要、已消费的动作序号、tick、状态指纹、屏幕与布局版本。复制本次断言用的 DOM 文本和命中框，借用视图不得跨查询。用 `RequestReadback` 与 `ConsumePendingReadback` 读取同次提交的颜色目标，下一帧覆盖前固定像素。按设备代次和实际提交帧号核对回读，缺失或错配即失败，禁止从最新 DOM 或另一个计分世界补齐。
3. **最后处理取消与回收。** 软件与 GPU 回读共用一个在途槽，忙时拒绝新请求并保留原票据。提供者返回待定时让出控制权，最多轮询 120 次，第 121 次取消。成功重置世界、设备失效或关闭会话时取消旧任务，迟到票据不得清除新任务。新提交在同一设备代次内按帧号递增，新代次允许从 1 开始。对同一张已提交的图，可以串行申请不同请求号重读。重读必须使用原会话、世界代次、世界键、tick、输入序号、布局版本、屏幕版本和状态摘要。关闭后重开或换世界，旧票不得领取新结果。重复读的同一帧不算新的呈现样本。[QA 校验](../tools/qa_cli/qa_core/session.py)按世界和设备代次分别归档，验收的独立帧样本仍要求帧号严格递增。由宿主保证提供者活得比 Probe 久，完成或取消时释放任务引用，GPU 暂存区等围栏完成或设备销毁后回收。

**开销与反例**　只在请求时回读。[PNG 编码](../engine/ai_probe/png.cpp)按 RGBA8 的宽 W、高 H 线性遍历，宽度上限默认 720，任一边不得超过 4096。峰值同时计入 4WH 字节源像素、PNG 输出和设备暂存，另记提交、等待、编码耗时。归档后释放帧，失败后检查在途数与分配余额。[协议回归](../tests/blind/test_ai_probe.cpp)应拒绝同代次重复帧 41，丢失后接受新代次帧 1，等待期间推进一步仍返回原 tick 和布局，再采一帧确认新输入。另验超时、编码分配失败后重试及重置后旧票据。协议替身只验证关联与回收。真实硬件、正式游戏和独立作者或模型盲测分别按 §5 留证。

## 3. `InspectSceneJson()` 输出示意

以下数值为协议样例，未做性能测量。矩形为逻辑坐标 `[left, top, right, bottom]`，64 位字段以字符串传输。Wave 3（`3130eaf`）在 [ai_probe.hpp](../engine/ai_probe/ai_probe.hpp) / [ai_probe.cpp](../engine/ai_probe/ai_probe.cpp) 通过 `DiagnosticsSources::telemetryCollector` 与 `LocalProbe::SetTelemetryCollector` 接入 C23 [TelemetryCollector](../engine/diagnostics/telemetry.hpp)：当开发档采集器非空且对应子系统存在样本时，`InspectSceneJson()` 额外附带确定性 `"jobs"`、`"uiTheme"`、`"vfx"`、`"scripting"` 快照字段（带单调序号）；Wave 10（`7b9bf47`）在采集器具备 `MemoryResidencyTelemetry` 样本时附带 `"memoryResidency"` 节（`sequence`、`totalActiveBytes`、`globalPeakBytes`、`liveAllocCount`、`refusedFreeRetries`、`lastTrimReclaimedBytes`、`lastTrimSkippedPinnedPools` 及 8 桶 `sizeHistogram` 数组）；Wave 12（`30f3c5c`）进一步在采集器具备 `FrameTimingTelemetry` / `RenderBatchShaderTelemetry` 样本时附带 `"frameTiming"` 节（`sequence`、`p50Us`、`p95Us`、`p99Us`、`maxUs`、`meanUs`、`sampleCount`、`hitstopActive`、`timeScaleMilli`）与 `"renderBatchShader"` 节（`sequence`、`totalBatches`、`mergedDrawCalls`、`breaksByTexture`、`breaksByPipeline`、`breaksByBlend`、`breaksByScissorClip`、`psoCacheHits`、`psoPrewarmHits`、`psoColdCompiles`、`psoMaxColdCompileUs`，64 位整数均以无损字符串编码）。未采集的子系统省略不伪填 0，Shipping 下与 Probe 一起严格编译剔除且 **0 泄漏符号**（回归见 [test_ai_probe_telemetry.cpp](../tests/ai_probe/test_ai_probe_telemetry.cpp)、[test_ai_probe_shipping.cpp](../tests/ai_probe/test_ai_probe_shipping.cpp) 与 [tests/ai_probe/verify.py](../tests/ai_probe/verify.py)）。

```json
{
  "sessionId": "example",
  "worldKey": "0x0000000000010001",
  "tick": "240",
  "seed": "42",
  "stateHash": "0x9f4a21c8b703d102",
  "stats": {
    "aliveEntities": 42,
    "drawCalls": 3,
    "batchBreaks": 2,
    "cpuFrameMs": 1.84,
    "scriptHeapBytes": "65536",
    "deferredOverflowCount": 0,
    "droppedBacklogSeconds": 0.0
  },
  "entities": [
    {
      "handle": "0x0100000100000001",
      "name": "Player",
      "tag": "player",
      "position2d": [360.0, 1100.0],
      "aabb2d": [344.0, 1084.0, 376.0, 1116.0],
      "observed": { "score": 30, "hp": 3, "alive": true }
    }
  ],
  "uiDom": {
    "viewport": [720, 1280],
    "metricsRevision": "3",
    "layoutRevision": "17",
    "overflowElements": [],
    "elements": [
      { "id": "score_label", "tag": "span", "text": "得分: 30", "rect": [24, 24, 180, 56], "visible": true, "clickable": false },
      { "id": "btn_restart", "tag": "button", "text": "再来一局", "rect": [260, 620, 460, 680], "visible": false, "clickable": true }
    ]
  }
}
```

---

## 4. `DAS_GAME_API.md` 文档生成与盲测闭环流程

### 4.1 面向 AI 的最小契约文档
- 由 `tools/binding_generator` 从 `ClassDB` 导出的 `api_schema.json` 自动生成 **`DAS_GAME_API.md`**，目标控制在 **~4000 Tokens**（用指定 tokenizer 实测记录，不为压 token 牺牲接口清晰度）；
- 明确列出可用引擎 API、内置组件字段、`options gen2` 允许子集（禁止 `unsafe`、全局变量、复杂编译期宏）、`RmlUi` 数据绑定语法，并附带 **3–5 个在锁定版本逐个编译验证的小范例**。

### 4.2 诚实可复现的本地 AI 盲测闭环（对应 E08）

实际项目的脚本先按[构建器的开发入口](packaging.md)运行 `nova_build.py check-script`。QA 的 `compile-check` 使用特定夹具与接口，不能据此确认其他项目的 `entryScript` 已通过。Wave 3（`9ccd9ea`）在 [nova_qa.py](../tools/qa_cli/nova_qa.py) 与 [qa_core/pipeline.py](../tools/qa_cli/qa_core/pipeline.py) 新增 `preflight` 子命令以及 `build`、`run`、`replay`、`session-qa02` 的可选 `--preflight` 预检门禁，在运行期 QA 前统一调用 `nova_build check` 与 `vfx-preflight` 输出结构化预检报告并在校验失败时阻断后续步骤（回归见 [test_qa_cli.py](../tools/qa_cli/test_qa_cli.py)）。

下图描述目标流程。可用子命令以 [QA CLI 入口](../tools/qa_cli/nova_qa.py) 为准。

```text
只给 AI 提供 DAS_GAME_API.md + 未提供源码的新玩法题目
  │
  ▼  1. AI 生成 .das 玩法脚本 + .rml/.rcss 界面
  ├──> nova_qa compile-check  ──(若有编译错: 返回结构化 JSON 给 AI 修正，记录轮次)
  ▼  2. 运行与自动化验证
  ├──> 注入输入、固定步进、检查快照 (检查逻辑状态、动作响应、得分、UI DOM 是否越界)
  ├──> [GPU 模式] nova_qa capture-frame (检查实际渲染画面)
  ▼  3. 局部热重载验证
  ├──> AI 修改局部数值/行为规则 -> 执行热重载 -> 验证 score/实体状态保留且新规则生效
  ▼  4. 归档完整证据
       保存：题目、模型/版本、上下文 Token 数、生成/修复次数、断言通过率、人工干预记录（绝不用小样本宣称统计成功率）
```

### 4.3 E08 盲测与故障归因

评审前固定题目、允许的工具、运行预算与隐藏断言。SDK 示例和正式盲题分离，不给出样例游戏实现。至少覆盖一项新玩法、一项 UI 交互和一次保留状态的规则变化。首次提交不计修复轮次，收到诊断后每次重新提交算一轮。保留原案 1–2 轮无人介入修复语法与类型错误的目标，超过两轮仍可继续修复，原指标记录未达标。记录模型与上下文、首次编译结果、修复轮次、总耗时、工具错误、人工改动和最终断言。

- **区分失败来源**。用人工编写的独立参考解运行同一断言，检查 SDK 表达能力与测试工具。参考解通过不能冲销盲测失败。若两者都失败，先定位最早出错的接口与环境。
- **观测互证**。同一会话关联输入序号、逻辑 tick、状态快照、布局版本及真实 GPU 帧。得分字段正确但标签未更新、元素存在但被裁剪、热更回复成功但仍运行旧逻辑，各自判失败。
- **防止选择性报告**。按事先登记的全部任务报告分母，保留超时、失败与人工介入。另列无人介入成功数、辅助成功数、未完成数与基础设施阻塞。无模型或 GPU 只能给出相应分项结果。

## 5. 领域 24 的工业级验收

**现有证据**　[PROBE-08 专项](../tests/probe08_gpu/evidence.md)已记录桌面 Vulkan 与 WebGL2 硬件回读。[专项场景](../tests/probe08_gpu/probe08_gpu_scene.hpp)按 DOM 矩形画色块，尚未验证正式游戏得分文字。[七次离线提交](../tests/blind/evidence.md)均为预制回放。[Shipping 隔离检查](../tests/harden_ai_probe/evidence.md)覆盖专项目标。

**待验收**　按[工业级验收总表](engineering/PRODUCTION_READINESS.md)分别提交以下证据。

1. **PROBE-08**　在使用 [PROBE-08 计分规则](../tests/probe08_gpu/verify.py)的 Runtime2D 开发构建中按 §2.1 关联实际消费的输入序号、状态指纹、DOM 文本与提交帧 PNG。按 [E08](roadmap.md) 从 10 分热更后再命中至 30 分，核对中文标签实像。另从 10 分破坏末项绑定，确认旧按钮只加 10 分一次。重置后拒收旧帧并复验新帧。
2. **BLIND-03**　由独立出题人封存断言，真实模型仅凭公开接口和新题完成 §4.3 回合。逐轮归档诊断、耗时、人工介入与截图，保留全部失败及超时。
3. **发行剥离**　逐目标归档 Shipping 包摘要、链接图和导出表。使用同源开发构建作阳性对照，确认发行包未链接 Probe、未开放控制入口，仍能正常游玩。
