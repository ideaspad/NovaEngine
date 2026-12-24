# 任务证据记录 · CORE-39 动态绘制与几何缓存

本记录依据[核心研发验收矩阵 · CORE-39](../../docs/engineering/CORE_ACCEPTANCE.md#core-39)、[证据模板](../../docs/templates/EVIDENCE.md)、[研发交付与验收标准](../../docs/engineering/DEFINITION_OF_DONE.md)与[动态二维绘图规格 §5–§6](../../docs/architecture/presentation/geometry.md)编制，供研发、集成、复核和终审共同引用。

> **结论摘要**：**PARTIAL / 有条件通过（功能、像素覆盖、退化输入、128/129 容量与零泄漏全部通过；稳态零分配与 `GeometryCache2D` 接入在 `high20-lead` 持有源码侧存在实测缺口，已留存仓外复现反例）。**
> - 已实测通过：`nova_renderer_2d_geometry_tests`（`test_painter2d_shapes.cpp`，4/4 用例、2,697/2,697 断言，0 失败）、`test_tween_painter_w10`（含新增 CORE-39 CPU 栅格覆盖/裁剪/退化输入/128+1 容量/缓存与稳态分配度量回归，0 失败、0 泄漏）、`nova_p15_geometry_tests`（9/9 用例、292/292 断言，0 失败）。
> - 诚实记录两项未闭合工程缺口（涉及被 `high20-lead` 占用的 `engine/rendering/renderer_2d/geometry/` 与 `engine/runtime_2d/`，本次严守写集未改）：
>   1. **稳态重复绘制仍存在每帧堆分配且 `GeometryCache2D` 未接入运行时**：`Runtime2DApp::RenderFrame()` 在 0 个程序化覆盖层时稳态为 **0.00 次分配/帧**，启用 4 个静态覆盖层后升至 **270.00 次分配/帧**（10 帧 2,700 次，净保留增长 0 B / 0 泄漏）；直接调用 `Painter2D::Submit()` 重复提交同一 4 图元包为 **128.00 次分配/次**（10 次 1,280 次）。`GeometryCache2D` 自身在初始化后稳态为 **0 次分配**，但全仓 `engine/` 无任何生产调用者。独立失败反例已留存于 `%TEMP%\nova-core-39\counterexample_core39_steady_alloc.cpp` 及运行日志（退出码 1）。
>   2. **公开头与正式消费者缺口**：`EnqueueRuntime*` / `SubmitPainter2DToGraphics2D` 仅定义于 [runtime_app_render.cpp](../../engine/runtime_2d/runtime_app_render.cpp) 且未在公开头声明，测试夹具需手工前向声明；当前无脚本操作码或正式游戏宿主调用，模块证据上限为 L2。另记录：`Painter2D::StrokeQuadraticBezier` / `StrokeCubicBezier` 在 `widthStart == widthEnd == 0.0f` 时未拒载而输出零面积退化三角（`Runtime2DApp` 外层 `EnqueueRuntimeCubicBezier` 已拒载 `strokeWidth <= 0.0f`）。

## 任务与预登记

| 项目 | 填写一次，变更时保留旧版本 |
| --- | --- |
| 归属 | [25 领域交付总表](../../docs/engineering/PRODUCTION_READINESS.md) 领域 10（2D Renderer & Geometry）；主责 `CORE-39` / `C10-01`；关联 `P15` / `W9` / `W10` / `V14`；需求 `PRD-005`（[PRD](../../docs/product/PRD.md)）；台账 [core-work.md](../../specs/core-work.md)；基线 `bc8b5aff6146ce979e1d876dfb49daa336a5bbb1`；登记持有人 `7ec40b9c-a2ca-406b-9d93-fde2418fe34c` |
| 验收范围 | 交付物：[test_tween_painter_w10.cpp](../../tests/presentation/integration/test_tween_painter_w10.cpp)（新增零 STL CORE-39 回归）、本证据报告 `reports/core/CORE-39.md`、仓外复现反例 `%TEMP%\nova-core-39\counterexample_core39_steady_alloc.{cpp,exe,log}`。验证目标：Windows x64 MSVC 19.44 Release（无头 CPU + `NullDevice` + `Graphics2D`）。独占写集仅限上述 2 个仓内文件；`engine/rendering/renderer_2d/geometry/` 与 `engine/runtime_2d/runtime_presentation_commands.cpp` / `runtime_app_render.cpp` 归属 `high20-lead`（`C10-1220-renderer` / `C22-1220-boundaries`），只读核查未修改。排除范围：真实 GPU 硬件后端（D3D12/WebGL2/Vulkan/GLES3/Metal）截图回读、WASM/ASan/UBSan 构建档与双端浏览器运行 |
| 预期 | 1. 正常输入：圆弧（`DrawArc`）、圆环扇形（`FillAnnularSector`）、径向冷却（`FillRadialCooldown`）、二次/三次 Bézier（`StrokeQuadraticBezier` / `StrokeCubicBezier`）、虚线折线（`StrokeDashedPolyline` 及相位偏移）、九宫格（`DrawNineSlice`，16 顶点 / 54 索引）与嵌套裁剪（`Graphics2D::PushClipRect`）输出有限顶点、合法索引、正向绕序及精确 CPU 顶左规则栅格像素覆盖（九宫格 6,000/6,000 单次命中无裂缝无重叠；嵌套交集裁剪 2,500/2,500 命中且外部零泄漏；空裁剪 0 输出并 `CulledCount + 1`）。<br>2. 失败输入：零半径、`NaN`/`+Inf`/`-Inf`、负虚线/负间隔/全零模式、空折线/单点折线/>64 点折线、`Graphics2DFrameLimits` 顶点超限、`kMaxProceduralOverlays == 128` 满载后第 129 项与 `GeometryCache2D` 满载后第 5 项均须原子拒载（`InvalidArgument` / `OutOfCapacity`），零半成品、旧态与统计不变。<br>3. 恢复后首次操作：`ClearRuntimeProceduralOverlays` 后再次入队 1 项并 `RenderFrame()` 成功输出 `commandCount == 1`；`GeometryCache2D::InvalidateInstanceGeneration` 释放槽位后新插入成功；设备丢失 `OnDeviceLost` + `RebindDevice` 后原覆盖层完整重绘。<br>4. 预算与误差：浮点位置/UV 误差 `<= 1e-4`；`HeapAllocator` 退出时 `ActiveCount == 0`、`ActiveBytes == 0`、`InvalidDeallocationCount == 0`；稳态重复绘制核对 `TotalAllocationCount` 增量与 `GeometryCache2D` 复用（对照 [geometry.md §6.1–§6.2](../../docs/architecture/presentation/geometry.md)） |
| 输入 | 确定性解析输入（无随机种子）：<br>- `test_painter2d_shapes.cpp`：W9-01..W9-04 固定矩形/圆环/Bézier/虚线/九宫格向量。<br>- `test_tween_painter_w10.cpp`：640×384 `NullDevice` 视口，7 类程序化覆盖层，固定 16×16 RGBA8 项目纹理，CPU 顶左规则栅格采样网格 `[5..115) x [15..85)`，128 满载循环 7 类图元 + 129 越界样本，`GeometryCache2D(4)` 容量/失效样本，预热 3 帧 + 稳态 10 帧重复绘制对照（0 覆盖层 vs 4 覆盖层 vs 直接 `Painter2D::Submit`）。<br>- `test_p15_geometry.cpp`：P15-01..P15-09 固定几何与缓存测试向量 |

## 运行与复测

| 项目 | 实测记录 |
| --- | --- |
| 身份 | 日期：`2026-12-24`；运行号：`CORE39-20261224-MSVC-REL-01`；执行者：`core-39`（claim `7ec40b9c-a2ca-406b-9d93-fde2418fe34c`）；主机：Windows 10 Pro x64（10.0.19045，Intel Core i9-13900K，24C/32T）；前次运行：无 |
| 构建 | 源码基线：`bc8b5aff6146ce979e1d876dfb49daa336a5bbb1`；补丁：仅修改 `tests/presentation/integration/test_tween_painter_w10.cpp` 并新增 `reports/core/CORE-39.md`；工具链：MSVC 19.44.35229.0（`D:\UnityBuildTools2022`，Visual Studio 2022 v17.14.44）、CMake 4.5.1、Ninja、Python 3.14.6；构建开关：`-G Ninja -DCMAKE_BUILD_TYPE=Release -DNOVA_BUILD_GEOMETRY_TESTS=ON -DNOVA_BUILD_RENDERER_2D_TESTS=ON`（自有目标 `/W4 /WX /GR- /EHs-c- /fp:precise /std:c++20`，无 STL）；仓外目录：`%TEMP%\nova-core-39`（P15 位于 `%TEMP%\nova-core-39\p15`）。<br>制品 SHA-256：<br>- `bin\nova_renderer_2d_geometry_tests.exe`: `5C3CD564F59AE10F0D1141CCF53566312595C138588C3DF990ECE4FB66109859`<br>- `test_tween_painter_w10.exe`: `F3CD601288589B16C9C3DCAB0589EEB35F904B960ECA89C95C5AE9AD29C9F8E5`<br>- `p15\bin\nova_p15_geometry_tests.exe`: `5142BCB81A3B825A3690EF7B59EAA9DA7F9AA02E8F14D01D6DD7FA21549537C2`<br>- `counterexample_core39_steady_alloc.exe`: `C240ACF1AE95AD1F73E8AB5CAB63FDE3607B00CD6DF6F75DCBECC0807FF82238` |
| 环境 | Windows 10 专业版 10.0.19045 x64；无头 CPU + `rhi::NullDevice`（未触及物理 GPU 驱动，DPR=1.0 逻辑目标及 `GeometryCacheKey::dprMilli=1000/2000` 键测试）；离线本地执行；零仓内构建污染 |
| 执行 | 1. **配置与构建（`nova_renderer_2d_geometry_tests` + `test_tween_painter_w10`）**：<br>`cmd.exe /c "\"D:\UnityBuildTools2022\VC\Auxiliary\Build\vcvars64.bat\" && cmake -S tests/presentation/integration -B \"%TEMP%\nova-core-39\" -G Ninja -DCMAKE_BUILD_TYPE=Release -DNOVA_BUILD_GEOMETRY_TESTS=ON -DNOVA_BUILD_RENDERER_2D_TESTS=ON && cmake --build \"%TEMP%\nova-core-39\" --target nova_renderer_2d_geometry_tests test_tween_painter_w10 --parallel"` → **退出码 0**。<br>2. **运行 `nova_renderer_2d_geometry_tests.exe`**：`W9_PAINTER2D_SHAPES summary cases=4 checks=2697 failures=0 failed_cases=0` → **退出码 0**。<br>3. **运行 `test_tween_painter_w10.exe`**：<br>`CORE39_STEADY_STATE_PAINTER repeats=10 cmds=4 total_allocs=1280 allocs_per_submit=128.00 active_blocks_delta=0 active_bytes_delta=0`<br>`CORE39_STEADY_STATE_RUNTIME_BASE frames=10 overlays=0 total_allocs=0 allocs_per_frame=0.00`<br>`CORE39_STEADY_STATE_RUNTIME frames=10 overlays=4 total_allocs=2700 allocs_per_frame=270.00 active_blocks_delta=0 active_bytes_delta=0`<br>`PASS test_tween_painter_w10 (composed tween + cubic-bezier + yoyo/reverse + Painter2D overlays + CORE-39, 0 leaks)` → **退出码 0**。<br>4. **构建并运行 `nova_p15_geometry_tests.exe`**：`P15 summary cases=9 checks=292 failures=0 failed_cases=0` → **退出码 0**。<br>5. **运行稳态零分配独立反例 `counterexample_core39_steady_alloc.exe`**：<br>`COUNTEREXAMPLE_1_PAINTER2D_REPEAT_SUBMIT expected_allocs=0 actual_allocs=128`<br>`COUNTEREXAMPLE_2_RUNTIME2D_REPEAT_RENDER base_0_overlays_allocs=0 static_4_overlays_allocs=270 expected_static_allocs=0`<br>`PROBE_ZERO_WIDTH_CUBIC_BEZIER rec_ok=1 sub_ok=1 verts=18 indices=48`<br>`COUNTEREXAMPLE_SUMMARY failures=2` → **退出码 1（预期复现缺口）**。<br>6. **公共文档与脚本回归**：`python -B scripts/check_docs.py`（211 docs, 0 STL violations）→ **退出码 0**；`python -B -m unittest discover -s scripts -p "test_*.py"`（122/122 OK）→ **退出码 0** |
| 原始材料 | 仓外日志留存：<br>- `%TEMP%\nova-core-39\nova_renderer_2d_geometry_tests.log`<br>- `%TEMP%\nova-core-39\test_tween_painter_w10.log`<br>- `%TEMP%\nova-core-39\nova_p15_geometry_tests.log`<br>- `%TEMP%\nova-core-39\counterexample_core39_steady_alloc.cpp` & `.log`<br>注：CMake 目标中 `test_painter2d_shapes.cpp` 注册目标名为 `nova_renderer_2d_geometry_tests`（见 [geometry/CMakeLists.txt](../../engine/rendering/renderer_2d/geometry/CMakeLists.txt#L29)），`test_tween_painter_w10.cpp` 注册目标名为 `test_tween_painter_w10`（见 [integration/CMakeLists.txt](../../tests/presentation/integration/CMakeLists.txt#L103)）。 |

## 实测数据与根因分析

### 1. 几何、裁剪、退化输入与容量矩阵

| 验证维度 | 覆盖入口与用例 | 实测结果 | 判定 |
| --- | --- | --- | --- |
| 圆弧 / 圆环扇形 / 径向冷却 | `W9-02` + `TestCore39GeometryCoverageAndClipping` | 顶点/索引精确匹配公式（`n=16` 圆环 `34V / 96I`，极坐标 UV 误差 `<1e-3`）；CPU 顶左规则栅格化：环内/扇内单次命中，孔内/环外/未扫象限 0 命中；镜像与负扫角绕序均正向 | 通过 |
| 二次 / 三次 Bézier | `W9-03` + `TestCore39GeometryCoverageAndClipping` | 自适应 de Casteljau（`curveSplits > 0`）与定段细分均通过；解析点 `B(0.5)` 命中，控制点与弦中点 0 命中；同参数复跑顶点数/索引数一致 | 通过 |
| 虚线折线 | `W9-03` + `TestCore39GeometryCoverageAndClipping` | 长 100、dash=10/gap=10 精确产出 `20V / 30I`；5 段 dash 中点命中=1、5 段 gap 中点命中=0；`phaseOffset=10` 后 dash/gap 奇偶完全翻转；负相位与闭合折线拐角合并正常 | 通过 |
| 九宫格（9-Slice） | `W9-04` + `TestCore39GeometryCoverageAndClipping` | 精确 `16V / 54I`；覆盖 `[10..110)×[20..80)` 全部 `6,000/6,000` 像素单次命中（0 裂缝、0 重叠、外围 0 误命中）；角块与中块重心插值 UV 精确匹配（误差 `<1e-4`）；超限边距等比缩放无反转 | 通过 |
| 裁剪几何（`Graphics2D::PushClipRect`） | `TestCore39GeometryCoverageAndClipping` | 双层嵌套裁剪 `[20..100)×[20..80) ∩ [50..130)×[30..100) = [50..100)×[30..80)`，`DrawItem2D.clipStateId` 精确绑定；带裁剪栅格化 `2,500/2,500` 命中且裁剪外 0 泄漏；不相交第 3 层空裁剪精确剔除（新增 0 item / 0 顶点，`CulledCount + 1`） | 通过 |
| 退化输入 | `W9-01..04` + `TestCore39DegenerateInputsAndOverlayCapacity` | 零半径、`NaN`/`+Inf`/`-Inf`、负虚线/负间隔/全零模式、空折线/1 点折线/65 点折线在 `Painter2D` 与 `Runtime2DApp` 入口均失败关闭，0 命令/0 覆盖层残留。附注：`Painter2D::StrokeCubicBezier` 对 `widthStart=widthEnd=0.0f` 未拒载（产出 `18V/48I` 零面积三角），但 `EnqueueRuntimeCubicBezier` 已拒载 `strokeWidth <= 0` | 通过（附小边界备注） |
| 精确满载（128）与超一项（129） | `TestCore39DegenerateInputsAndOverlayCapacity` | 128 项（循环 7 类图元、世界/屏幕双画布）全部入队并 `RenderFrame()` 呈递（`commandCount == 128`）；第 129 项（NineSlice 与 RoundedRectAA）均返回 `ErrorCode::OutOfCapacity`，计数保持 128，重绘 `RenderFrameStats` 与 `PainterStats` 逐字段不变；`ClearRuntimeProceduralOverlays` 后重新入队 1 项并渲染成功（`16V / 54I`） | 通过 |
| `Graphics2DFrameLimits` 原子回滚 | `TestRuntimePainterProceduralOverlaysAndGraphics2D` | `maxVertices = vertsBefore + 4` 时提交 9-Slice 返回 `OutOfCapacity`，`Items().Size()` 与 `MeshVertices().Size()` 零变更 | 通过 |

### 2. 重复绘制几何缓存与稳态分配实测（暴露真实缺口）

| 测量路径 | 预热 | 采样 | 总分配次数 | 均摊分配/次 | 活跃块增量 | 活跃字节增量 | 现状根因 |
| --- | --- | --- | ---: | ---: | ---: | ---: | --- |
| `GeometryCache2D`（独立模块，`cap=4`） | `Initialize` | `Insert`×5 + `Find`×5 + `Invalidate`×2 | 0 | **0.00** | 0 | 0 | 自身预分配数组，稳态零分配；但全仓 `engine/` **0 处生产调用** |
| `Runtime2DApp::RenderFrame()`（0 覆盖层对照） | 3 帧 | 10 帧 | 0 | **0.00** | 0 | 0 | 基础 `Runtime2DApp` / `Graphics2D` / `Renderer2D` 帧循环已实现稳态零分配 |
| `Painter2D::Submit()`（直接 4 图元重复提交） | 2 次 | 10 次 | 1,280 | **128.00** | 0 | 0 | [painter_2d.cpp](../../engine/rendering/renderer_2d/geometry/painter_2d.cpp#L2493) 每次 `Submit()` 栈上新建 `PainterBatchBuilder` 与临时 `Array<...>`，未复用成员工作区（违背 [geometry.md §6.1](../../docs/architecture/presentation/geometry.md)） |
| `Runtime2DApp::RenderFrame()`（4 静态覆盖层） | 3 帧 | 10 帧 | 2,700 | **270.00** | 0 | 0 | [runtime_app_render.cpp](../../engine/runtime_2d/runtime_app_render.cpp#L900) `EmitProceduralOverlaysForCanvas()` 每帧对每个覆盖层重录并调用 `Painter2D::Submit()`，未接入 `GeometryCache2D` 缓存静态几何（违背 [geometry.md §6.2](../../docs/architecture/presentation/geometry.md)） |

## 分项判定与独立复核

按[十五项检查](../../docs/engineering/DEFINITION_OF_DONE.md)逐项记录（运行号 `CORE39-20261224-MSVC-REL-01`）：

| 检查号与目标 | 预期或断言引用 | 运行号、实测与原始材料 | 判定 | 缺口、负责人、复测条件 |
| --- | --- | --- | --- | --- |
| 01 功能 | `CORE-39` / `PRD-005` / `V14`：圆弧、扇形、冷却、二次/三次 Bézier、虚线、九宫格、裁剪顶点与像素覆盖 | `CORE39-20261224-MSVC-REL-01`：`nova_renderer_2d_geometry_tests` 2,697/2,697、`test_tween_painter_w10` 全过（含 CPU 栅格覆盖与 UV 断言）、`nova_p15_geometry_tests` 292/292 | 通过 | 真实 GPU 后端（D3D12/WebGL2/Vulkan/Metal）像素回读见检查 09/11 |
| 02 边界 | 空值、零半径、非有限数、精确 128 满载、129 越界、空裁剪、单批/帧上限、依赖隔离 | `CORE39-20261224-MSVC-REL-01`：128 满载呈递成功、129 返回 `OutOfCapacity` 零半成品、`GeometryCache2D(4)` 第 5 项返回 `OutOfCapacity`；依赖只链接 `nova_foundation` + `nova_rhi` | 通过 | 备注：`EnqueueRuntime*` 尚未收入公开头（属 `high20-lead`）；`Painter2D::Stroke*Bezier` 对 `widthStart=widthEnd=0` 输出零面积三角，建议 `high20-lead` 在 `painter_2d.cpp` 补 `!(widthStart > 0 \|\| widthEnd > 0)` 校验 |
| 03 错误 | 注入非有限数、负边距/负虚线、空折线、未注册纹理、越界容量，核对错误码与零副作用 | `CORE39-20261224-MSVC-REL-01`：`InvalidArgument` / `NotFound` / `OutOfCapacity` 与 `GeometryRejectKind` 全部命中，队列/顶点/统计零变更 | 通过 | 无 |
| 04 恢复 | 129 越界后清空再入队、帧上限拒绝后取消再提、`OnDeviceLost` + `RebindDevice` 重建、缓存按代次失效后再插入 | `CORE39-20261224-MSVC-REL-01`：`test_tween_painter_w10` 全部通过，失败前后状态一致，恢复后首次操作精确输出 | 通过 | 真实 GPU 上下文/设备丢失恢复待硬件后端接入后复测 |
| 05 生命周期 | 创建、重绘不变性、设备重建、`Restart()` 世界切换清理、`Shutdown()` 零泄漏、缓存租约与设备/实例代次失效 | `CORE39-20261224-MSVC-REL-01`：`test_tween_painter_w10` 验证世界重启清空覆盖层、代次隔离与退出 `ActiveCount == 0` | 通过 | 无 |
| 06 内存 | 退出零泄漏、重复绘制零保留增长、稳态重复绘制缓存复用与零热路径分配（[geometry.md §6.1–§6.2](../../docs/architecture/presentation/geometry.md)） | `CORE39-20261224-MSVC-REL-01`：退出零泄漏（`ActiveCount=0, ActiveBytes=0, InvalidDeallocationCount=0`），10 帧净增长 0 B；**但**重复绘制 `Painter2D::Submit()` 仍为 **128 分配/次**、`Runtime2DApp`（4 静态覆盖层）为 **270 分配/帧**（0 覆盖层基线为 0），复现反例 `%TEMP%\nova-core-39\counterexample_core39_steady_alloc.exe` 退出码 1 | **失败** | 缺口：`Painter2D::Submit` 未复用持久工作区且 `EmitProceduralOverlaysForCanvas` 未接入 `GeometryCache2D`。责任人：`high20-lead`（持有 `painter_2d.cpp` 与 `runtime_app_render.cpp`）。复测条件：合入缓存与工作区复用后重跑 `counterexample_core39_steady_alloc.exe` 退出码 0（`actual_allocs == 0`） |
| 07 并发 | 线程归属与多线程确定性 | `CORE39-20261224-MSVC-REL-01`：单线程 `workerThreadCount=0` 执行 | 未测 | `Painter2D` / `Runtime2DApp` 程序化覆盖层当前按主渲染线程单线程录制，尚未覆盖跨线程并发提取复核；归后续 `CORE-16`/`CORE-40` |
| 08 性能 | 稳态分配与几何细分成本 | `CORE39-20261224-MSVC-REL-01`：已记录稳态分配次数（0 vs 270 次/帧；128 次/Submit）；未采集 GPU 耗时分布与长稳曲线 | 未测 | 需先闭合检查 06 稳态分配，并在固定硬件档按 [TESTING.md](../../docs/engineering/TESTING.md) 采样帧耗时 P50/P95/P99 |
| 09 跨端 | Windows D3D12、Android GLES3/Vulkan、iOS Metal、WebGL2 桌面与移动同输入对照 | `CORE39-20261224-MSVC-REL-01`：仅执行 Windows x64 MSVC 无头 `NullDevice` + CPU 参考栅格 | 未测 | 缺四端实际图形后端渲染回读对照；Null 与 CPU 栅格结果不外推至真实 GPU |
| 10 正式集成 | 正式游戏/脚本/宿主入口消费并观察结果 | 源码核查：`EnqueueRuntime*` 与 `SubmitPainter2DToGraphics2D` 仅在 [runtime_app_render.cpp](../../engine/runtime_2d/runtime_app_render.cpp) 定义且无公开头声明，仅测试程序手工前向声明调用；`GeometryCache2D` 0 处生产调用 | **阻塞** | 缺正式公开 API 头声明、脚本桥接或宿主正式消费者；按完成标准当前模块验证最高计 **L2**。待 `high20-lead` 释放写集或公开头接入后复测 |
| 11 真实制品 | 记录构建命令、工具链、开关、SHA-256 并运行实际可执行目标 | `CORE39-20261224-MSVC-REL-01`：已完整记录 4 个 MSVC x64 Release 可执行目标命令、参数与 SHA-256 | 通过 | 仅覆盖开发/测试原生可执行档；正式游戏导出制品（Web/Windows/Android/iOS）另在 `CORE-40` / `P25` 核验 |
| 12 可观测性 | 关联运行号、日志、统计指标（`PainterStats` / `RenderFrameStats` / `GeometryRejectInfo` / 分配计数） | `CORE39-20261224-MSVC-REL-01`：已留存 4 份仓外原始日志，结构化输出 `PainterStats` 与稳态分配指标 | 通过 | 运行时未暴露 `GeometryCache2D` 命中/未命中遥测计数（待检查 06 接入后补齐） |
| 13 自动化回归 | 文档检查、脚本单测、目标构建与正/反例/恢复回归 | `CORE39-20261224-MSVC-REL-01`：`nova_renderer_2d_geometry_tests`（0）、`test_tween_painter_w10`（0）、`nova_p15_geometry_tests`（0）、`check_docs.py`（0）、`unittest scripts/test_*.py`（0）；另独立运行失败反例（1） | 通过 | 仓内主测试全部绿灯零泄漏；稳态零分配反例独立留存于仓外避免污染主门禁，待上游修复后转正入主回归 |
| 14 兼容 | 检查 API/ABI、零 STL 边界（[ADR-0012](../../docs/adr/0012-stl-boundary.md) / [CPP_STYLE §7](../../docs/engineering/CPP_STYLE.md)） | 本次未修改任何引擎公共 API/ABI；新增测试代码严格零 STL（仅使用 Foundation 容器与 `<limits>`/`<math.h>`/`<stdint.h>`/`<stdio.h>`），通过 `/W4 /WX /EHs-c- /GR-` | 通过 | 后续将 `EnqueueRuntime*` 纳入公开头时需同步复核 C++/脚本绑定兼容 |
| 15 独立复核 | 由实现者以外的复核人核对差异、原始证据并复跑 | 待 `@rev-core-gfx` 独立复核 | 未测 | 复核人：`@rev-core-gfx`；复测命令见上文“执行”节 1–6 |

### 独立复核记录

- 复核人：待填（`@rev-core-gfx`）
- 日期：待填
- 复现命令与结论：待填
