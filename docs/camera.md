# 相机系统与多端屏幕适配规范（Camera & Screen Adaptation）

> [选型记录](./design-review.md) · **所属总纲**：[architecture.md](./architecture.md) · **平台尺寸/DPR**：[platform.md](./platform.md) · **视口与画布**：[renderer-2d.md](./renderer-2d.md) · **UI 适配**：[ui.md](./ui.md) · **当前交接**：[HANDOFF.md](./HANDOFF.md) · **工程欠项**：[TECH_DEBT.md](./engineering/TECH_DEBT.md)<br>
> **核心目标**：统一 `Surface -> Viewport -> Camera -> RenderView` 管线，使一套设计分辨率自动、无变形、无裁切关键 HUD、避让屏幕缺口，按 [ADR-0024](adr/0024-four-platform-delivery.md) 适配 Windows、Android、iOS 与 Web（桌面及移动浏览器）四平台正式交付与开发验证制品。

---

## 1. 多分辨率屏幕适配、Safe Area 与坐标映射验算

先确认宿主页是否已经为安全区留边，再按同一版尺寸计算视口、布局与输入逆变换。背景和交互区可采用不同策略，不能重复扣减边距。[Runtime2D 配置](../engine/runtime_2d/runtime2d_types.hpp)和 [UpdateSurface](../engine/runtime_2d/runtime_app.hpp) 的默认策略均为 `WorldFullBleed_UIInset`。调用方可显式指定策略。旋转后还要验证控件的实际位置和命中。

### 1.1 视口缩放策略（`ScaleMode`）

设视口可用逻辑尺寸为 $W \times H$，设计参考尺寸为 $D \times E$：

| 模式 (`ScaleMode`) | 缩放系数与逻辑画布 | 适用场景与注意 |
| :--- | :--- | :--- |
| **`FitWidth`** | $s = W / D$，画布 $(D,\ H/s)$，偏移 $(0, 0)$ | 移动浏览器竖屏游戏，较矮屏不保证完整设计高度 |
| **`FitHeight`** | $s = H / E$，画布 $(W/s,\ E)$，偏移 $(0, 0)$ | 横屏卷轴/动作；较窄屏不保证完整设计宽度 |
| **`Expand`（通用推荐）** | $s = \min(W/D,\ H/E)$，画布 $(W/s,\ H/s)$，偏移 $(0, 0)$ | 保证设计框完整可见且无黑边，宽/长屏向外延展额外世界视野 |
| **`Letterbox`（严格比例）** | $s = \min(W/D,\ H/E)$，固定画布 $(D,\ E)$，居中偏移 $((W-Ds)/2,\ (H-Es)/2)$ | 像素风固定格子、严格公平视野；余区清屏且**不命中输入** |
| **`Cover`（可选背景）** | $s = \max(W/D,\ H/E)$，居中裁切 | 仅可用于全屏装饰背景，**严禁用于必须可见的 HUD** |

### 1.2 计算顺序、Safe Area 与遮挡隔离
1. **标准计算链**：`Surface logical rect -> normalized viewport（统一边界舍入消除分屏接缝）-> 按 SafeAreaPolicy 选择世界与 UI 各自的矩形 -> ScaleMode 缩放 -> effective rect -> framebuffer rect（按帧缓冲像素与逻辑尺寸的实际比值换算，不盲目二次乘设备 DPR！）-> 动态 renderScale 内部目标`。动态渲染分辨率只改变内部世界 RenderTarget 尺寸，**绝不改变 UI 或输入逻辑坐标**。
2. **`SafeAreaPolicy` 三态与防重复扣减**：
   - `WorldFullBleed_UIInset`（默认）：游戏世界铺满全屏，仅 `ScreenCanvas` HUD 避让安全区；
   - `InsetAll`：世界与 UI 均限缩在安全区内；
   - `Ignore`：离屏纹理或特殊全屏场景。
   - **严禁在画布与 UI 两层重复减去 Safe Area inset！**
