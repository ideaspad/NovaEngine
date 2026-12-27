# 全平台抽象层与宿主壳规范（Platform Abstraction Layer & Shells）

**LIB 宿主接入**　按[应用帧](architecture/target/runtime.md)处理启动、输入、挂起、停止和恢复。帧机会不指定业务步数。C++ 与 C#、模板与实际运行、开发壳与正式导出按[平台矩阵](architecture/target/platforms.md)分开取证。

> [方案评审稿](./design-review.md) · **所属总纲**：[architecture.md](./architecture.md)<br>
> **职责边界**　向二维运行时提供窗口表面、宿主帧循环、输入、异步虚拟文件系统和字形光栅化五项接口。公共头不得引入平台 SDK，扩展能力由壳按需注册。按 [ADR-0020](adr/0020-core-scope.md) 与 [ADR-0024](adr/0024-four-platform-delivery.md)（取代 [ADR-0021](adr/0021-drop-native-windows.md)），**Windows、Android、iOS、Web（WASM + WebGL2）均为正式游戏交付与开发验证目标**，小游戏平台与鸿蒙当前不纳入支持范围。各端实现、实测版本与待验项见 [R32 交接](../reports/r32-status.md)。

---

## 1. 全平台核心原则与 4 条架构红线

原生图形按 [ADR-0026](adr/0026-native-graphics.md) 与 [RFC-0014 §2](rfc/0014-native-graphics.md) 的图形档、ABI 与工具链锁实施：Windows Native 已确立采用 **Direct3D 12（DX12，非 Vulkan）**，Android 按 [ADR-0028](adr/0028-android-vulkan11.md) 支持 GLES3 与 Vulkan 1.1 及以上，Web 使用 WebGL2，iOS 使用 Metal（MoltenVK 仅作独立备选）。平台壳交付带租约的表面、尺寸、方向、安全区、代次和生命周期事件，Runtime2D 统一发起呈现。Windows 端禁止以 WARP、Vulkan、Null 或浏览器作为静默回落。缺证目标不视为可运行。

1. **宿主驱动**　Web 入口由 `templates/web/` 生成，Android 运行壳位于 `shells/android/`，Windows（`shells/windows_dx12/` / `templates/windows/`）与 iOS（`shells/ios/` / `templates/ios/`）已接入各自的原生运行壳。壳创建资源，Runtime2D 装配服务，内核借用服务。公共契约以 [host.hpp](../engine/platform/core/host.hpp) 为准。
2. **反转主循环**　浏览器使用 `requestAnimationFrame`，Android 使用 `Choreographer`，iOS 使用 `CADisplayLink`，Windows 使用原生消息/帧泵循环。宿主交付单调时间，内核独占固定步累计与裁剪。无头测试可显式步进。
3. **异步读取**　启动清单由壳校验，运行期按需读走 `IAsyncVFS`。同步辅助读取限无头测试与离线工具，运行时未提供的能力明确返回错误。
4. **单线程可运行**　Web 主路径不要求共享内存或工作线程。异步结果在所属线程的提交点处理，禁止阻塞等待宿主事件。

---

## 2. 四平台正式交付与开发验证矩阵

各平台宿主的隐藏、失焦、挂起与图形设备丢失分别记录。宿主汇总暂停原因，仅在有效状态改变时通知内核。单独恢复焦点不能清除其他暂停原因。重建图形对象后仍需核对窗口、布局和输入是否可用，不能把上下文恢复回调直接视为全部恢复。

按 [ADR-0024](adr/0024-four-platform-delivery.md)（取代 [ADR-0021](adr/0021-drop-native-windows.md)）：
- **Web（WASM + WebGL2）**：正式游戏交付与开发验证目标，桌面浏览器与移动浏览器使用同一 Web 制品分开验收；Emscripten WASM `30/30` + WASM ASan/UBSan/LSan 承担 Web 端核心单测与消毒回归；
- **Windows（Native）**：正式游戏交付与开发验证目标（同时运行离线编译与打包工具链）；历史 ADR-0021 已清理原 Win32/Vulkan 壳与字形桥，现按 [ADR-0024](adr/0024-four-platform-delivery.md)、[ADR-0026](adr/0026-native-graphics.md) 与 [RFC-0014 §4.1](rfc/0014-native-graphics.md) 以 **Direct3D 12（DX12）** 接入 `engine/rendering/rhi/backends/d3d12/`、`shells/windows_dx12/`、`templates/windows/`、DirectWrite/GDI 系统字形桥与原生构建门禁；
- **Android（Native）**：正式游戏交付与开发验证目标（`shells/android/`，覆盖 GLES3 / Android Vulkan），逐档验收正式 APK/AAB 编译导出、真机完整游戏运行与长稳；
- **iOS（Native）**：正式游戏交付与开发验证目标，已接入 `shells/ios/`、Metal 后端与 CoreText 字形桥，正式构建导出与真机验收须在 Mac 上完成。

