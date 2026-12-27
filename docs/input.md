# 输入动作与映射系统规范（Input System）

**LIB 输入边界**　按 [ADR-0033](adr/0033-engine-library.md) 和[应用帧](architecture/target/runtime.md)分配输入。入队、有效焦点、开帧交付、UI 消费和游戏消费分别留证。以下 tick 分配和回放只适用于旧驱动或自选固定步的项目，保留队列容量、捕获、取消及压力反例。见 [V02 和 V07](../specs/010-library/contracts/README.md)。

[总纲 §4.1、§5](architecture.md) · [平台](platform.md) · [屏幕坐标](camera.md) · [UI 与窗口栈](ui.md) · [Probe](ai-probe.md) · [交付总表](engineering/PRODUCTION_READINESS.md) · [当前交接](HANDOFF.md) · [工程欠项](engineering/TECH_DEBT.md)

## 1. 数据流与拦截优先级架构

[Runtime2D](../engine/runtime_2d/runtime_app.cpp) 在初始化时装配路由命中和指针回调。[输入适配器](../engine/runtime_2d/input_system_2d.cpp) 连接键盘、鼠标和触摸设备，按需连接手柄。[窗口和 HUD](../engine/runtime_2d/runtime_app_input.cpp) 先检查控件和模态屏障。程序化点击只在窗口未拦截且游戏未暂停时才向输入层合成一对按放事件。固定步候选和失败重试见[事务测试](../engine/runtime_2d/tests/test_input_transaction.cpp)。

[Web 宿主](../templates/web/runtime2d_host.js.tmpl) 保留物理键、指针身份和取消事件，将微秒拆成两个 32 位字。[Web 桥](../templates/web/runtime2d_main.cpp.tmpl) 还原时间并校验宿主与运行库身份。低字进位、真实长会话及各设备输入须分别验收。初始路由记录实际会话与世界身份。切换成功后重新发布作用域，销毁旧捕获和待投递输入。失败的切换保留旧输入。

### 14 实施决定