3. **平台安全区与临时遮挡分离**：
   - Web 将页面安全边距与画布实际覆盖的区域对照，只提交仍需避让的部分。Android 开发壳从窗口边距与缺口数据换算到宿主逻辑坐标，二者分开验收。
   - 宿主将 **IME 软键盘遮挡**和**折叠屏非矩形遮挡**按来源转换为 `camera::SurfaceMetrics.occlusions` 中的临时矩形，单独计算可用区域。
   - **RmlUi 对接要求**：仅在 `WorldFullBleed_UIInset` 下把安全矩形与实际内容视口求交，将交集相对内容四边的差除以缩放系数后设置根容器 padding。`InsetAll` 在布局前已限缩视口，`Ignore` 不限缩，两者的额外安全 padding 均为 0；若锁定版本的 RCSS 变量通过实测，可将同一数据暴露为 `--safe-area-top/bottom/left/right` 样式变量，尺寸变更批量触发一次布局。
4. **Metrics 事务边界**：窗口缩放、旋转、DPR 与 Safe Area 变化打包为单次 `metricsRevision` 事务在帧边界提交；`0 × 0` 最小化状态不除零、不重建纹理并暂停映射与 Acquire。

### 1.3 坐标映射规则与数值验算例
- `PAL` 输入已是宿主逻辑坐标 $p$，映射一次得到设计坐标 $q = (p - o)/s$（Letterbox 黑边区返回 `OutsideViewport` 不命中）；反向绘制先算 $p = o + s \cdot q$，再按实际帧缓冲宽高分别除以整张 Surface 的逻辑宽高换算；裁剪矩形最小边向下、最大边向上取整后与视口求交。
- **验算例**：宿主逻辑 `400 × 800`，设计 `720 × 1280`，`Letterbox` 下 $s = 400 / 720 \approx 0.5556$，内容高约 `711.11`，上下黑边各约 `44.44`。宿主中心 `(200, 400)` 映射为 `(360, 640)`，顶部黑边 `(200, 20)` 返回不命中；DPR 从 3 限制到 `maxDpr = 2` 后命中点坐标保持完全不变。

- **反例。** 上例再加顶部 60 逻辑像素的安全边距。默认策略下黑边已吸收约 44.44，HUD 还需让出约 `(60 − 44.44) / 0.5556 ≈ 28` 个设计单位，不能再让出 108。若顶部边距只有 30，则额外 padding 为 0。屏幕旋转后按新 revision 重算，旧捕获按[输入 §4](./input.md)取消。

---

## 2. 相机组件与统一坐标转换契约（`engine/camera/`）

[屏幕适配头文件](../engine/camera/2d/screen_adapter.hpp)定义相机自有的 `SurfaceMetrics`、`SafeAreaInsets` 与 `ScreenLayout` 值类型。宿主在装配层转换数据，相机不依赖 PAL。配置中的设计宽高、DPR 上限和内部渲染比例均需正且有限。

[Camera2DSystem](../engine/camera/2d/camera2d_system.hpp) 按视口发布 `Camera2DSnapshot`。每份快照保存固定步和视觉两组 `ViewProj2D`，使用二维 `Mat3`。投影与拾取分别调用 `WorldToScreen2D` 和 `ScreenToWorld2D`，传入该次展示的 `SnapshotToken` 和显式 `CameraSample`。视口编号相同不能证明两次展示可交换。Wave 9（`33a745f`）在 [camera2d_system.hpp](../engine/camera/2d/camera2d_system.hpp) 落地 `ClampCameraPositionToBounds`、`SnapPositionToPixelGrid` 及 `Camera2DState::pixelsPerUnit` / `Camera2DSystem::SetWorldBounds` / `SetPixelSnap`：`pixelsPerUnit > 0` 按 `1 / pixelsPerUnit` 网格对齐像素艺术视觉坐标（`0` 沿用物理帧缓冲网格），严格仅作用于视觉矩阵而不修改权威 `FixedTick` 位置。

**奇异点与边界保护**：
- 遇到退化矩阵、无效缩放或空视口时，坐标转换返回错误。有效点落在视口外时保留投影坐标并置 `insideViewport = false`，便于血条隐藏或边缘指示。

---

## 3. 虚拟相机导演、多相机混合与边界约束

本期每视口由 [Camera2DController](../engine/camera/2d/camera2d_controller.hpp) 驱动单一输出相机（Wave 9 `33a745f` 回归覆盖见 [test_camera2d.cpp](../engine/camera/2d/tests/test_camera2d.cpp)）。下列目标组、多虚拟相机栈与可中断混合保留为扩展设计，当前验收只覆盖已接入路径。