| 目标平台 | C++ 编译工具链 | 图形表面与后端 | 帧循环驱动 | 虚拟文件系统 (`res://`) | 字形光栅化 (`IGlyphRasterizer`) |
| :--- | :--- | :--- | :--- | :--- | :--- |
| **Web（正式交付与验证）** | Emscripten | Canvas 与 WebGL2 | rAF | 启动用清单与 `fetch`，按需读按 §3 接入 | Canvas 2D |
| **Windows（正式交付与验证）** | x64 MSVC C++20、Windows SDK | Win32 `HWND` + DXGI Flip Model 与 Direct3D 12（DX12） | Win32 消息与帧循环（`QueryPerformanceCounter`） | 本地只读包与异步 VFS（按 §3 接入） | DirectWrite / GDI 系统字体桥 |
| **Android（正式交付与验证）** | arm64-v8a NDK Clang | `ANativeWindow` 对接 GLES3/EGL 与 Vulkan 1.1 及以上，分档构建 | `NovaActivity`、`SurfaceView` 与 `Choreographer` | APK/AAB 资产经 `AAssetManager`，按需读按 §3 接入 | 平台字体桥（按实际提供能力登记） |
| **iOS（正式交付与验证）** | macOS / Xcode Apple Clang、iPhoneOS arm64 | UIKit / `CAMetalLayer` 对接 Metal | `UIViewController` 与 `CADisplayLink` | App Bundle 只读资产与异步 VFS（按 §3 接入） | CoreText 平台字体桥 |
| **Headless（核心辅助测试）** | Emscripten / Node 与原生无头 | 无表面 | 显式固定步 | 内存挂载 | 确定性度量桩单测 |

### 2.1 领域 05 · 宿主能力与正式游戏验收

| 宿主 | 现有证据与代码状态 | 验收目标 |
| --- | --- | --- |
| [Web](../shells/web/evidence.md) | Chrome 验证隐藏恢复、旋转取消按压；Redmi K20 Pro MIUI 浏览器 WebGL2 12/12 通过。原 WIRE-04 专项已退役，正式包设备恢复仍须独立留证 | 桌面与移动真机浏览器（含 Chrome Android、iOS Safari）实测缩放、上下文恢复、首帧可见与中文命中 |
| Windows Native | ADR-0021 删除的原 Win32/Vulkan 壳已由独立 DX12 壳取代。R29 开发包验证窗口与启动 | 核验 `windows/D3D12` 正式导出、DXGI Flip Model 表面、DirectWrite/GDI 字形、DPI 切换、窗口缩放、失焦、`DXGI_ERROR_DEVICE_REMOVED` 重建、中文命中与 30 分钟长稳 |
| [Android Native](../tests/android/evidence.md) | 早期 GLES3 壳与 [Vulkan 探针](../tests/vulkan_android/evidence.md) 单列。R29 红米实测 GLES3、Vulkan 1.1 直装与通用包，Vulkan 完成五次热恢复 | 核验正式 APK/AAB 编译导出，在真机分档重测完整游戏、中文触控、前后台、安全区、旋转与长稳 |
| iOS Native | [iPhone 12 开发签名 IPA](../reports/ios-N03-device.md) 已验证 Metal、方向、回放、恢复及标记文本，使用的样例与 Windows 外部游戏不同 | 核验正式 IPA 导出，在物理 iOS 真机验证同版游戏触控、中文输入、安全区、旋转、前后台与长稳 |
| [Headless](../tests/harden_pal/evidence.md) | 内存 VFS、票据取消、暂停恢复 | PAL-01 至 05 对照逐步轨迹，呈现单列 |

**同机对照**　可在同一台 Android 设备先运行原生测试壳，再用浏览器运行正式 Web 包。两边采用同源核心、相同规则、资源和输入轨迹时，对照固定步状态与首次分歧。分别记录 APK 与 Web 包摘要、后端、帧间隔和内存。规则或资源尚未对齐时只报各自的专项结果。[Android Vulkan 探针](../tests/vulkan_android/evidence.md)独立记录，测试壳的 GLES3 成绩也不能证明浏览器 WebGL2 已通过。