按 [INPUT-01 至 05、ROUTE-01 至 04](../specs/004-m3/work.md) 与 [FIX-05、WIRE-06、DATA-04](../specs/009-industrial/work.md) 顺序接通下表。遵循[指针取消语义](https://www.w3.org/TR/pointerevents3/#the-pointercancel-event)和[控件捕获语义](https://docs.unity3d.com/6000.0/Documentation/Manual/UIE-Capture-Events.html)。以下为实施目标，现有模块证据见 §6。

| 顺序与源码落点 | 所有者与交接条件 |
| --- | --- |
| 1 · [平台桥](../templates/web/runtime2d_main.cpp.tmpl) 与 [原始事件](../engine/input/raw_events.hpp) | Web 将画布局部 CSS 坐标换为宿主逻辑坐标，Android 按同版表面参数从视图像素换算。保留设备类型、指针身份、按钮、物理键、重复标志、真实 Down、Move、Up、Cancel 和单调时间。桥两端一起迁移为高低两个 32 位字还原微秒，旧胶水与新 WASM 混用须在启动时拒绝。 |
| 2 · [InputSystem2D](../engine/runtime_2d/input_system_2d.cpp) 与 [ActionMap](../engine/input/action_map.cpp) | 运行时按实际会话、世界和玩家装配路由，登记触屏及手柄设备。调用方传类型化映射，缺一半或冲突则拒绝整表，显式无绑定时只保留通用路由。取消自动填入玩法动作。调用方先显式传原绑定再迁移，系统控制也通过上下文声明。 |
| 3 · [Runtime2D](../engine/runtime_2d/runtime_app.cpp)、[InputRouter](../engine/input/input_router.hpp) 与 [窗口栈](../engine/ui/window_stack/ui_window_stack.cpp) | 运行时装配同步 `RouteHooks`。路由器只记捕获键及不透明目标，UI 持有窗口和控件代次，按顶层窗口、遮罩、普通 UI 顺序命中。仅未消费的事件进入动作映射。回调只交付值和候选命令，禁止重入路由器。输入模块不链接 RmlUi。 |
| 4 · [Web 模板](../templates/web/runtime2d_host.js.tmpl) 与 [运行时入口](../engine/runtime_2d/runtime_app.cpp) | 真实输入统一走第 3 步，连通后移走宿主按钮名、HUD 快照命中、固定 P 键、单指点击识别及桥内按钮编号分支。程序化点击仅作注入适配，按同一路由投递一对带身份的边沿，禁止再直调 HUD 或补发鼠标事件。旧按钮名由调用方在外层解析。 |
| 5 · [固定步与恢复](architecture/FAILURE_RECOVERY.md) | 用 §4 的候选和提交规则替代独立递增的路由步号与单个待执行布尔值。逐项传播采集、路由、消费错误。提交成功才确认动作和 UI 命令。接口、回放格式或模板 ABI 改动先登记版本、兼容输入和回退方案，同版模板与运行库一起切换或撤回。 |

## 2. 核心对象模型与接口

以 [raw_events.hpp](../engine/input/raw_events.hpp)、[action_map.hpp](../engine/input/action_map.hpp) 和 [input_router.hpp](../engine/input/input_router.hpp) 为现有接口依据。平台文档的桥接草案不要求另建一套输入系统。

| 对象 | 所有权与有效期 |
| --- | --- |
| `DeviceId`、`InputScope` | 设备槽与代次一起标识连接。一个路由器绑定一个 session、完整 WorldKey、player 和来源。手柄默认独占，共享键鼠按调用方声明分配。重开或切世界先终止旧捕获，再换作用域，迟到事件不得转送。 |
| `HostEvent`、`RawEvent`、`RouteStamp` | 平台只交付值，主线程独占队列和路由状态。异线程回调经有界交接后才入队。记录目标步、版本、设备代次、来源、序号和相对微秒。跨线程不借用浏览器事件或 UI 对象。 |
| `ActionDef`、`InputBinding` | 调用方定义稳定 ActionId、stableBindingId 和规范化控制码。加载成功复制定义，显示名称和 OS 键码不作动作身份。值类型沿用 Button、Axis1D、Axis2D、Pointer。 |
| `InputContext`、`ContextToken` | 上下文归持有令牌的系统或窗口。令牌只移动，析构或显式弹栈释放，重复释放无副作用。 |
| `ActionFrame` | 当前 `Step` 返回只读借用，有效至下一次成功发布、切换世界或路由器销毁。跨步回放、恢复及异步诊断各自复制所需值，禁止保留借用指针。 |

### 2.1 声明项目动作

调用方在项目的 `runtime2d.actionMapJson` 指定资源。[项目构建器](../tools/project_builder/nova_builder/action_map.py) 根据动作类型、控件和上下文生成静态表，显式配置使用 `ExplicitRequired`。Wave 10（`0ed53cd`）在 `validate_project_map` / `compile_project_map` 扩展支持可选 `analogCalibration`（`validate_analog_calibration`）、命名 `profiles`（上限 8 档，支持逐动作覆盖并校验冲突）与 `combos`（`chord`/`sequence`，上限 32 组、每组最多 8 步，见 [test_action_map.py](../tools/project_builder/test_action_map.py)）。控制码、上下文、动作、配置档、连招或绑定不合法时中止导出。更改表后须重建宿主和原生库或 WASM，旧包的脚本热换不会更新映射。触点按设备槽读取，鼠标滚轮用纵向轴，详见 [RFC-0019](rfc/0019-runtime-transactions.md)。

直接装配时提供动作与绑定两张表。`ExplicitNoBindings` 只接受两张空表，保留通用路由。兼容策略 `LegacyDefaultFallback` 仅在两表都为空时填充默认键位。只给一张表始终拒绝。

## 3. 原始队列、处理器、交互状态机与防误触机制

### 3.1 原始事件队列、时钟与合并红线

- [RawQueue](../engine/input/raw_events.cpp) 默认预分配 4096 条。仅相邻且设备、指针、控制码、移动类型及完整 RouteStamp 相同的移动允许合并。跨布局、控制记录或边沿禁止合并。待判定拖动、划出或多指手势时保留中间采样，防止移出又移回被压成静止。Down、Up、Cancel、连接、断连均逐条保留。
- 满队列沿用全局 `Resync`，计入积压和触发事件，返回 `OutOfCapacity`，清除歧义记录。按序取消捕获、按住、组合、未确认边沿及缓冲，等待实际释放或明确设备同步。边沿或捕获池耗尽也须显式报错并消除残留，禁止发布半批动作。单设备正常断连仅撤销该设备贡献。
- 墙钟只量采样与延迟。按单调序号排序，同微秒事件不互换。回拨累计 `clockResets`，相对时间不倒退，失焦后重置采样基准。权威判定只用固定步，菜单交互用 UI 未缩放时间。系统重复键及 IME 组合、提交交给文本焦点，玩法不产生重复按下沿。焦点转移时撤销旧动作。

### 3.2 绑定处理器、摇杆整形、输入缓冲与 Coyote Time 边界

- 装载时拒绝重复标识、冲突绑定、非有限采样参数及无效区间，保留旧表和版本。校准后按径向或逐轴死区处理。径向模长不大于内阈值时输出零，其余按方向乘以钳在 0 到 1 的相对幅度 `(模长 − 内阈值) / (外阈值 − 内阈值)`。缩放、限幅和按下释放滞回顺序固定。按 MaxMagnitude、SumClamp 或 LastChanged 聚合，等值用较小绑定 ID 打破平局。Wave 9（`ad15939`）在 [action_map.hpp](../engine/input/action_map.hpp) 新增 `AnalogStickConfig` / `AnalogStickResult` / `IsValidAnalogStickConfig` / `ShapeAnalogStick2D`（支持径向内死区、外饱和、可选逐轴死区与轴向吸附、指数响应曲线 `responseGamma >= 1.0` 及单位圆钳位，遇到 NaN/Inf 失败关闭）及 `ComputeBufferTicks`。
- 缓冲步数为配置秒数乘固定频率后向上取整（`ComputeBufferTicks`）。零表示不缓冲，正数 N 从按下步起含该步共 N 步，末步仍可消费。消费写独立记录，取消立即清除。落地步、离地宽限和每次离地可起跳次数归调用方，输入层只交付动作。Wave 9（`ad15939`）在 [input_router.hpp](../engine/input/input_router.hpp) 提供有界零分配 `ActionInputBuffer`（`RecordPress`、`RecordFromFrame`、`PruneExpiredNs`/`PruneExpiredTicks`、`HasBufferedAction`/`HasBufferedActionAtTick`、`ConsumeBufferedAction`/`ConsumeBufferedActionAtTick` 及结合土狼宽限窗口的一次性消费 `ConsumeWithCoyoteWindow`，防止提前跳跃/攻击重复触发）。

### 3.3 上下文栈、Pointer Capture 与 Release Latch

- 项目中的 `ui_modal` 分组由 `ProjectConfig.modalInputGroup` 标识，零表示未声明。普通状态在优先级 800 屏蔽这一组。独立模态屏障不占用普通上下文槽，只放行同组且控件未消费的键。未声明分组时全部拦截。优先级不低于 901 的适用过滤仍然生效，包括优先级 1000 的手动暂停。顶层模态变更时先撤销旧组的按住状态。固定步中发生的切换在提交或丢弃后生效，重试仍使用冻结的候选。输入焦点已消费的键不能再触发模态动作或普通玩法。
- UI 文本焦点、模态屏障与显式系统白名单优先。动作上下文按优先级降序，同级后压入者先处理。沿用 PassThrough、ConsumeMatched、BlockLower。模态默认阻断下层，关闭时仍按住的键和非中性轴须先释放或归中，之后重新激活。
- Down 时按设备代次与指针号锁定目标，并核对按钮。平台捕获保证继续接收事件，逻辑归属由路由器保持。滑出后仍送原目标，按钮越界即撤销点击资格，拖动可继续。匹配 Up 仅在同一有效对象内且未被其他手势占用时触发点击。次键释放不能完成主键捕获。
- 系统取消、提前丢失捕获、失焦、进入后台、设备丢失、目标销毁、模态抢占或布局代次切换时，每个受影响捕获只发一次 Cancel，清理组合和缓冲并停止相关触觉反馈。后续重复取消、释放或同深度替换窗口均不得补发点击。

## 4. 分配 tick、捕获与双层回放契约

1. **每宿主帧**按序处理控制记录和原始事件。使用[相机](camera.md)已提交的表面、安全区与布局版本，宿主逻辑坐标只逆变换一次，黑边不建立捕获。表面换代先取消旧捕获，再启用新变换。上下文和映射切换前排空旧批，变化对同批后续事件可见。
2. **零步与暂停**期间菜单可操作。普通零步帧保留有序边沿，目标为最后成功提交步加一。进入暂停撤销未消费的受阻操作，下一 First 应用 Cancel。暂停期间不积累玩法动作，恢复后遵守释放锁存。真实输入错过本步采集点另计迟到次数。
3. **固定步事务**在 First 冻结本步候选 `ActionFrame` 和 [UIActionEvent](ui.md) 序列，按来源序号及同源序号内的顺序合并。Down、Up、Down 同步出现应有两个按下沿，最终 held 为真。布尔值只作摘要。保留只读候选和消费游标，PostUpdate 成功后与世界、内核步号共同提交。失败保留上次成功发布，恢复游标和缓冲，以相同候选重试，禁止重做 UI 命中或投递两次。后续输入隔离排队。取消或换世界时废弃失效候选。
4. **原始回放**用 `ReplayRaw` 重走命中与映射，另存原始批次、表面、字体度量、布局、映射和上下文版本、控制操作及每帧步数。**权威回放**用 `ReplayLogical` 注入量化帧，运行时配套交付已确认 UI 业务命令，绕过设备和命中。普通轴单位为 1/32767，设计坐标单位为 1/256 像素。版本、来源、步号和作用域预检失败则整批拒绝。实时、原始与权威回放每轮三选一。
5. **显式注入**仅在开发或测试壳授权后于目标 First 前进入相同路由。错世界、过期、来源冲突或容量不足整批拒绝，禁止改投下一步。Shipping 不链接 Probe。回放和诊断不记录密码框输入与原始 IME 文本。

## 5. 触控手势、手柄、改键与行为验证

[模块已有证据](../engine/input/evidence.md)覆盖分指捕获、手柄槽、组合轴和改键。下面定义交互判据，完整手势组合及宿主设备能力仍待验证。

- Press、Release 按序处理。Chord 只组合相同玩家、作用域与有效上下文中的控件，最后一个必要按键按下才触发，按声明决定是否消费成员动作。Hold、Repeat、MultiTap 的起点、间隔和超时使用所属时钟，取消清空计数，OS 重复不推动计数。宿主只可将重复按下标为 repeat。释放必须到达路由，即使原始事件带有重复次数。Android 将 ACTION_MULTIPLE 留给系统处理，禁止把它当作按键释放。左右修饰键、主键区和小键盘按不同物理键上报。
- 单指先保留 Tap 候选。以目标坐标系的起点和声明阈值判断 Drag、LongPress，任一胜出即撤销互斥候选。第二指加入同一互斥组后取消单击，用两点距离和方向判断 Pinch、Rotate，初距为零时等待有效样本。多指中途退出不回退成点击。独立区域可并发，虚拟摇杆由 UI 处理锚点和死区，输出标准 Axis2D。
- 手柄重连使用新代次，触觉通道按宿主能力检查强度、时长与取消。缺能力显式返回不支持，触控或键鼠替代由调用方选择。运行期改键须等原设备释放，取消、超时、断连、冲突均保留旧表。冲突解决和必需返回动作由调用方确认。只更新运行期副本，遵循 [ADR-0016](adr/0016-drop-save.md)。
- **事务性改键、命名配置档与组合/连招匹配（Wave 9 `ad15939` + Wave 10 `6bb3fd1`）**：[action_map.hpp](../engine/input/action_map.hpp) 与 [input_router.hpp](../engine/input/input_router.hpp) 提供事务性运行期改键 `BeginRebind()` / `StageRebind(change, policy)` / `CommitRebind()` / `RollbackRebind()`（`RebindChange`、`RebindConflictPolicy`：`Reject` / `Swap` / `Overwrite`、`RebindConflictInfo`）及命名绑定配置档（`RegisterProfile` / `UnregisterProfile` / `SwitchProfile` / `ActiveProfile`，上限 `kMaxBindingProfiles = 8`），提交与切档均保持当前按住键边沿不损坏；另新增有界零分配 `InputSequenceMatcher`（`ComboPattern`、`ComboKind::Chord` / `ComboKind::Sequence`、`Evaluate` / `EvaluateFrame` / `RecordActionPress`，上限 `kMaxComboPatterns = 32`、`kMaxComboSteps = 8`），支持时间窗与严格顺序判定，覆盖回归见 [test_input.cpp](../engine/input/tests/test_input.cpp)。Wave 10（`6bb3fd1`）在 Runtime2D [input_system_2d.hpp](../engine/runtime_2d/input_system_2d.hpp) / [input_system_2d.cpp](../engine/runtime_2d/input_system_2d.cpp) 与 [runtime_app_input.cpp](../engine/runtime_2d/runtime_app_input.cpp) 完整接通上述能力（`BeginRebind`/`StageRebind`/`CommitRebind`/`RollbackRebind`、`RegisterProfile`/`UnregisterProfile`/`SwitchProfile`/`ActiveProfile`、`SetAnalogStickConfig`/`ShapeAnalogStick`/`FeedGamepadStick`、`ConfigureInputBuffer`/`ConsumeBufferedAction*`/`ConsumeWithCoyoteWindow` 与 `RegisterComboPattern`/`LastComboMatches`/`HasComboMatch`，在回滚时不泄漏缓冲项且切世界/模态/失焦自动清理陈旧状态），回归见 [test_input_transaction.cpp](../engine/runtime_2d/tests/test_input_transaction.cpp)。

## 6. 领域 14 的交付验收

**成本与所有权**　按每个路由器统计 16 个设备、4 个手柄槽、32 个捕获、16 个上下文、64 个动作、256 个绑定、每步 4096 条边沿的现有限额。初始化时报告队列容量乘单条记录大小、路由状态、帧副本及回放缓存的实际字节数。按玩家和世界分列峰值。预热后采集、路由、动作发布不得隐式扩容。记录每帧分配、遍历绑定数、队列高水位、合并、丢弃、重同步和迟到次数。单玩家 200 个绑定、每帧 256 条原始事件的 CPU p95 ≤ 0.5 ms 为待测参考值，单列 UI 回调、记录复制开销。按 [BUD-03](engineering/PERFORMANCE_BUDGET.md) 用输入序号关联目标步、提交令牌和实际呈现时间，缺呈现时间标未测。

沿用 FR-004-01、TEST-004-01。从[输入单测](../engine/input/tests/test_input.cpp)、[加固回归](../tests/harden_input/verify.py)到 [Runtime2D](../engine/runtime_2d/verify.py)、[窗口栈](../tests/ui_window_stack/verify.py)和 [Web 宿主](../tests/web_host/verify.py)逐级复核。下表是验收要求，历史夹具只覆盖其真实路径。

| 反例 | 必须观察到的结果 |
| --- | --- |
| 改掉全部控件 ID、绑定与暂停键，点击任意普通按钮，再在空白处操作 | 无需更改模板。前者只有一条 UI 命令且无玩法边沿，后者只按调用方映射处理。 |
| 按下后拖出又移回、失焦、旋转、切语言、丢设备或同深度更换窗口 | 分轮验证旧操作零触发。失效捕获仅取消一次，恢复后首次有效点击只命中一次。多指取消不影响独立区域，旧设备代次被拒。 |
| [REC-05](architecture/FAILURE_RECOVERY.md) 暂停前或暂停中按住映射键，连续零步再多步，消费缓冲后注入固定步失败 | 恢复后松开前轴为零，重按仅一次。另验末步消费、下一步过期、取消失效。失败步不改已发布帧，重试与无失败对照逐步一致。 |
| 容量 2 时送三条不可合并事件，另测 4097 条边沿、时钟回拨和微秒跨越 2³² | 满队列计丢弃 3 条及一次 Resync，边沿溢出无部分提交。时钟回拨可观测，跨低字边界时间继续增加。下一次完整按放恢复。 |
| 键鼠、双指、组合键及手柄断连交错，按 30、60、120 Hz 分轮回放 | 固定相同目标步，对比玩家、动作边沿、量化值、UI 命令及世界状态，报告首个分歧。拒绝重号、串世界及同轮双重注入。 |

按 [ADR-0024](adr/0024-four-platform-delivery.md)，Windows、Android、iOS 与 Web（桌面和移动浏览器以同一 Web 制品摘要分测）均为正式游戏交付与开发验证目标，须按各平台分别实测键鼠/手柄、真机软键盘、中文组合输入及多指触屏取消。依据 [ADR-0022](adr/0022-showcase-regression.md)，使用现有模块夹具和构建器合成输入检查引擎。没有调用方制品或原生宿主尚未重建/落地时保留正式集成与整局指标缺口。

### Web 编辑键与文本焦点

当前输入框接收 `deleteContentBackward`、`deleteContentForward`、`insertLineBreak` 和 `insertParagraph`。隐藏编辑节点随焦点代次更换。先核对两段代次及当前焦点，再按一次按下和释放投递。同一次浏览器编辑的 `beforeinput` 与 `input` 只生效一次。实体键盘已持有该键时不再合成按键。

单行输入框由控件处理提交。多行输入框收到主回车或数字键盘回车后，只有消费事件的编辑器仍在前台且代次相同才补一个换行符。组合输入及 Ctrl、Alt、Meta 快捷键不补换行。见[迁移与重建](rfc/0019-runtime-transactions.md#web-输入框删除与换行)。