1. **帧率无关平滑跟随、死区矩形与前瞻**：采用指数平滑 `alpha = 1 - exp(-dt / tau)` 或解析临界阻尼弹簧（`tau <= 0` 立即对齐，严禁帧率相关的常数 `lerp`）；`Follow2DConfig` 支持相对相机中心的死区矩形与软过渡（`deadzoneHalfSize`、`deadzoneOffset`、`SetDeadzoneRect`、`DeadzoneRect`、`deadzoneSoftness`）以及按目标速度指数平滑的前瞻偏移（`lookaheadTime`、`maxLookaheadDistance`、`lookaheadTauSeconds`），`TargetGroup` 留作扩展。Teleport、重生、切场景自动重置历史防相机飞越全图；
2. **缩放与震动安全的二维边界收缩**：2D 通过 `ClampCameraPositionToBounds` 按当前旋转与缩放后的实际可见半宽高向内收缩 `worldBounds`（并在震动视觉叠加后保持边界安全），**场景范围小于视野时自动居中而非左右抖动**；
3. **Trauma 屏幕震动曲线与无障碍护栏**：基于 `trauma ∈ [0, 1]` 线性衰减、确定性 `Pcg32` 晶格噪声与可配置响应曲线 `TraumaCurve`（`Quadratic` $t^2$ 默认 / `Cubic` $t^3$ 重击快速回落）及 `AddTrauma` / `AddShakeImpulse` 驱动独立视觉通道，提供全局 **减少运动 / 关闭震动（`reducedMotion`）** 选项；**严禁震动修改权威玩法朝向**（瞄准方向显式区分 `fixedState` 与 `visualState`）；
4. **扩展设计中的多相机混合与防环依赖**：每 Viewport 维护按优先级和稳定 ID 排序的 `CameraStack`；支持可中断 Blend（连续切换从当前已混合态出发无跳变）；对位置、旋转和缩放分别插值后重建矩阵；离屏 RenderTexture 相机在提交前检查资源读写顺序，禁止相机同帧采样自身输出。
5. **Runtime2D `ScriptWorldContext` 玩法手感接线（Wave 10，`49a5875`）**：在 [script_world_api.hpp](../engine/runtime_2d/script_world_api.hpp)、[runtime_script_world.cpp](../engine/runtime_2d/runtime_script_world.cpp) 与 [runtime_app_sim.cpp](../engine/runtime_2d/runtime_app_sim.cpp) 通过非虚 `GameplayProvider`（严格保持冻结虚表 ABI 与零 STL 边界）暴露相机手感与快照 API：`AddCameraTrauma`、`ConfigureCameraShake`（`ScriptCameraShakeConfig`、`ScriptCameraTraumaCurve`）、`ConfigureCameraFollowDeadzone`（`ScriptCameraFollowDeadzoneConfig`）、`SetCameraWorldBounds`、`SetCameraPixelSnap`、`ResetCameraShake`、`QueryCameraSnapshot`（`ScriptCameraSnapshot`）及宿主只读查询 `QueryScriptCameraSnapshot`（同步暴露 Wave 9 场景空间查询 `QueryEntitiesInRect` / `QueryEntitiesInRadius` / `FindNearestEntity`），集成回归见 [test_runtime_gameplay_w10.cpp](../engine/runtime_2d/tests/test_runtime_gameplay_w10.cpp)。

---

## 4. 性能基线与验收测试
- **参考预算**：1–4 活跃 Viewport 的控制器与矩阵计算 CPU p95 ≤ 0.3 ms（不含额外渲染）；低端浏览器限制离屏相机数量并优先降低 `renderScale`。
- **验收测试**：覆盖四种交互缩放模式与仅供背景的 `Cover` + 奇数像素分屏；DPR `1 / 1.5 / 2 / 3`；Resize、旋转、切后台恢复、`0 × 0` 最小化；投影往返误差（参考 ≤ 0.5 framebuffer px）、视口边界、场景小于视野时的居中行为、视口切换、Teleport 重置与震动不改玩法朝向。

## 5. 工业化验收（领域 11）

### 11 实施决定

**现状。** [交付表](engineering/PRODUCTION_READINESS.md)列为 L3。WIRE-06 仍需在正式游戏逐端复验。[CAM-01 至 CAM-05](../engine/camera/2d/evidence.md) 与[相机专项](../tests/harden_camera2d/evidence.md)提供模块记录。[旧专项已退役](adr/0022-showcase-regression.md)，历史横竖屏结果不能证明现行导出包可用。