[Runtime2D](../engine/runtime_2d/runtime_app.cpp) 的 PAL 同步读、异步读与用户写入均返回 `UnsupportedPlatform`。能力声明须与调用一致，临时不可用须报 `Unavailable`，禁止丢弃写入后返回成功。必需服务缺失时拒绝启动，恢复后重试真实请求。

[GAME-02](../specs/006-m5/work.md) 按[工业化验收方案](engineering/PRODUCTION_READINESS.md)使用调用方提供的同一游戏包。[旧专项已退役](adr/0022-showcase-regression.md)，缺外部工程时保留整局待验，继续执行核心和宿主测试。

---

## 3. PAL 五项极薄 C++20 注入契约（`engine/platform/`）

**05 实施决定**

保留 `PlatformHostServices` 的借用指针和既有虚函数布局。五项职责按下表分工。实现顺序为先校准能力，再接入异步读取，随后统一恢复与退出，最后从真实宿主复核。沿用 [PAL-01 至 05、HEAD-01 至 03](../specs/002-m1/work.md)、[WEB-01 至 03](../specs/004-m3/work.md) 与 [FIX-06](../specs/009-industrial/work.md)。以下为实施约定，现有成绩见 §2.1。

| 职责 | 负责人及落点 | 交付边界 |
| --- | --- | --- |
| 时钟与生命周期 | [PAL 核心](../engine/platform/core/host.cpp)维护校验和 `FrameClock`，壳汇总通知，Runtime2D 持有适配器 | `Validate` 要求 clock、memory、vfs、io、lifecycle 五个指针齐全。按工程要求再查具体能力，必需项缺失即回滚 |
| 图形表面 | 壳持有原生表面，RHI 持有相关图形对象 | PAL 只经 `ISurfaceProvider::RequestImage` 转发。无表面能力报 `UnsupportedPlatform`，暂时失效报 `SurfaceLost`，禁止取图。尺寸、DPR、安全区和遮挡按同一代次发布给视口与输入 |
| 输入 | 壳归一化设备、指针及坐标，输入系统持有按压与捕获 | `IInputBridge::ReleaseKeys` 触发释放，输入系统合成取消。旋转或失焦后拒绝旧代次的抬起事件 |
| 文件 | 宿主持有挂载、缓冲及回调，资产系统负责解码与发布 | `IVfs` 同步能力与 `IAsyncVFS` 异步读取分离。只读包不声明用户存储可写 |
| 字形 | UI 持有字形提供者，宿主私有桥访问平台字体 | `IGlyphRasterizer` 只暴露现有度量接口，位图与图集留在 UI。启用 UI 本身不能证明度量可用 |

**第一步，校准能力。** 在 [RuntimeHostServices](../engine/runtime_2d/runtime_app.cpp) 将服务注入与 `Query` 绑定到同一组已就绪对象。当前 `glyphAvailable` 跟随 `uiEnabled`，聚合包的 `rasterizer` 仍为空。接好度量转发再报 Available，缺失报 Unsupported，已注册但暂不可用报 Unavailable。分别验证必需指针缺失、候选注册中途失败、同名重试和可选能力降级。每项查询后执行一次真实操作并检查输出。宿主 SDK、资源解码、业务规则都留在 PAL 核心之外。

### 3.1 VFS 与宿主生命周期

- `res://` 只读，`user://` 按游戏和本地用户分区。路径统一为 UTF-8 与正斜线，拒绝绝对路径、盘符、空段、NUL、父级跳转以及解析符号链接或重解析点后越过挂载根的路径。VFS 只读取显式挂载的资源。同步查询不可用时返回 UnsupportedPlatform。
- `user://` 仅保留现有域边界。未提供写入的宿主直接报错，按 [ADR-0016](adr/0016-drop-save.md) 不引入玩家存档。

**第二步，接通异步读取。** 在 RuntimeHostServices 内实现 `ReadFileAsync / Cancel / Pump`。Web 从 [宿主模板](../templates/web/runtime2d_host.js.tmpl) 复用清单限定的 `checkedBytes`，通过 [WASM 桥](../templates/web/runtime2d_main.cpp.tmpl) 按 §4.1.1 回写。Android 由 [JNI 桥](../shells/android/android_jni.cpp) 在后台读取包内资产。首屏启动清单仍由壳读取，先选一个真实的运行期按需资源贯通，拒绝以启动预载代替异步验收。

