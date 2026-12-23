# 表现脚本双桥与正式工程消费

[RFC-0016 §4](../../rfc/0016-presentation.md) · [脚本与反射](../../scripting.md) · [P01、P21、P23](../../../specs/presentation-work.md) · [V04、V09、V11、V17](../../engineering/PRESENTATION_ACCEPTANCE.md)

本文是待评审的实现方案。以下函数名、类型、布局和示例供 P01 冻结行为，P21 才生成绑定，P23 才接入项目。没有新增可调用 API、二进制格式或实测结论。保留[固定步原子性](../../adr/0018-failure-recovery.md)与[时间域](time-events.md)，所有表现查询只供表现脚本使用，不能让绘制成功、异步到达或动画事件决定权威玩法。

## 1. 先复现当前断点

以 `7a737b2` 的[现有调用](../../../tests/fixtures/p0_hud/p0_hud_world_rules.das#L65)为输入，选择默认资产 0，挂接 UUID 高低字 (1,1)，一次发射 8 个粒子。这仅定位现有断点。本代正例改用显式非零 GUID，0 作为拒绝输入。

| 位置 | 当前行为 | 应交付的改变 |
| --- | --- | --- |
| [脚本世界接口](../../../engine/runtime_2d/script_world_api.hpp#L226)与[解释桥](../../../engine/runtime_2d/script_bridge_das.cpp#L871) | `stage_vfx_event` 将 ID、UUID、位置、方向、数量、颜色、缩放传给 `StageVfxEvent`。布尔值仅说明暂存结果 | 直接替换签名，生成统一命令表。暂存无权改 VFX |
| [Nano 模块](../../../templates/web/runtime2d_nano_aot_module.das#L932)与[静态桥](../../../templates/web/runtime2d_nano_aot_host.cpp.tmpl#L840) | 载荷存入 `vfxEvents`，`record_world_op` 记录操作码 8 和下标。宿主按序重放后才调用相同接口 | 重排操作表并同步宿主。校验计数、下标、顺序与首错，取消原指令 |
| [暂存](../../../engine/runtime_2d/runtime_app_sim.cpp#L767)、[普通步](../../../engine/runtime_2d/runtime_app_sim.cpp#L3239)、[暂停入口](../../../engine/runtime_2d/runtime_app_sim.cpp#L3048) | 普通步执行 StepWorld、场景与 UI 写入后解绑。能查到的 `StagedVfxEvents()` 消费只有暂停拒绝，下一次 Bind 清队列 | 在正常步解绑前完成复制和预检，交候选步持有。验收必须看到指定实例、发射次数及最终图像，不能只断言返回 true |
| [现有特效更新](../../../engine/runtime_2d/runtime_app_sim.cpp#L3439)与[提交](../../../engine/runtime_2d/runtime_app_sim.cpp#L2834) | 默认活动实例随相机更新，旧路径预备固定步后提交 | 只按已确认事实创建实例，按显式挂点更新，移出玩法固定步 |
| [Web](../../../templates/web/runtime2d_main.cpp.tmpl#L1616)、[Native](../../../tools/project_builder/nova_builder/native_runtime.py#L156) 与[多发射器入口](../../../engine/runtime_2d/runtime_app_ui_assets.cpp#L546) | 标准入口读取单发射器。Native 也使用同一套 Nano 生成器 | 两端从同代目录加载同一效果计划，逐输出核验依赖 |

## 2. P01 冻结的消息与身份

私有值协议的生产者为解释桥与静态桥，消费方为 Runtime2D 装配器。跨桥只传值与只读借用区间。脚本不能写入世界、设备或程序代次，桥从当前宿主上下文补齐并在消费时再比较。静态桥的进程内表示可保留定长列数组，字节规范用于同输入对照和包身份。热路径不要求二次序列化。

| 值 | 候选字段与取值规则 | 失效边界 |
| --- | --- | --- |
| 批头 | 协议身份和布局摘要、总字节数、记录数、执行域、会话、完整 64 位 WorldKey、程序版本、源步或表现轮次、批序号、源事件键 | 只服务本次宿主借用。跨世界拒绝，跨版本不可继续追加 |
| 命令 | 记录长度、操作族、动作、请求序号、批内序号、目标标签、参数布局 ID、参数区间 | 目标只能为全局操作、已提交引用或本批较早创建项。禁止前向引用、循环及跨批局部引用 |
| 目标引用 | 稳定定位用 EntityUUID 两个 64 位字、组件类型与稳定局部键。解析后校验会话、WorldKey、对象种类、槽、代次。播放操作加播放代次 | 同名重建、同槽复用、重启播放均不能继承旧订阅。脚本无权反序列化裸槽 |
| 参数 | 数值类型、元素数、步长、相对偏移、区间长度。资源用非零 64 位 AssetGUID，项目目录文字为 16 位小写十六进制。JS 走字符串或高低字 | 临时数组与 UTF-8 在调用返回前复制。禁止裸指针、第三方对象、JS Number 承载全宽 ID、脚本持有 GPU 句柄 |
| 票据与回执 | 请求号由归属域单调分配，不回卷复用。票据另含会话、世界、程序代次和域。回执附状态、操作序号、错误码、所需容量、可选结果引用与租约版本 | 暂存票据无对象权限。等待装配者另验源资产版本、目标代次和租约，目标读回另验设备代次。失效后迟到数据只能释放 |

候选规范编码采用小端、固定宽度整数和有限 IEEE 754 数，布尔限 0/1。长度、数量和偏移用 u32，请求号及身份用 u64，操作号用 u16。按字段序编码，禁止复制结构体填充。先检查总长和计数上限，再用 `offset <= size` 和 `count <= (size - offset) / stride` 验证非零步长及完整区间。校验元素标签、对齐、余字节和别名，失败前不分配 GPU 资源。精确核对协议、必需特性、布局和摘要，未知操作拒绝。无跨代缺省字段。

P01 为世界、场景、UI 与表现命令定义一张操作表。P21 从同一声明生成解释与 Nano 两端和宿主，允许直接重排编号。单一有序日志内每项计入总量，另计载荷和分域上限。候选测试配置每上下文每步 VFX 64、场景 1024、UI 256、混合操作 2048，另设字节上限。总量反例用不占上述三个分域的合法字段写填余量。所有效果用非零 AssetGUID，禁止从首项或缺省值推断。

### 读、写和通知隔离

- **权威步**只读已有玩法快照、静态目录声明和输入，按顺序暂存表现意图。明确本批字段镜像的写后读规则。按已发布表现状态查询的接口不进入玩法上下文。无头壳复核同一静态约束并消费意图，禁止依据设备、屏幕和异步队列结果改变玩法。
- **表现轮**读取最近已发布快照和回执。创建可经暂存、已接纳待资源、就绪、失败或取消。只有就绪回执返回有效引用。轮内查询不看刚写入的候选。只读查询缺项返回 NotFound，不污染本批，数组不足返回 BufferTooSmall 和所需数，不写前缀。
- **通知**只传冻结值和稳定订阅键。到达归属线程后复验身份，先记派发序号再调用。回调中新写入的命令进下一轮，不允许递归推进或触发权威操作。回调异常记录单条失败，撤回该回调尚未提交的命令，不能重发已确认的通知。
- **回收**仅在表现轮由作用域拥有票据与回执槽。读取消费完的回执显式确认，关闭作用域清退剩余订阅。未确认的有效回执不得覆盖，满载在表现接纳前拒绝并记录，绝不反压权威提交。销毁先使引用失效，持有者、帧读者与围栏全部满足后才归还存储。

## 3. P21 暴露的操作

下表采用语义名。查询中涉及视觉状态的列只在表现轮可用。提交指令的批量版与单项版共用同一校验器。字段、轨道、动作、材质槽和挂点在装配时解析为稳定键。支持情况由编译出的项目能力表声明，禁止缺失模块返回伪成功。

| 主题 | 快照读 | 命令写及关键验项 |
| --- | --- | --- |
| 01 Effect | 实例状态、发射组、余尾、实际后端 | play、burst、detach、stopEmission、release，核资产、发射计划与挂点 |
| 02 材质 | 共享资产、参数布局、覆盖值 | set、clear、setBatch，拒绝错误类型、失效字段和越界索引 |
| 03 Tween | 相位、方向、播放代次 | sequence、pause、seek、stop、complete，预检同属性占用与时间域 |
| 04 组件 | 按稳定键查询、有效激活、变换 | add、enable、setParent、remove，检查单例、环与逆矩阵 |
| 05 精灵 | Sprite GUID、原始尺寸、Pivot、可用页 | bind、flip、submitBatch，调用方无需保存图集 UV |
| 06 画序 | 组、轴、组内顺序及分段 | group、setOrder、insertAtSlot，核组归属与 Slot 边界 |
| 07 几何 | 点数、端点、剩余寿命 | setPoints、attachEndpoints、stopSampling，点列整批复制 |
| 08 遮罩 | 裁剪范围、遮罩引用、软边 | push、bind、pop，拒绝跨画布、栈不平衡或无可用路径 |
| 09 Prefab | 资源就绪、对象租约、实例树 | prewarm、instantiate、patch、retire，变体引用和容量先整批检查 |
| 10 相机 | 已发布投影矩阵、视口与背景参数 | follow、shake、parallax、project，指明坐标空间与目标尺寸 |
| 11 时间 | 局部时钟、当前播放序号、事件列表 | setRate、pause、restart、subscribe，禁止越域重写固定步 |
| 12 质量 | 实际档位、降级原因、有效指标位 | requestTier 仅请求已声明档，不绕过设备、构建与路径限制 |
| 13 离屏 | 尺寸、版本、显示令牌及异步读回状态 | createTarget、route、readAsync、release，检查同帧反馈与设备代次 |
| 14 绘图 | 已提交图元统计、诊断 | begin、sector、polyline、end，拒绝非有限坐标及超预算细分 |
| 15 Spine | 轨道、皮肤、挂点矩阵、播放代次 | playTrack、setSkin、bindSocket、splitSlot，禁止保留供应商指针 |
| 16 RmlUi | 文档租约、节点绑定代次、布局尺寸 | bindImage、bindVisual、unbind，旧节点禁止重定向到同名新窗口 |

### 待确认的请求号

解释器与 Nano 共同提供 `pres_receipt_id_at(world, index:uint):uint64`。当前世界和会话的活动回执按请求号升序排列，索引从 0 开始。越界、重置候选或没有活动条目时返回 0。请求号可以不连续，最多查询 64 项。确认后同一次调用中的剩余索引会前移，可先保存全部请求号再逐一确认，或在每次确认成功后重新取索引 0。确认失败时结束本轮处理。禁止依赖 Nano 内部的计数和数组布局。

[重载回归](../../../tests/reload_dascript/verify.py)在相同脚本副本中验证两桥处理稀疏号、部分确认、重置与排空。旧入口、操作表和世界 API 版本不变。使用新函数须更新解释宿主或重生成 Nano 模块并重新导出。

### Tween 和特效跨步控制

同批内用 `pres_tween_control(world, tweenLocalRef, playGen, action, seekSec)`。下一步收到已发布的 Tween 创建回执后，在确认回执前用 `pres_receipt_handle(world, requestId)` 和 `pres_receipt_play_gen(world, requestId)` 读取实例和播放代次。使用 `pres_tween_control_handle(world, tweenHandle, playGen, action, seekSec)`，首参之后依次传 `uint64`、`uint`、`uint`、`float`。动作 0 到 3 依次为暂停、定位、停止、完成。接口返回值只报告暂存结果，实际是否生效要核对控制命令的回执。

已发布的特效使用 `pres_effect_stop_emission_handle(world, instHandle, playGen, keepTail)` 和 `pres_effect_release_handle(world, instHandle, playGen)`。从特效创建回执获取 `uint64` 实例 ID 与 `uint` 播放代次，停止发射时另传 `bool` 保留余尾选项。原有批内入口保留。确认回执后无法再次从该请求读回句柄。

各入口沿用操作 39、60、61 的命令布局和版本 1.0。批内引用写入 `targetLocalRef` 并清空 `keyA`。跨步入口将实例 ID 写入 `keyA` 并清空 `targetLocalRef`，合法范围为 1 至 4294967294，禁止截断或使用无效槽哨兵。双引用、缺失引用、零代次、越界动作及非有限或负秒数在暂存阶段拒绝。过期播放、世界切换及实例回收由消费方复核。调用方不得将批内局部号当成已发布实例。

原入口、字段顺序、操作表摘要及世界 API 版本保持不变。新函数由本代解释器和 Nano 模块共同提供，使用新入口的工程需重新生成脚本和导出游戏壳。复测见 [P21 同脚本双桥](../../../tests/presentation/P21/p21_dual_bridge_rules.das)。

### 声明式角色预览

同一步创建窗口和角色时，调用 `pres_ui_bind_declared_visual(world, windowKey, slotKey, visualLocalRef)`。窗口和槽键是 [nova-view 声明](../../../engine/runtime_2d/presentation/ui_slot/README.md)中非零十进制值对应的 `uint64`。角色引用是同批较早创建并已启动 Spine 的实体引用。调用 `pres_ui_unbind_declared(world, windowKey, slotKey)` 可主动解绑。宿主在窗口提交后解析键。无匹配返回 `NotFound`，重名声明返回 `DuplicateKey`，调用方应读取并确认回执后再重试。

这两个入口复用操作 57 和 58。声明式调用置 `flags=1`，`keyA/keyB` 分别为窗口键与槽键，`u32B=0`。显式租约入口保留 `flags=0` 与非零绑定代次。图片绑定不得使用声明式标志。桥验证覆盖高位键传输、地址混用拒绝和失败回执后的重试，实际窗口解析及预览呈现需另验。

### 单次调用方轨迹

下面是跨轮伪代码，不能作为现有 daScript 程序编译。大写常量表示项目已声明的稳定键，`submit` 仅封闭日志，提交权在宿主。先预热快速路径需要的全部资源，异步变体先等表现轮获得就绪回执，再发依赖命令。预览只持有世界角色的显示引用。

```text
on_step(world, castFact):
    if castFact.starts:
        b = world.beginPresentation(castFact.key)
        hero = b.instantiate(HERO, castFact.actorUUID, WORLD_SCOPE)       // 09
        b.enable(hero.component(BODY), true)                              // 04
        b.bind(hero.component(RING), RING_SPRITE)                         // 05
        b.group(hero, ACTORS, FEET_Y)                                     // 06
        b.playTrack(hero, 0, CAST, once)
        hand = b.bindSocket(hero, RIGHT_HAND)                             // 15
        fx = b.play(SPARK, hand, visualTime)
        b.insertAtSlot(fx, hero, BEFORE_PALM)                             // 01、06
        b.attachEndpoints(hero.component(TRAIL), hand, TIP)               // 07
        b.set(hero, BODY_MATERIAL, HIT_FLASH, float(1))                  // 02
        b.sequence(hero, HIT_FLASH, fadeTo(0, 0.18), visualTime)          // 02、03
        b.follow(MAIN_CAMERA, hero)
        b.parallax(BACKGROUND, MAIN_CAMERA, 0.25)                         // 10
        b.subscribe(fx, TAIL_FINISHED, RELEASE_FX)                         // 11
        b.submit()

on_visual(snapshot, castKey, window):
    r = snapshot.receipt(castKey)       // 查询先前已提交的请求组
    if r.pending: return
    if r.failed:
        report(r.firstError)
        return
    if window.live and window.awaitingPreview:
        b = window.beginPresentation()
        target = b.createTarget(PREVIEW_SIZE, rgba8, window.scope)        // 13
        b.route(PREVIEW_CAMERA, r.hero, target)
        b.bindImage(window.slot(PREVIEW), target)
        b.bindMask(window.slot(PREVIEW), PORTRAIT_MASK)                    // 08、16
        b.submit()
    if snapshot.showRange:
        draw = snapshot.beginOverlay(MAIN_CAMERA)
        draw.sector(r.hero.origin, RADIUS, FACING, ANGLE, RANGE_STYLE)    // 14
        draw.end()
    report(snapshot.quality.actualTier, snapshot.effect(r.fx).backend)    // 12

on_visual_event(e):
    if e.key == RELEASE_FX and e.isCurrent:
        nextRound.release(e.instance, e.playGeneration)

on_cast_visual_end(r):
    b = nextRound.beginPresentation()
    b.detach(r.fx, keepWorld)
    b.stopEmission(r.fx, keepTail)
    b.stopSampling(r.hero.component(TRAIL), keepTail)
    b.submit()

on_window_close(window):
    nextRound.retire(window.scope)       // 解绑预览，世界角色仍有效
```

此例中的 `hero`、`hand` 和 `fx` 在批内只作局部引用。请求组回执把命名结果映射到已提交引用。订阅持有实例和播放代次，切换角色时由项目另行退役世界作用域。窗口若在资源就绪前打开，用窗口租约保留待绑定意图，收到就绪通知时重新验证后只绑定一次。关窗先作废窗口令牌，再在下一轮回收资源。

## 4. P23 预备、提交与恢复

1. **共同预检**。两端在追加前检查值域。宿主按全序复核静态目录、当步限额、世界和结构候选引用。删除父级使后续依赖拒绝，切关与同批旧世界请求冲突返回 InvalidState。确认页在调度步前按最大产出备好。表现池、动态回执和设备能力不参与检查。
2. **单次发布**。最后一个 [PostUpdate](../../../engine/runtime_2d/runtime_app_sim.cpp#L3457) 成功后，OnFixedStepCommit 发布已备事实和确定性请求号。不分配、不等待 GPU、不调用户代码。表现阶段消费后再验姿态、租约、回执和实例容量，按[运行协议](particle-runtime.md)完成或报告失败。
3. **失败与重试**。[OnFixedStepRollback](../../../engine/runtime_2d/runtime_app_sim.cpp#L2896) 清候选引用，取消所有未发布命令和租约，恢复原输入、字段及随机状态。无法恢复时隔离世界。外部从未看到失败步的句柄。使用 `(tick, phase, producerOrder, sourceKey, ordinal, channel, subIndex)` 作为事实键，在世界和会话范围内去重。重放同键同载荷复用，修正负载替换，消失的事实撤销。帧提交失败只重做抽取，禁止再次创建实例。
4. **暂停与 UI**。暂停步禁止世界场景、VFX 和相机写入。RmlUi 界面表现用独立 UI 轮次和窗口租约，不借用玩法 `on_step` 规避限制。多视口只重排已冻结结果。精确暂停、续播及计时参照[时间契约](time-events.md)。

### 防止解释与静态桥分歧

若脚本按 scale=0 的返回值分支，两端在追加前都必须拒绝，宿主再复验。只有宿主能判断的结构与静态声明错误在步预检反馈。动态资源错误只写表现结果，不允许解释档提前返回活句柄。查询缺项和拒绝写入分开编码。

取有序流首个错误，记录阶段、操作序号、字段、所需与可用容量。值错误 InvalidArgument，类型或必需特性不符 IncompatibleContent，跨世界 CrossContext，过期的异步租约 StaleLease，已回收引用 InvalidHandle，容量不足 OutOfCapacity。旧 [Nano faultCode](../../../templates/web/runtime2d_nano_aot_host.cpp.tmpl#L681) 只覆盖部分错误且先查溢出。新协议增加独立首错记录，错误发生后禁止继续追加，不能让末尾溢出覆盖先前错误。宿主对伪造计数先做安全范围检查，不能信任伪造的首错下标。

## 5. 包身份与同代热替换

[原摘要生成](../../../tools/project_builder/nova_builder/pipeline.py#L441)来自项目反射 schema。增加独立的表现协议版本与摘要，覆盖操作号、类型、字段顺序、单位、容量、必要能力与错误映射。项目资源目录另存内容摘要。宿主、静态脚本和清单必须指向同一组身份。即使未使用表现也显式生成空目录，缺失身份在激活前拒绝。

P21 先交读端和拒载夹具，再交同源生成的解释绑定、Nano 模块及宿主回放。P23 同步 [清单校验](../../../tools/project_builder/nova_builder/manifest.py)、[Web 生成](../../../tools/project_builder/nova_builder/web_runtime.py#L123)、[Web 启动与候选校验](../../../templates/web/runtime2d_host.js.tmpl#L1049)、[Native 静态生成](../../../tools/project_builder/nova_builder/native_runtime.py#L178)。同步改写工程并重新生成入口，不提供旧签名适配。

解释档热替换先编译候选并核稳定字段 ID、类型、墓碑和容量。失败保留原程序、订阅和旧场景。成功切换后旧闭包和票据作废，已提交实例可按作用域保留，新脚本经稳定键重新取得句柄和订阅。静态 Nano 动态重载仍返回 UnsupportedPlatform，不能把 `LoadSource` 初始化确认当热替换成功。跨代变更直接更新工程并重建 Player、模块、壳、目录、Shader 和资源集。

## 6. 最小可复核输入

| 层次 | 输入与故障 | 必须观测 |
| --- | --- | --- |
| P01 值协议 | 同一条高位非零 GUID、UUID 和变长点列，改一处长度、类型或前向引用 | 两端规范字节一致。坏载荷在触碰对象前被拒，修复后可重放 |
| P21 效果命令 | 已声明非零资产、0、未声明资产分别测试。另测 64/65 条、缩放为零、已删除挂点 | 0 与未声明键拒绝。第 65 条触发容量错误，整步无新增。修正后只发一次 |
| P21 编码上限 | Nano 构造各 512 条 spawn、destroy、transform、props，再追加一条 camera | 只测编码表的 2048/2049，最后一条溢出，宿主不消费越界载荷。场景真实上限另测 [1024/1025](../../../engine/runtime_2d/runtime_app_internal.hpp#L56)，不能把编码成功写成提交成功 |
| P21 字段与首错 | 覆盖第 16 项后写第 17 个新字段，另先写非法缩放再尝试追加超量命令 | 旧键覆盖可用，新键溢出不截断。第二组两端同首错、同操作序号，下一轮合法 |
| P23 组合 | 三个固定步，第二步末个 PostUpdate 失败，重试后双视口再注入呈现失败 | 首次只有第一步可见。重试后与无故障轨迹逐步同指纹，呈现重试不增加发射与回调次数 |
| P23 作废 | 两世界同槽、脚本切版、读回期间关窗重开、回调请求再次播放 | 旧票据不命中新对象或新窗口。回调触发的播放最早下一轮可见 |
| P23 正式包 | Web 解释、Web Nano、Native Nano 与无头对照，再分别替换错版宿主、静态模块或目录 | 对比实际执行模式、调用前缀、回执、画面、资源退役和逻辑指纹。错配激活前拒绝，从源重建后再播 |

已有 [world bridge 测试](../../../tests/reload_dascript/verify_world_bridge.py)可承载桥级故障，不能代替正式项目的双档导出、运行和设备采样。原始记录随 [V17](../../engineering/PRESENTATION_ACCEPTANCE.md) 在仓外按构建摘要隔离。