| 路径 | 当前实现 | 本次实施决定 |
| --- | --- | --- |
| [Web 宿主](../templates/web/runtime2d_host.js.tmpl)与[导出桥](../templates/web/runtime2d_main.cpp.tmpl) | 指针使用画布显示框换算。同步时向桥传入宽、高、DPR 和四边安全边距。桥接受后才取消旧手势并改写画布尺寸。拒绝时保留原绘图缓冲和观察值 | 先准备候选，再改画布并发布。旧 resize 入口保留，禁止旧入口静默清零已知安全区 |
| [Runtime2D](../engine/runtime_2d/runtime_app_render.cpp) | 当前宿主尺寸参与设计坐标计算。表面与相机先在候选中验证。RmlUi 对安全矩形内侧整像素排版，命中使用宿主坐标。失败不能重新提交旧表面来回退 | 初始化时固定工程设计尺寸，窗口变化只改 Surface。正式 Web 默认 WorldFullBleed_UIInset，背景铺满，HUD 只避让一次。共用一个已提交的布局版本 |
| [相机发布](../engine/camera/2d/camera2d_system.cpp)与[可见性计算](../engine/rendering/renderer_2d/graphics2d.cpp) | 每视口已有双缓冲矩阵和旋转视野测试。Runtime2D 用 visibilityReadyForFrame 标记结果，固定步结果可能延用至视觉帧 | 以快照、样本和场景版本验证可见性结果。实际显示、视觉剔除、锚点和屏幕拾取使用同一视觉快照 |

**Web 自动换算的适用范围。** [标准模板](../templates/web/runtime2d_index.html.tmpl)使用铺满页面的画布，画布自身没有边框和内边距。宿主从 `env(safe-area-inset-*)` 读取四个 CSS 像素值。父容器已留出的对应边距先抵扣，剩余量最小为零。左右乘以画布缓冲宽度与显示框宽度之比，上下乘以相应的高度比，使用取整和每轴 8192 上限生效后的尺寸。显式 `updateSurface(w, h, dpr, safeArea)` 的四边已经是缓冲像素，直接使用。页面滚动造成的裁切和软键盘占用不额外计入永久安全边距。

初始化、显式改尺寸与观察器通知都优先读取同一份 CSS 布局尺寸，保留分数像素。仅取整方式发生变化时保留手动尺寸、边距与捕获。即使显示框小于一个 CSS 像素，只要宽高为正，安全区和输入仍按该实际尺寸换算。轴对齐的正向缩放使用与指针相同的显示框。仅改变画布位置或 CSS 缩放时，尺寸监听可能不触发。定制页面应在布局稳定后用当前缓冲尺寸和 DPR 调用 `updateSurface(w, h, dpr)` 重新采样。需要自动抵扣时把留白放在父容器。画布自身带边框、内边距、旋转、镜像或倾斜时，不能仅凭显示框还原内容坐标，不在该换算的覆盖范围内。

**按下列顺序实施，沿用 CAM-01 至 CAM-05、WIRE-06 与 FIX-04。**