1. 所属线程校验路径和声明长度，复制规范化路径并接管回调。沿用无头实现的 8 槽作为首次接入配置，一槽关联一张 `Ticket(session, world, request, version)` 和一个完成位置。访问槽位必须比对整张票据，序号耗尽拒绝复用。先按[资产预算](asset.md)预留并发输入、复制和待提交字节，满槽或超额返回 `OutOfCapacity`，分配失败返回 `OutOfMemory`。未受理的请求无回调。
2. 每槽按空闲、在途、待交付、退休流转。工作线程或 JS 只交还自有缓冲与票据，禁止持有 World 指针。由 [EngineApp::Frame](../engine/kernel/core/kernel.cpp) 先处理控制通知，再由 `Pump` 处理入口时已完成的快照，禁止重入。先摘除回调再交付成功或失败一次，回调发起的新请求留待下一轮。资产端另查挂载、槽位代次、请求序号及设备代次后在安全点发布。
3. `Cancel` 在所属线程对在途或待交付票据首次命中返回 true，立即撤销回调，阻止后续发布。已摘除、重复或过期返回 false。能中止则中止，不能中止则保留退休槽与字节占用直至生产者归还。切世界、换包、超时及退出走同一回收路径。迟到和重复结果仅释放各自载荷，不触碰新槽。无在途生产者、借用或待释放载荷后才能复用。
4. 状态切换只改标志，稳态空队列不分配。按首次配置每次扫描至多 8 槽，每帧交付同时受资产字节预算约束。记录队列峰值、拒绝次数、取消到释放耗时、宿主暂存和 WASM 同时驻留峰值、复制字节及 Pump 耗时。容量调整须保留原输入和[同制品预算对照](engineering/PERFORMANCE_BUDGET.md)。

**第三步，统一暂停与复位。** Web 沿用 `setBackground`，Android 在 [AndroidShell](../shells/android/android_shell.cpp) 汇总通知。分别记录失焦、隐藏、页面挂起或 Activity 暂停、宿主显式挂起。每个事件只增删自己的原因。玩家主动暂停由 `SetPaused` 独立持有，恢复宿主不能替玩家解除。表面、设备和后台状态独立记录，统一决定何时开放输入和步进。

| 转换 | 必须执行的动作 |
| --- | --- |
| 运行中首次受阻 | 关闭玩法输入和固定步推进，取消捕获、释放按键并清空帧时间基准。重复通知不再取消或递增同一状态的代次。表面丢失另停 Acquire 和提交 |
| 仍受阻 | 保留控制事件和回收通道。单独收到 focus、pageshow 或 resume 只消除对应原因。设备恢复回调只允许开始重建 |
| 条件满足后复位 | 先核对会话、表面与设备代次，重建必要资源，再同步尺寸、视口、UI 布局与触点映射。失败继续封闭输入，允许同代重试。重建中再次丢失则丢弃旧候选 |
| 复位完成 | 所有宿主原因清空且表面可用后仅一次通知恢复，首个实时帧增量为零，验证重绘成功再放行新输入。保留手动暂停和原权威状态。已运行时的重复恢复不得再次重置时钟 |

**第四步，逆序退出。** 在 Runtime2D 的初始化失败和 `Shutdown` 共用同一清理路径。先停止帧调度、注销监听、关闭请求入口并使会话失效。撤销回调，排空完成队列，等待生产者释放借用，Web 通过异步完成通知收尾，禁止阻塞主线程。随后逆序停用已启动插件与内核，按设备可用性等待有效围栏或走丢失清理，释放 UI、字形、渲染与输入等消费者，再释放服务适配器、宿主资源和分配器。只清理成功取得的对象，重复退出无副作用。当前 `hostServices.Reset()` 在 UI 和渲染清理前执行，新增借用前先调整其生存期。

**反例与验收。** 由各实现方扩展现有用例，独立复核同一版本的日志、计数、输入与画面。

- **生命周期联动震动与显示指标事务队列（Wave 11 `b0cb641`）**：在 [haptics.hpp](../engine/platform/core/haptics.hpp) / [haptics.cpp](../engine/platform/core/haptics.cpp)、[display_metrics.hpp](../engine/platform/core/display_metrics.hpp) / [display_metrics.cpp](../engine/platform/core/display_metrics.cpp) 与 [host.hpp](../engine/platform/core/host.hpp) 新增零分配 `PalHapticsController`（4 槽手柄连接/断连代次、有界 `HapticsPulseRequest`、`HapticsMuteReason` 失焦/暂停/遮挡/后台自动静音停震与 `SyncHapticsWithLifecycle` 联动）及原子化 `DisplayMetricsTransaction`（`ValidateDisplayMetrics`/`StageDisplayMetrics`/`CommitDisplayMetrics`/`CommitNextDisplayMetrics`/`RollbackDisplayMetrics`，支持多屏 DPI 变化与移动安全区/旋转以单调 `metricsGeneration` 原子发布、回滚不推进代次）；在 [pal_harden_runner.cpp](../tests/harden_pal/pal_harden_runner.cpp) 与 [tests/harden_pal/verify.py](../tests/harden_pal/verify.py) 通过 **8,185** 项检查且 MSVC / WASM / ASan / UBSan 逐位一致。
- [PAL 回归](../tests/harden_pal/pal_harden_runner.cpp) 覆盖 8 槽全满后第 9 次拒绝、取消与完成交错、回调内再读、换世界后同槽迟到、退出时仍在读。验证回调次数、字节归还、无残余借用，重新启动后同路径可读。
- [Web 宿主测试](../tests/web_host/verify.py) 分别交错、重复投递 blur、隐藏、pagehide 和对应恢复事件，叠加设备丢失、旋转与手动暂停。最后一项解除前不推进，旧抬起不得触发点击，解除手动暂停后新点击只执行一次。桌面与移动浏览器使用同一正式包复核中文命中、可见首帧、脚本结果和退出后重开。
- [Android 验证](../tests/android/verify.py) 分别重测后台、失焦、表面销毁与重建，保留触控、设备代次、实际交换及退出计数。GLES3 与 [Vulkan](../tests/vulkan_android/verify.py) 按实际真机运行分别判定。

## 4. 重点难点平台移植细则

### 4.1 桌面与移动浏览器

按[设备表](roadmap.md)用同一 Web 包在两类浏览器逐项核对。记录设备、OS、浏览器版本、实际后端、制品摘要和缺失能力，保留最小失败输入。

1. 从随包清单定位 WASM、JS 胶水和首屏资产。核对依赖闭包与内容摘要，加载中断须保留上一份可运行制品。按 §4.1.1 对照固定与可增长线性内存。
2. 创建 WebGL2 上下文，保存实际扩展、上下文参数、渲染尺寸和首个可交互画面。丢失时停止提交，恢复后按设备代次重建 GPU 资源，核对首帧和下一次输入。只完成 WebGL1 绘制的环境不计通过。
3. 使用宿主 Canvas 2D 测量中文字形并栅格化，上传 RmlUi 图集。比较字体缺失、字体切换、DPR 变化前后的度量、布局、命中和像素。
4. 归一化触控与鼠标输入。后台或失焦时取消按压，恢复时重置帧间隔并刷新视口、安全区和坐标映射，核对旧抬起无效且新点击只触发一次。
   - 按 §4.1.1 同测固定 48、64 MiB 与可增长线性内存。前两档用于识别工作集边界，可增长档用于识别低初始容量、扩容开销与跨语言引用安全之间的关系。

#### 4.1.1 WASM 内存选择与异步回写