1. **宿主采样和版本。** 监听画布内容框、可视视口、方向、DPR 及安全边距变化，恢复前台时重采。同一帧合并通知，比较完整值，只有最终值改变才提交。用 CSS `env(safe-area-inset-*)` 求页面安全矩形，与画布内容框在同一坐标系求交，再将四边差换成宿主逻辑像素。页面已经留边时结果为零。键盘只在确有重叠时记录临时遮挡，按稳定来源顺序处理，超过 8 个拒绝候选并记录原因。指针以客户区坐标减画布原点，乘逻辑尺寸与内容框尺寸之比。禁止再乘 DPR。物理尺寸若已按 DPR 上限分配，则由逻辑尺寸与有效 DPR 推导帧缓冲，避免再次缩小。
2. **单次提交。** Runtime2D 主线程拥有 Surface 的递增版本。显式版本须严格递增，0 只请求自动递增，溢出拒绝。安全区单独变化也推进版本。按[屏幕适配实现](../engine/camera/2d/screen_adapter.cpp)在未发布区合算配置、视口和尺寸。归一化分屏的相邻边共用一个取整结果。各视口同批准备相机、渲染目标、UI 布局和输入映射，验证完毕才在帧边界切换。禁止先对外发布配置再提交尺寸。任一阶段失败即释放候选，保留旧版本、画布、命中与可绘制目标。旧 GPU 资源等最后一次提交完成再回收。任一逻辑轴为零时发布暂停状态，停止拾取与取帧，恢复后完整重算。
3. **取消旧触点。** 先结束旧版已排队的事件，在发布边界由宿主取消未完成手势并释放浏览器捕获，[窗口栈](../engine/ui/window_stack/ui_window_stack.hpp)调用 `CancelPointerCapture`，[输入路由](../engine/input/input_router.cpp)通过 `SetSurface` 清理旧捕获。三层按指针去重，取消不得模拟一次有效抬起。旧版迟到事件丢弃，重新按下才允许点击。普通相机跟随只更新投影，不取消屏幕 HUD 长按。UI 以宿主坐标命中，使用设计单位的容器只做一次 §1.3 逆变换。黑边先拒绝，分屏公共边按左闭右开、上闭下开选择唯一视口。
4. **投影和所有权。** 每个视口按 §2 保存固定步与视觉样本。世界点先减相机中心，逆旋转、乘 zoom、加逻辑画布中心，再按 §1.3 映射到屏幕。视觉样本单独插值、震动和对齐像素。发布前检查矩阵有限性、行列式与可逆性。按 `viewportId + metricsRevision + cameraGeneration + CameraSample` 复用正逆矩阵，不逐精灵求逆。旧尺寸报 `VersionMismatch`，旧相机代次报 `StaleLease`。注销视口时清掉相关缓存和排队结果，重用编号不得让旧令牌重新有效。主线程独写最多 8 个视口，每个槽两份快照。`TryPeekPublishedSnapshot` 只在本次同步读取期间借用。异步任务复制所需矩阵、视野和版本，禁止跨帧持有槽地址。
5. **剔除与成本。** 在 `ExecuteActorVisibilityJobPass` 用所选样本的逆矩阵变换有效视口四角，检查全部四点有限，构造世界包围盒。物体以实际绘制变换后的四角求包围盒。先用两轴包围盒排除，再沿旋转视野各边法线做分离轴测试，贴边保留。视野无效时拒绝本次提取，禁止拿原点屏幕矩形代替世界视野。结果另带场景变换版本，过期则重算，保持原绘制顺序。HUD 不走世界剔除。V 个视口、N 个候选时矩阵构建 O(V)，最坏剔除 O(VN)。复用有界工作区，稳定帧无新增堆分配。按 §4 分列控制器与矩阵耗时、剔除耗时、候选数及保留数。

**反例和验收。** 在[相机单测](../engine/camera/2d/tests/test_camera2d.cpp)覆盖有限极值导致 Cover 偏移溢出、旧令牌和奇数宽分屏。在[渲染器单测](../engine/rendering/renderer_2d/tests/test_renderer2d.cpp)覆盖旋转 45° 后包围盒重叠但视野分离。按 [GAME-02](../specs/006-m5/work.md) 用调用方工程导出同一 Web 包，在桌面和移动浏览器各跑以下步骤。

- 固定 400×800，顶部安全边距从 30 改到 60，核对 §1.3 的 0 与 28。再让页面预留同等边距，验证没有二次扣减。保持指针按下切换安全区、旋转并切语言，在新旧位置分别松开均零触发，新中心重新点击恰好一次。
- Web 画布在 390 × 844 的页面中，左、上、右、下的安全边距分别为 15、30、9、12 个 CSS 像素。DPR 为 2 且画布铺满页面时，对应缓冲边距为 30、60、18、24。父容器预留这四条边后，画布为 366 × 802，额外边距应全部为零。再验证同尺寸移动、轴对齐缩放与横向封顶，分别核对两轴的指针位置和剩余边距。
- 注入超限渲染目标和 UI 重排失败，核对版本不变、旧帧可见、旧位置新点击一次有效。随后先重试原尺寸再增加一个逻辑像素，两次均能绘制。固定步之后加入视觉震动，贴边物体与关闭剔除的参考帧像素一致。
- 按[工业化验收方案](engineering/PRODUCTION_READINESS.md)记录制品哈希、浏览器与设备、表面版本、相机令牌、UI 命中框、输入序列、呈现帧及 §4 的误差和耗时。缺移动浏览器真机记录时保持待验。