**线性内存候选包括可增长档和两档固定容量。** 动态编译、中文字体、切包时新旧世界共存都可能短时增加需求。单凭初始容量选固定堆，无法说明这些时段能否运行。按 [Emscripten 3.1.41 设置](https://github.com/emscripten-core/emscripten/blob/3.1.41/src/settings.js)显式记录 `INITIAL_MEMORY`、`ALLOW_MEMORY_GROWTH`、`MAXIMUM_MEMORY`、增长策略、栈、分配器和 `ABORTING_MALLOC`。引擎预算按[验证标准 §4.1.1](./roadmap.md)判断。

**本机片段验证（2026-12-14）。** Windows，emcc 3.1.41，Node 26.8.1，单线程，`-O2 -sENVIRONMENT=node -sWASM_ASYNC_COMPILATION=0 -sABORTING_MALLOC=0`。C 端先分配并保留一个值为 77 的字节。JS 记录对应的单字节 HEAPU8 子视图。按 40、52、80、132 MiB 依次调用 malloc，成功时以 volatile 写首尾并在下一次前释放。每次返回 JS 都对照旧视图和按原有效偏移重新取得的视图。

| 线性内存设置 | 四次申请依序结果 | 观测 |
| --- | --- | --- |
| 固定 48 MiB | 成功、失败、失败、失败 | 容量 50,331,648 B，旧视图长度 1 |
| 固定 64 MiB | 成功、成功、失败、失败 | 容量 67,108,864 B，旧视图长度 1 |
| 初始 32 MiB，上限 128 MiB，线性增长参数 8 MiB | 成功、成功、成功、失败 | 前三次容量依次为 42,074,112、54,657,024、84,017,152 B。首次扩容后旧视图长度 0，重新取得的视图始终读到 77 |

这里仅触碰首尾，单次申请上限受工具链和堆布局影响。结果只证明该 Node 样本中的分配和视图行为。128 MiB 是这组实验的参数，不能推导出浏览器内存上限、引擎最低需求或实际驻留。

**桥接协议。** JS 发起请求时只持有请求号、会话代次和必要的业务版本，不保存 HEAP 子视图、借用指针或可能复用的偏移。完成时按下面的顺序处理。

1. 将结果保存在宿主拥有的缓冲区。先在 WASM 核对请求仍有效，按长度申请写入区，返回短期票据、偏移和容量。分配本身可以扩容。
2. 读取**此时**的 HEAPU8，验证长度与偏移是非负安全整数，`offset ≤ byteLength` 且 `length ≤ min(capacity, byteLength − offset)`。复制期间不能 await、重入 WASM 或触发另一轮分配。提交只传票据和实际字节数。
3. 提交端再查票据所有者、会话及请求状态。取消、重复提交、释放后重用、设备或世界更换均不能写入新对象。成功、拒绝、复制异常和超时要各自验证缓冲区只回收一次。异步跨线程结果先排到所属线程处理。

**分配失败与峰值。** 已知大小的解码、状态迁移和上传先做乘法溢出检查，预留必需区间后再开始写。可报告失败的分配器不足时取消候选并保留活动世界。另测默认分配策略、C++ 分配与第三方初始化的耗尽行为。遇 abort、trap 或宿主终止即记录失败，不能推断能够进程内恢复。

浏览器的验证范围包括分配片段、字形回写和切包。对待验工程使用固定回放，从旧局稳定期到加载新局、解码、首次提交、旧提交退休和再次重开，采同一时间线的线性容量、已分配字节、最大申请、增长耗时、JS 暂存、GPU 估计和宿主驻留。注入分配期间增长、回调乱序、同槽复用及超限，检查目标字节和两侧哨兵。只有同一档完整负载同时达到驻留、启动和帧时间目标，才推荐它作为默认配置。

#### 4.1.2 异常策略对动态壳的影响

**当前按 [ADR-0012](adr/0012-stl-boundary.md) 区分目标。** 纯自有核心显式返回状态。第三方内部可以使用 STL，确需异常时只在依赖和私有接入单元启用捕获，验证最终目标链接与宿主支持。异常不得穿越 C ABI。§5.1 记录旧约束下的对照，不能据此排除可使用运行库的第三方路径。

[Emscripten 异常处理说明](https://emscripten.org/docs/porting/exceptions.html)区分默认关闭捕获、JS 支持的异常和原生 WASM 异常。P0-1 用 `-fexceptions` 验证异常边界，并在支持的宿主测 `-fwasm-exceptions`。编译各依赖和最终链接时核对实际参数，另保留默认档。WASM 异常指令能否在目标宿主实例化须实测。跨 C ABI 仍只传状态码。

**本机对照（2026-12-14）。** 同 §4.1.1 工具链，用两个 C++ 编译单元隔离调用与捕获，参数与源片段见 §5。每次执行连续三次调用，在中间一次选择正常返回或抛出整数 7。外层捕获并返回 −7，局部对象析构计数。三档正常路径均为 11、12、13，析构 3 次。下表给出异常路径及同一份产物的 Brotli 字节数，quality 11、lgwin 22，文件独立压缩。

| 编译与链接选项 | 出错后是否完成第三次调用 | WASM 原始 / Brotli（B） | JS 原始 / Brotli（B） |
| --- | --- | ---: | ---: |
| 默认 | 未完成，Node 此次退出码 7 | 14,341 / 5,927 | 12,974 / 3,974 |
| `-fexceptions` | 11、−7、13，析构 3 次 | 19,356 / 7,394 | 15,599 / 4,520 |
| `-fwasm-exceptions` | 11、−7、13，析构 3 次 | 20,474 / 8,144 | 11,682 / 3,676 |

两种可捕获配置的 WASM 和 JS 合计压缩体积分别为 11,914 B 与 11,820 B，仅看 WASM 得到的大小排序正好相反。正式验收仍独立计算 1.2 MB 的 WASM 目标与实际分发总量。这次两档合计仅差 94 B。不能把测试片段的差值按比例推算到引擎。

**需要在真实依赖上复验。** 对[脚本读取端](./scripting.md)分别注入可报告的模块不匹配、受控抛错和候选分配不足。检查错误返回、析构、旧上下文下一次交互及宿主是否存活。恢复器内写了 catch 不能证明目标产物能恢复。若选无异常路径，需用显式错误返回证明同一组故障都受控。

### 4.2 Android、Windows 与 iOS 原生运行壳

**共同交接。** 主线程发布同代完整快照，设备线程只在租约内使用表面。尺寸为零、最小化、后台或暂时无 drawable 时停取图，禁止重复推进已提交的固定步。替换时先停旧代取图，待旧代在途呈现解除占用后交还旧表面。仅表面变化时重建表面和尺寸相关资源，设备丢失按[恢复契约](architecture/FAILURE_RECOVERY.md)换代。旧回调只清理旧资源。首绘核对同 tick 完整画面后放行输入，下一次真实输入只触发一次。表面代次、设备代次、提交令牌与实际显示结果分列。

- **Android Native**：沿用 [NovaActivity](../shells/android/java/com/novaengine/android/NovaActivity.java) 的 `SurfaceHolder.Callback` 与 `Choreographer.FrameCallback`。Java 持有 Activity、SurfaceView 和帧回调，JNI 校验会话后将表面变化传给原生壳。原生壳配对管理窗口引用，先让图形后端停止使用旧窗口，再释放引用。Activity 恢复但尚未取得有效表面时继续等待。测试按 §3.1 分开记录 GLES3 与 Android Vulkan 后端，正式交付须验证完整打包导出与真机长稳。
- **Windows Native**　按 ADR-0024 / ADR-0026 / RFC-0014 验证独立 Win32 运行壳（`shells/windows_dx12/`）、Direct3D 12 后端（`engine/rendering/rhi/backends/d3d12/`）与 DXGI Flip Model 表面、DirectWrite/GDI 平台系统字形光栅化、键鼠/手柄/Per-Monitor V2 DPI/窗口失焦与 `DXGI_ERROR_DEVICE_REMOVED`/`RESET` 设备丢失恢复路径，以及 `windows/D3D12` 正式可执行包导出。
- **iOS Native**　按 ADR-0024 / RFC-0014 验证 UIKit / `CADisplayLink` 运行壳、安全区与触控/IME 归一化、CoreText 字体桥、Metal 图形表面与前后台恢复路径。按 [RFC-0014 §5–7](rfc/0014-native-graphics.md) 验证 NVSH v2 离线库、已签名 IPA、对应安装制品与真机结果。

Android 每档分别交已签名 APK、AAB 与从该 AAB 生成的安装包。Windows（D3D12）遵循 [RFC-0014 §4.1](rfc/0014-native-graphics.md) 的硬件适配器、Feature Level 12_0+、DXGI Flip Model 与 D3D12 Debug Layer/GBV/DRED 门槛；Android Vulkan 专职复用既有 `engine/rendering/rhi/backends/vulkan/` 并遵循 [RFC-0014 §4.2](rfc/0014-native-graphics.md) 实例与设备门槛。平台工厂仅交本平台表面能力，缺项不得转用另一后端或 WARP。

### 4.3 历史范围与不纳入当前范围的平台

[ADR-0020](adr/0020-core-scope.md) 记录已移出的小游戏平台（微信、抖音）与自研动画系统，该退场决定继续有效。鸿蒙（HarmonyOS NEXT / `ohos`）经决定不纳入当前支持范围（见已撤销的 [ADR-0027](adr/0027-five-platform-delivery.md)）。历史 [ADR-0021](adr/0021-drop-native-windows.md) 现已由 [ADR-0024](adr/0024-four-platform-delivery.md) 取代，Windows、Android、iOS、Web 四平台均作为正式游戏交付与开发验证目标独立推进和验收。

---

## 5. 本机验证片段

以下输入对应 §4.1.1–§4.1.2。只需在独立临时目录保存片段，使用同一版本工具链按上述参数编译。两项都不依赖引擎实现。

<details>
<summary>内存与 JS 视图实验（probe.c）</summary>

```c
#include <emscripten.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
EM_JS(void,snapshot,(uint8_t *p),{
 Module.original = HEAPU8.subarray(p,p+1);
 console.log('start',HEAPU8.length,Module.original[0]);
});
EM_JS(void,compare,(uint8_t *p, int n, int success),{
 console.log('requestMiB',n, 'ok',success,'bytes',HEAPU8.byteLength,'oldLength',Module.original.length,'currentByte',HEAPU8[p]);
 if(HEAPU8[p]!==77) throw new Error('bad sentinel');
});
int main(void) {
 uint8_t *p=malloc(1);
 if(!p) return 3;
 p[0]=77;
 snapshot(p);
 int sizes[]={40,52,80,132};
 for(int i=0;i<4;i++){
    int n=sizes[i]; size_t size=(size_t)n<<20;
    volatile uint8_t *q=malloc(size);
    if(q){q[0]=1;q[size-1]=2;}
    compare(p,n,q!=NULL);
    free((void*)q);
 }
 free(p);
 return 0;
}
```

公共命令为 `emcc probe.c -O2 -sENVIRONMENT=node -sWASM_ASYNC_COMPILATION=0 -sABORTING_MALLOC=0 -o probe.js`，每次编译追加下列一组参数，然后执行 `node probe.js`。

- `-sINITIAL_MEMORY=48MB -sALLOW_MEMORY_GROWTH=0`
- `-sINITIAL_MEMORY=64MB -sALLOW_MEMORY_GROWTH=0`
- `-sINITIAL_MEMORY=32MB -sMAXIMUM_MEMORY=128MB -sALLOW_MEMORY_GROWTH=1 -sMEMORY_GROWTH_LINEAR_STEP=8MB`

</details>

<details>
<summary>跨编译单元的异常与析构实验（entry.cpp 与 call.cpp）</summary>

历史体积表对应禁令前的构建。下面把打印改用 C 头和全局函数，保留异常组用于复现失败，不能用原表替代新参数下的测量。

```cpp
#include <stdio.h>
extern int apply(int n);
static int cleaned=0;
struct Guard { ~Guard(){++cleaned;} };
int run(int n) noexcept {
  try {Guard g; return apply(n);}
  catch (int code) { return -code; }
  catch (...) {return -99;}
}
int main(int argc, char**){
  const int a=run(1), b=run(argc>1?0:2), c=run(3);
  printf("a=%d b=%d c=%d cleaned=%d\n",a,b,c,cleaned);
  return (a==11 && b==(argc>1?-7:12) && c==13 && cleaned==3) ? 0:2;
}
```

```cpp
int apply(int n) {
 if(!n) throw 7;
 return n+10;
}
```

历史公共命令为 `em++ -std=c++20 entry.cpp call.cpp -O2 -sWASM_ASYNC_COMPILATION=0 -sENVIRONMENT=node -o test.js`。分别保持默认、追加 `-fexceptions` 或追加 `-fwasm-exceptions`。三档使用相同输出文件名，防止胶水中的模块路径影响字节数。每次先执行 `node test.js`，再执行 `node test.js fail`，分别记录输出和退出码。以下 Node 单行命令分别压缩两个文件，输出文件名、原始字节和 Brotli 字节。

```powershell
node -e "for (const file of process.argv.slice(1)) {const b = require('fs').readFileSync(file); const z=require('zlib'); console.log(file,b.length,z.brotliCompressSync(b,{params:{[z.constants.BROTLI_PARAM_QUALITY]:11,[z.constants.BROTLI_PARAM_LGWIN]:22}}).length);}" test.wasm test.js
```

</details>

### 5.1 纯自有目标与历史全局禁令下的同题对照

2026-12-14 在独立目录使用 Emscripten 3.1.41、Node 26.8.1。给上面的公共命令增加 `-nostdinc++ -nostdlib++ "-Wl,-Map,test.map"`，三档抛错样例均链接失败，分别缺失异常分配、捕获或栈展开符号。另给原生 WASM 异常档显式加入该工具链的 `libc++abi-except.a` 和 `libunwind-except.a` 可恢复调用，但链接图含标准库智能指针实现，按当时的 [ADR-0011](adr/0011-no-stl.md) 拒绝。现行混合构建须另测真实第三方库、恢复行为和体积，不沿用旧判定。

**可复现的状态码组**　在同一份示例副本中把 `run` 的函数体改成 `Guard g; return apply(n);`，把 `throw 7;` 改成 `return -7;`。使用上述附加参数并加 `-fno-exceptions -fno-rtti`，不链接额外异常库。编译、正常和失败输入均退出 0，输出分别为 11、12、13 和 11、−7、13，析构均为 3 次，链接图检查通过。原始记录在[空壳复测](../probes/common/evidence.md)同批目录的 `pal`、`pal-abi`、`pal-status` 下。该组只验证本地示例，不代表脚本库或浏览器已通过。
