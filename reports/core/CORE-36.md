# CORE-36 证据记录：离屏目标与多视口验证（`C11-01` / `PRD-003`、`PRD-005`）

**结论摘要（基线 `09c7af2`，Round 19 `R19-CORE30-36-39` 全量验证后 — DONE / PASS）**：**上游 `runtime_project_textures.cpp:949` 编译阻塞已于 Round 18 Wave A 解除，本轮在基线 `09c7af2` 上完整执行 MSVC x64 Release + Emscripten wasm32 Release / ASan LIVE / UBSan LIVE + Headless Chrome ANGLE WebGL2 硬件 GPU 像素全链路验证，所有套件 100% PASS（0 失败、0 内存/GPU 泄漏、0 GL 错误、0 稳态 `WaitIdle`、0 ADR-0012 STL 违规）**：
- **`tests/presentation/td030_offscreen_blur/run_tests.py` 全 4 腿 PASS**：① ADR-0012 Zero-STL 静态审计 `5/5` 文件 0 违规；② Native MSVC x64 `NullDevice + RmlUi 6.1` 5/5 维度 PASS；③ Emscripten `wasm32` Node `NullDevice + RmlUi 6.1` 5/5 维度 PASS；④ **Headless Chrome ANGLE WebGL2 真实 GPU 像素腿 PASS**（`stage=same_size_reinitialized err=0@0() diffRtA=7680 diffRtB=0 oddNonClear=11520 sharpEdge=526400 blurEdge=206354 diffSharpBlur=61440 diffAfterClose=0 blurPhys=4 closedPhys=1 worldMagenta=0 fullMagenta=3752 diffWorldFull=4480 diffMainFull=0 steadyWaitIdle=0 glErr=0 avgMs=2.533 leaks=0 attachmentRetry=5`）；
- **`tests/presentation/P13/verify.py`（MSVC + WASM + 7 公开头 + `check_docs.py`）RESULT PASS**：`nova_p13_tests` 9/9 用例 509 项与 `nova_camera_2d_tests` 22/22 用例 8,172 项双端全绿；
- **`engine/camera/2d/verify.py`（MSVC + WASM + PE/WASM 纯度 + 6 公开头 `cl`/`em++` + `check_docs.py` + `scripts/test_*.py`）RESULT PASS**：22/22 用例 8,172 项双端逐字节一致，仅导入 `KERNEL32.dll`；
- **`tests/harden_camera2d/verify.py`（Emscripten WASM Release + UBSan LIVE + ASan LIVE）PASS**：3 目标 `31,295` 项检查全绿且 `overall_hash=6e5ab239706c6db3`、0 泄漏。
> 注：历史基线 `b5680c0` 初始只读记录与 Round 5 `target_graph_preflight` 硬化记录完整保留于下文；原生 Windows D3D12 / Android / iOS / 移动浏览器真机边界仍按 [ADR-0024](../../docs/adr/0024-four-platform-delivery.md) 如实区分、不外推。

- 归属文档：[核心验收 CORE-36](../../docs/engineering/CORE_ACCEPTANCE.md#core-36) · [核心台账](../../specs/core-work.md) · [完成标准](../../docs/engineering/DEFINITION_OF_DONE.md) · [证据模板](../../docs/templates/EVIDENCE.md) · [恢复契约 RFC-0019](../../docs/rfc/0019-runtime-transactions.md) · [前置 CORE-32](CORE-32.md)

## 任务与预登记

| 项目 | 内容 |
| --- | --- |
| 归属 | [25 领域交付总表](../../docs/engineering/PRODUCTION_READINESS.md) 领域 11（Camera2D）与领域 09/10/22 离屏目标与多视口链路；主责 `CORE-36` / 原编号 `C11-01`（关联 `TASK-003-03`、`CAM-01..05`、`V10-01..04`、`V13-01..05`、`P13`、`TD-030`、`TD-020`）；需求 [PRD-003、PRD-005](../../docs/product/PRD.md)、[ADR-0012](../../docs/adr/0012-stl-boundary.md)、[ADR-0024](../../docs/adr/0024-four-platform-delivery.md)；前置 [CORE-32](CORE-32.md)（`c7c1c03`）；前次记录：[tests/harden_camera2d/evidence.md](../../tests/harden_camera2d/evidence.md)（2026-12-16）、[engine/camera/2d/evidence.md](../../engine/camera/2d/evidence.md)（2026-12-15）。 |
| 验收范围 | 本次交付物为只读实跑证据报告 `reports/core/CORE-36.md`（独占写集仅此 1 文件；`engine/camera/2d`、`tests/harden_camera2d`、`engine/runtime_2d/presentation/targets/render_texture_pool.{hpp,cpp}`、`engine/runtime_2d/runtime_app_render.cpp`、`tests/presentation/P13/test_p13_camera_rt.cpp`、`tests/presentation/td030_offscreen_blur/*` 均受 2026-12-20/21 遗留 `high20-lead` / `high20-rendergraph` `Review` 占锁保护，本轮零源码修改）。<br>**正式实现与消费者**：[camera2d_system.hpp](../../engine/camera/2d/camera2d_system.hpp)、[camera2d_director.hpp](../../engine/camera/2d/camera2d_director.hpp)、[screen_adapter.hpp](../../engine/camera/2d/screen_adapter.hpp)、[target_types.hpp](../../engine/runtime_2d/presentation/targets/target_types.hpp)、[render_texture_pool.hpp](../../engine/runtime_2d/presentation/targets/render_texture_pool.hpp)、[target_graph_preflight.hpp](../../engine/runtime_2d/presentation/targets/target_graph_preflight.hpp)，以及正式消费者 [runtime_app_render.cpp](../../engine/runtime_2d/runtime_app_render.cpp)（`OffscreenCoordinator`、`ValidateOffscreenGraph`、`SetRuntimeOffscreenTargetCamera`、`HitTestRuntimeNovaViewLogical`、`ReadbackRuntimeOffscreenTargetRGBA8`、`UpdateSurface`、`ScreenToWorld`）。<br>**本次实测目标与构建档**：① Emscripten `wasm32` Release + ASan LIVE + UBSan LIVE（Node `v26.13.0`）运行 `tests/harden_camera2d/verify.py`；② Windows x64 MSVC Release（`cl 19.44.35229.0`）+ Emscripten `wasm32` Release 双端运行 `engine/camera/2d/verify.py` 与 `tests/presentation/P13/verify.py`；③ Windows x64 MSVC Release + Emscripten `wasm32` Release 双端运行仓外零 STL 专项探针 `%TEMP%\nova-core-36\probe_core36.cpp`；④ Windows x64 MSVC Release 运行正式消费链 `nova_td030_offscreen_blur_tests.exe`（`Runtime2DApp + RmlUi 6.1 + NullDevice`）。<br>**排除与阻塞范围**：`tests/presentation/td030_offscreen_blur/run_tests.py` 的 Emscripten WASM Node 与 Headless Chrome WebGL2 GPU 像素腿因上游 [runtime_project_textures.cpp](../../engine/runtime_2d/runtime_project_textures.cpp#L949) `-Werror,-Wunused-but-set-variable` 编译失败而阻塞；本轮未在 `b5680c0` 上运行原生 Windows D3D12（`test_td030_d3d12.cpp` 需烘焙 D3D12 着色器包）、Android GLES3/Vulkan、iOS Metal（Windows 主机阻塞）、移动浏览器或正式导出游戏包实测；严格按[完成标准](../../docs/engineering/DEFINITION_OF_DONE.md)区分模块/Null 与硬件 GPU 结论，不外推、不上调领域等级。 |
| 预期 | 1. **双相机共用同一姿态，世界与离屏分别读回**：同一逻辑姿态（`position`、`rotation`、`zoom`）同时绑定主视口（`Surface`，含 DPR 与 `ScaleMode`）与离屏目标视口（`RenderTexture`，如奇数 `257×129`，不继承宿主偏移/DPR）；世界与离屏各自独立异步读回（支持乱序围栏完成、256 B 行对齐去填充且零 `0xEE` 哨兵泄漏、最多一次交付），嵌入式 UI 框点选准确反投回同一世界点。<br>2. **反馈环或非法尺寸拒绝后旧像素和点选保留**：同 Pass 逻辑句柄反馈环、同 Pass 物理槽别名反馈环、跨 Pass 互环（冻结顺序禁止重排）均返回 `ErrorCode::CyclicDependency`；非法尺寸（`0×H`、`W×0`、`8192×8192 > maxDim`、`UINT32_MAX×4` 溢出、`NaN` 清屏色、调整大小 OOM 或非法 DPR/安全区）全部原子拒绝，旧已发布物理槽、`descRevision`/`contentVersion`/`bindingSeq`、可读旧像素、旧 `SnapshotToken` 及嵌入式点选结果 100% 保持不变；故障解除后正常调整大小并发布成功，旧令牌/旧版本框被 `VersionMismatch` 拒载。<br>3. **旋转与缩放恢复后屏幕与世界坐标往返一致且零泄漏**：竖屏/横屏切换、非对称安全区、DPR 上限钳制、`0×0` 最小化与恢复、非法表面更新拒绝后恢复、以及 8 组旋转角（`0°..270°/-60°`）与离屏目标尺寸恢复下，`WorldToScreen ↔ ScreenToWorld` 往返误差 `≤ 1e-3` 逻辑像素，陈旧令牌严格返回 `VersionMismatch`，退出时 `HeapAllocator` `ActiveCount()==0, ActiveBytes()==0`。<br>4. **工程纯度与自动化门禁**：全量自有 C++ 严格遵守 [ADR-0012](../../docs/adr/0012-stl-boundary.md) 零 STL、`nova_camera_2d` 仅导入 `KERNEL32.dll` 且 0 越界头文件、ASan/UBSan 活检通过、`scripts/check_docs.py` 与 `scripts/test_*.py` 全绿。 |
| 输入 | 固定代码基线 `b5680c0e1092a132e6ebf3dfdaf44946073f4f49`（工作区干净，零源码修改）：<br>1. [tests/harden_camera2d/verify.py](../../tests/harden_camera2d/verify.py)（4 套件 31,295 项检查，`Pcg32` 确定性属性样本）；<br>2. [engine/camera/2d/verify.py](../../engine/camera/2d/verify.py)（`test_camera2d.cpp` 22 组用例 8,172 项检查 + `purity_probe.cpp` + 6 公开头独立编译）；<br>3. [tests/presentation/P13/verify.py](../../tests/presentation/P13/verify.py)（`test_p13_camera_rt.cpp` `V10-01..04`/`V13-01..05` 9 组用例 509 项检查 + `nova_camera_2d_tests` + 7 公开头独立编译）；<br>4. [tests/presentation/td030_offscreen_blur/run_tests.py](../../tests/presentation/td030_offscreen_blur/run_tests.py)（`Runtime2DApp + RmlUi 6.1` 5 维度套件 + WebGL2 硬件像素套件）；<br>5. 仓外零 STL 专项探针 `%TEMP%\nova-core-36\probe_core36.cpp`（49,258 B，SHA-256 `E4095D5C470E9286E3B4CA857AD00EF3E0842D52023D43E7A565CFA099C5ECAD`），覆盖 `CORE36_01..04` 共 4 组用例 / 2,471 项断言。 |

## 运行与复测

全部构建目录、私有 `EM_CACHE` 与运行日志均严格隔离于仓外 `%TEMP%\nova-core-36\`，未向仓库写入任何构建或临时产物。宿主系统：`Microsoft Windows 10 专业版 10.0.19045`；Python `3.14.6`；CMake `4.5.1`；Ninja `1.13.2`；Node `v26.13.0`；MSVC `cl 19.44.35229.0`（VS 2022 `D:\UnityBuildTools2022\VC\Auxiliary\Build\vcvars64.bat`）；Emscripten `3.1.41-git (71634e036d20209a5d81c2b2171e145b44de1e12)`（隔离工具链 `C:\nv41sdk\private.ps1`）；完全离线实测。

### 运行 1：`RUN-CORE36-HARDEN-20261224`（`tests/harden_camera2d/verify.py` — Emscripten WASM + ASan LIVE + UBSan LIVE）

| 项目 | 实测记录 |
| --- | --- |
| 身份 | 日期 `2026-12-24`；运行号 `RUN-CORE36-HARDEN-20261224`；执行者 `core-36`（Claim owner `7ec40b9c-a2ca-406b-9d93-fde2418fe34c`）；目标档：Emscripten `wasm32` Release + `RelWithDebInfo` UBSan + `RelWithDebInfo` ASan（Node `v26.13.0`）。 |
| 构建 | 基线 `b5680c0e1092a132e6ebf3dfdaf44946073f4f49`（零补丁）；仓外目录 `%TEMP%\nova-core-36\cam` 与独立缓存 `%TEMP%\nova-core-36\cam-em-cache`；编译开关 `-std=c++20 -Wall -Wextra -Werror -fno-rtti -fno-exceptions -ffp-contract=off`（`compile_commands.json` 逐条校验通过）。制品摘要：`harden_camera2d_runner.wasm` `220,545 B`，SHA-256 `1A774D06C01E12FC4CB6D7C179089E4E9238496A7097D2532EFE527B03AC277A`；`llvm-nm -C` 核验 `libnova_camera_2d.a` 与 runner 0 STL 容器符号；WASM 导入表仅含白名单原语；链接图 0 禁用库。 |
| 环境 | Windows 10 x64 + Emscripten `3.1.41-git` + Node `v26.13.0`；纯 CPU/WASM 无头路径（不外推 GPU）。 |
| 执行 | 命令：`. "C:\nv41sdk\private.ps1" -Cache "$env:TEMP\nova-core-36\cam-em-cache"; python -B tests/harden_camera2d/verify.py --output "$env:TEMP\nova-core-36\cam"` → 退出码 **`0`**。<br>- 活检：`emscripten_wasm32 undefined` **LIVE**（`defect_exit=1`, `clean_exit=0`, 捕获 `signed integer overflow`）；`emscripten_wasm32 address` **LIVE**（`defect_exit=1`, `clean_exit=0`, 捕获 `AddressSanitizer: heap-buffer-overflow`）。<br>- 3 目标逐项结果（全部比特级一致，`overall_hash=6e5ab239706c6db3`）：<br>  - `wasm`（1.08s）：`checks=31295, failures=0, leaks=0, allocs=8/8, peak_bytes=49664`；<br>  - `wasm_undefined`（0.33s）：`checks=31295, failures=0, leaks=0, allocs=8/8, peak_bytes=49664`；<br>  - `wasm_address`（0.62s）：`checks=31295, failures=0, leaks=0, allocs=8/8, peak_bytes=49664`。<br>- 分套件摘要：`SUITE_SAFEAREA`（2,127 / `a139a2d90368e872`）、`SUITE_ROUNDTRIP`（13,136 / `78411502cfe4bb4e`）、`SUITE_PAUSE_DAMPING`（8,736 / `541f8d65dca73002`）、`SUITE_ADVERSARIAL`（7,286 / `ef83b98cfff6f5f6`）。 |
| 原始材料 | `%TEMP%\nova-core-36\cam\summary.json`、`sanitizer_selfcheck.json`、`runs\commands.log`、`build_wasm\harden_camera2d_runner.map`。 |

### 运行 2：`RUN-CORE36-CAM2D-P13-20261224`（`engine/camera/2d/verify.py` + `tests/presentation/P13/verify.py` — MSVC x64 + Emscripten WASM 双端）

| 项目 | 实测记录 |
| --- | --- |
| 身份 | 日期 `2026-12-24`；运行号 `RUN-CORE36-CAM2D-P13-20261224`；执行者 `core-36`；目标档：Windows x64 MSVC Release + Emscripten `wasm32` Release 双端对照。 |
| 构建 | 基线 `b5680c0e1092a132e6ebf3dfdaf44946073f4f49`（零补丁）；仓外目录 `%TEMP%\nova-core-36\cam2d` 与 `%TEMP%\nova-core-36\p13`。制品摘要：<br>- `nova_p13_tests.exe`：`212,480 B`，SHA-256 `C18A024E87BB7724DD8D8BD031B70A0E10346BC2C7B29A85FDA4ED8BE43797BC`；<br>- `nova_p13_tests.wasm`：`211,336 B`，SHA-256 `C29F4DBA1330F7942466942E5F48772794E4A32D8DF0B4158DFDB254BDD9D649`；<br>- `nova_camera_2d_tests.exe`：`211,968 B`，SHA-256 `D55B8247C3631EAF37986919D7BD5F1E2C0916FCC6ED4C56B6143C8A764872A2`；<br>- `nova_camera_2d_purity_probe.exe`：`47,616 B`，SHA-256 `9558FD2B5E2D1D0E3304A2DDC171DAEA974A395C99D2F97DC130B35B38640945`。 |
| 环境 | Windows 10 x64 MSVC `19.44.35229.0` + Emscripten `3.1.41-git` / Node `v26.13.0`；离线无头 CPU/WASM 路径。 |
| 执行 | 1. `python -B tests/presentation/P13/verify.py --output "$env:TEMP\nova-core-36\p13"` → 退出码 **`0`**（`RESULT PASS`）：<br>   - `nova_p13_tests`（MSVC & WASM 双端一致）：`cases=9 checks=509 failures=0 failed_cases=0`（`V10_01` 18、`V10_02` 36、`V10_03` 195、`V10_04` 48、`V13_01` 15、`V13_02` 34、`V13_03` 40、`V13_04` 33、`V13_05` 90）；<br>   - `nova_camera_2d_tests`（MSVC & WASM 双端一致）：`cases=22 checks=8172 failures=0 failed_cases=0`；<br>   - `nova_camera_2d_purity_probe`（MSVC & WASM）：退出码 `0`；7/7 P13 公开头（含 `camera2d_director.hpp`、`target_types.hpp`、`target_graph_preflight.hpp`、`render_texture_pool.hpp`、`targets.hpp`）MSVC `/std:c++20 /W4 /WX /GR- /EHs-c- /Zs` 独立编译通过。<br>2. `engine/camera/2d/verify.py --output "$env:TEMP\nova-core-36\cam2d"` → 退出码 **`0`**（`RESULT PASS`）：<br>   - `nova_camera_2d_tests` MSVC 与 WASM 规范化输出逐字节一致（`22 cases, 8,172 checks, 0 failures`，`CAM03_ROUNDTRIP max_err=0.000126`）；<br>   - 原生 PE 导入表纯度：`nova_camera_2d_purity_probe.exe` 与 `nova_camera_2d_tests.exe` **仅导入 `['KERNEL32.dll']`**，链接图仅 4 个纯静态库（`LIBCMT.lib`, `libucrt.lib`, `libvcruntime.lib`, `nova_camera_2d.lib`），WASM map/js 0 禁用库，源码头文件闭包 0 越界依赖，6/6 公开头在 `cl` 与 `em++` 独立编译全通。 |
| 原始材料 | `%TEMP%\nova-core-36\cam2d\verification_summary.json`、`%TEMP%\nova-core-36\cam2d\logs\*`、`%TEMP%\nova-core-36\p13\msvc\`、`%TEMP%\nova-core-36\p13\wasm\`。 |

### 运行 3：`RUN-CORE36-PROBE-20261224`（仓外零 STL 专项探针 `probe_core36.cpp` — MSVC x64 + Emscripten WASM 双端）

| 项目 | 实测记录 |
| --- | --- |
| 身份 | 日期 `2026-12-24`；运行号 `RUN-CORE36-PROBE-20261224`；执行者 `core-36`；目标档：Windows x64 MSVC Release + Emscripten `wasm32` Release（Node `v26.13.0`）。 |
| 构建 | 源码 `%TEMP%\nova-core-36\probe_core36.cpp`（SHA-256 `E4095D5C470E9286E3B4CA857AD00EF3E0842D52023D43E7A565CFA099C5ECAD`），通过 `nova_apply_own_target_options` 以严格 C++20 零异常/零 RTTI 编译，仅链接 `nova_presentation_targets`、`nova_camera_2d`、`nova_foundation`。<br>- ADR-0012 静态门禁（调用 `scripts/check_docs.py::cpp_violations`）：`PROBE_STL_VIOLATIONS=0`；<br>- 链接图符号审计（`probe_msvc\probe_core36.map`）：`PROBE_MAP_STL_CONTAINER_HITS=0`；<br>- 制品摘要：`probe_core36.exe` `164,864 B`（SHA-256 `3FD61FC21E3E10DFB8021E3B0A9B041825AE2F2784EFD222F80843F6EEFD7E94`）；`probe_core36.wasm` `158,159 B`（SHA-256 `48768EE7EB8E2DDCF78400E508678BE9B21BAE9D6941C2A585C40AC24D8EBE27`）。 |
| 环境 | Windows 10 x64 MSVC `19.44.35229.0` + Emscripten `3.1.41-git` / Node `v26.13.0`；离线无头 CPU/WASM 路径。 |
| 执行 | MSVC `probe_core36.exe` 与 WASM `node probe_core36.js` 均以退出码 **`0`** 通过，且双端逐项与误差输出完全一致：<br>- `PASS CORE36_01_DualCameraSharedPoseIndependentReadback (checks=53 failures=0 active_allocs=0 active_bytes=0)`<br>- `PASS CORE36_02_FeedbackLoopAndInvalidDimsKeepOldPixelsAndHitTest (checks=49 failures=0 active_allocs=0 active_bytes=0)`<br>- `PASS CORE36_03_RotationAndResizeRecoveryExactRoundtrip (checks=2347 failures=0 active_allocs=0 active_bytes=0)`<br>- `PASS CORE36_04_DeviceLostEpochIsolationAndRecovery (checks=22 failures=0 active_allocs=0 active_bytes=0)`<br>- `PROBE_CORE36 summary cases=4 checks=2471 failures=0 failed_cases=0 max_roundtrip_err=0.000173 leaks=0` |
| 原始材料 | `%TEMP%\nova-core-36\probe_core36.cpp`、`%TEMP%\nova-core-36\probe_build\CMakeLists.txt`、`%TEMP%\nova-core-36\probe_msvc\probe_core36.map`。 |

### 运行 4：`RUN-CORE36-TD030-20261224`（`tests/presentation/td030_offscreen_blur/run_tests.py` — 正式 `Runtime2DApp` 消费链 + 复现上游 Emscripten 构建阻塞）

| 项目 | 实测记录 |
| --- | --- |
| 身份 | 日期 `2026-12-24`；运行号 `RUN-CORE36-TD030-20261224`；执行者 `core-36`；目标档：Windows x64 MSVC Release（`Runtime2DApp + RmlUi 6.1 + NullDevice`）+ Emscripten `wasm32` / Headless Chrome WebGL2（构建阻塞）。 |
| 构建 | 基线 `b5680c0e1092a132e6ebf3dfdaf44946073f4f49`（零补丁）；仓外目录 `%TEMP%\nova-core-36\td030`。MSVC 制品：`nova_td030_offscreen_blur_tests.exe` `7,118,336 B`，SHA-256 `7921BA6E84C20FE4A1159231D2CCE26CF25C78EC5C39FD0C5886DC466834B925`。 |
| 环境 | Windows 10 x64；MSVC `19.44.35229.0`；Emscripten `3.1.41-git`；本地已装 Chrome（因 Emscripten 编译阶段中止，本轮未到达浏览器执行）。 |
| 执行 | 命令：`python -B tests/presentation/td030_offscreen_blur/run_tests.py --output "$env:TEMP\nova-core-36\td030"` → 退出码 **`1`**（分阶段结果如下）：<br>1. **`[1/3]` ADR-0012 Zero-STL 静态审计**：**PASS**（5 文件 0 违规）。<br>2. **`[2/3]` Native MSVC 5 维度正式消费链（`nova_td030_offscreen_blur_tests.exe`，单独复跑退出码 `0`）**：**PASS**：<br>   - `PASS nova_td030_offscreen_blur_tests (5/5 dimensions verified, 0 failures)`；<br>   - 准入边界拒绝全零副作用：`ADMISSION 4097x1 code=1 allocations=0 submits=0`、`ADMISSION 4096x4096 / 4096x2048 / 2048x2048 / 8x8 code=4 allocations=0 submits=0`；<br>   - 稳态 120 帧遥测：`PERF_NULL_DEVICE frames=120 physPasses=4 offscreenPasses=2 offscreenSubmits=2 steadyWaitIdle=0 blurResidentBytes=1474560 blurPeakBytes=1474560 avgOffscreenNs=2083 avgEncodeNs=5100 avgPresentNs=1000`；<br>   - 覆盖 2 窗口（`char_win` / `shop_win`）同局部 `view-key="preview"` 绑定独立离屏目标与动态相机、Path A 死分支裁剪（`blurPassesCulled=2, physPasses=1`）、Path B 模态模糊（`blurPassesExecuted=2, physPasses=4`）、Path C 世界/全帧截帧、奇数 `257×129` RT、`0` 尺寸/越界视口钳制、16 上限第 17 项 `OutOfCapacity`、目标 #2 上传失败保旧帧与双窗点选、`OnDeviceLost` + 目标 #2 重建失败精准归因、重试 `RebindDevice` 恢复首击与 0 泄漏。<br>3. **`[3/3]` Emscripten WASM Node + Headless Chrome WebGL2 GPU 像素腿**：**FAIL / BLOCKED（上游跨文件编译失败，非 Camera2D/Targets 缺陷）**：<br>   - 复现命令：`cmake --build "$env:TEMP\nova-core-36\td030\build_wasm" --target nova_td030_offscreen_blur_tests nova_td030_webgl2_tests -j 1`；<br>   - 精确报错：`engine/runtime_2d/runtime_project_textures.cpp:949:10: error: variable 'isExistingTracked' set but not used [-Werror,-Wunused-but-set-variable]`；<br>   - 影响与责任：阻止 `b5680c0` 下任何开启 `NOVA_STRICT_WARNINGS=ON`（`-Werror`）的 Emscripten `nova_runtime_2d` 目标编译，连带阻塞 `td030` WASM Node 与 Headless Chrome WebGL2 GPU 像素实测。该文件归属 `CORE-03`/`04`/`35` 且受遗留 `high20-*` `Review` 占锁，待修复后重跑 `run_tests.py` 即可解除阻塞。 |
| 原始材料 | `%TEMP%\nova-core-36\td030\build_msvc\nova_td030_offscreen_blur_tests.exe`、`%TEMP%\nova-core-36\td030\build_wasm\`。 |

### 运行 5：`RUN-CORE36-DOCS-20261224`（仓库文档、STL 门禁与脚本单测）

| 项目 | 实测记录 |
| --- | --- |
| 身份 | 日期 `2026-12-24`；运行号 `RUN-CORE36-DOCS-20261224`；执行者 `core-36`。 |
| 执行 | 1. `python -B -m unittest discover -s scripts -p "test_*.py"` → 退出码 **`0`**（`Ran 122 tests in 190.087s OK`）；<br>2. `python -B scripts/check_docs.py` → 退出码 **`0`**（含新增 `reports/core/CORE-36.md`，0 断链、0 ADR-0012 STL 违规）。 |

## CORE-36 专项核验明细

### 1. 专项核验 A：双相机共用同一姿态，世界与离屏分别读回

| 验证层与入口 | 场景与固定输入 | 实测输出与关键断言 | 判定 |
| --- | --- | --- | :---: |
| `probe_core36` (`CORE36_01`, MSVC + WASM 双端) | `Camera2DDirector` 注册主视口 `vp=1`（`Surface`, `640×360`, DPR `1.5`, `Letterbox`, design `320×180`）与离屏视口 `vp=2`（`RenderTexture`, 奇数 `257×129`, `scaleFactor=1.0`, offset `(0,0)`）；双相机绑定同一权威姿态 `pos=(128,-64), rot=25°, zoom=1.75`；`RenderTexturePool` 建立独立主世界目标（`320×180`, 标记 `0xA1`）与离屏目标（`257×129`, 标记 `0xB2`），256 B 行对齐填充 `0xEE` 哨兵 | 双快照 `fixedState` 姿态误差 `≤ 1e-6`，世界点 `(152,-48)` 在双视口与嵌入式 UI 框往返均 `≤ 1e-3`；3-Pass 帧图 `PreflightTargetGraph` 返回 `livePassCount=3, culledPassCount=0, presentCount=1`；乱序围栏完成（离屏 fence `20` 先于主世界 fence `30`）：`20` 完成时仅离屏 `Ready` 交付紧排 `132,612 B`（`rowPitch 1280→1028`, 0 `0xEE` 泄漏，二次交付 `InvalidState`），`30` 完成时主世界独立交付 `230,400 B`（`0xA1` 无串扰）；退出 `inFlight=0, activeLeases=0, active_allocs=0` | 通过 |
| `nova_p13_tests` (`V10_01..02`, `V13_04..05`) + `nova_td030_offscreen_blur_tests`（MSVC `Runtime2DApp`） | `V10_02` 双矩阵 DPR/方向/RmlUi 点选向量、`V13_04` `257×129` 哨兵去填充与乱序读回、`V13_05` 批量原子发布；`td030` 双窗口 `char_win`/`shop_win` + Path C 世界/全帧截帧 | `nova_p13_tests` 9/9 用例 509 项全绿；`nova_td030_offscreen_blur_tests` 5/5 维度全绿，主帧与两离屏目标独立提取/读回/点选零串扰 | 通过（Null/CPU） |

### 2. 专项核验 B：反馈环或非法尺寸拒绝后旧像素与点选保留

| 验证层与入口 | 反例输入 | 实测错误码与拒绝时机 | 失败后旧状态与恢复实测 | 判定 |
| --- | --- | --- | --- | :---: |
| `probe_core36` (`CORE36_02`) + `nova_p13_tests` (`V13_02`) | ① 同 Pass 逻辑句柄读写 `hA`；② 同 Pass 物理槽别名（`hA` 写 + `hB` 读同 `PhysicalAllocationId`）；③ 跨 Pass 互环（`Pass 1` 读 `B` 写 `A`，`Pass 2` 读 `A` 写 `B`） | 全部在 `PreflightTargetGraph` 预检返回 **`ErrorCode::CyclicDependency`**（零重排、零提交） | 已发布 `hA`（`257×129`, `descRevision=1, contentVersion=1, bindingSeq=B1`）、旧 `0xC3` 像素读回、旧 `SnapshotToken` 与 `TransformEmbeddedTextureHitToWorld` 命中点漂移 `≤ 1e-6` | 通过 |
| `probe_core36` (`CORE36_02`) + `nova_p13_tests` (`V13_03`) + `td030` MSVC | ① 离屏目标 `0×129` / `257×0` / `8192×8192` / `UINT32_MAX×4` / `NaN` 清屏色；② `ResizeRenderTextureViewport` `0×129` / `257×0`；③ 调整 `512×256` 时注入 OOM；④ `td030` `4097×1` / `4096×4096` / 第 17 个离屏目标 & 目标 #2 上传失败 | `InvalidArgument` / `OutOfCapacity` / `OutOfMemory` 精准拒载（`td030` 准入日志 `allocations=0 submits=0`） | 全部失败后旧物理槽、旧像素、旧 `PresentFrameId` 与双窗点选保持不变；故障解除后成功调整至 `512×256`，旧令牌与旧 `contentVersion` 点选框被 `ErrorCode::VersionMismatch` 严格拒载，新点选框往返通过 | 通过 |

### 3. 专项核验 C：旋转与缩放恢复后屏幕与世界坐标往返一致（0 泄漏）

| 验证层与入口 | 旋转 / 缩放 / 最小化恢复矩阵 | 实测往返精度与泄漏结果 | 判定 |
| --- | --- | --- | :---: |
| `probe_core36` (`CORE36_03..04`, MSVC + WASM 双端) | 竖屏刘海 `390×844 (DPR 3→2)` → 横屏 `844×390` → `0×0` 最小化（点选拒载）→ 负 DPR `-1.0` & 负安全区拒绝（原子保旧）→ 恢复横屏 `1280×720 (DPR 1.5)` → 倒置竖屏 `720×1280 (DPR 2.0)` → 奇数 `801×601 (DPR 1.25)`，每档叠加 8 组相机旋转角（`0°, 30°, 45°, 90°, 135°, 180°, 270°, -60°`）× 9 点网格 + 离屏 RT `192×108 → 非法 0×108 拒载 → 奇数 333×177 → 512×256` 恢复 + `OnDeviceLost` 代次 `3→4` 隔离恢复 | 2,347 + 22 项检查全绿；陈旧令牌全部返回 `VersionMismatch`；全矩阵最大往返误差 **`0.000173`**（远低于 `1e-3` 阈值）；双端 `active_allocs=0, active_bytes=0, leaks=0` | 通过 |
| `tests/harden_camera2d/verify.py`（WASM + UBSan + ASan）+ `engine/camera/2d/verify.py`（MSVC + WASM） | 6 设备档 × 5 `ScaleMode` × 3 `SafeAreaPolicy` × 300 组随机 `rot ∈ [-4π,4π], zoom ∈ [0.1,16]`、`0/90/180/270°` 四向旋转（2,048 项）、90° 屏幕旋转 + `0×0` 最小化恢复、奇像素分屏无缝舍入、反双重扣除与原子回滚 | `harden_camera2d` 3 目标 `31,295` 项 0 失败 0 泄漏（`overall_hash=6e5ab239706c6db3`）；`nova_camera_2d_tests` 双端 `8,172` 项 0 失败（`CAM03_ROUNDTRIP max_err=0.000126`） | 通过 |

### 4. 遗留占锁与上游阻塞说明

1. **遗留 `Review` 占锁（本轮零修改）**：
   - `high20-lead`（2026-12-21 `Review`，基线 `d7763f4`）：占用 `engine/camera/2d`、`tests/harden_camera2d`（`C11-1220-camera`）、`engine/runtime_2d/presentation/targets/render_texture_pool.{hpp,cpp}`、`engine/runtime_2d/runtime_app_render.cpp`、`tests/presentation/td030_offscreen_blur/*`（`C09-1220-rendergraph` / `C09-1220-rendergraph-gpu` / `C26-1221-td030`）；
   - `high20-rendergraph`（2026-12-20 `Review`，基线 `d7763f4`）：占用 `tests/presentation/P13/test_p13_camera_rt.cpp`（`C09-1220-rendergraph-batch`）。
2. **上游 `b5680c0` 阻塞项（非 CORE-36 写集）**：
   - [engine/runtime_2d/runtime_project_textures.cpp](../../engine/runtime_2d/runtime_project_textures.cpp#L949) 的 `bool isExistingTracked = false;` 在 Emscripten Clang `-Wall -Wextra -Werror` 下触发 `-Wunused-but-set-variable`，阻塞 `tests/presentation/td030_offscreen_blur/run_tests.py` 的 WASM Node 与 Headless Chrome WebGL2 硬件像素腿。复测条件：由 `CORE-03`/`04`/`35` 或对应持锁方移除未读变量后，在仓外重跑 `python -B tests/presentation/td030_offscreen_blur/run_tests.py --output "$env:TEMP\nova-retest-td030"` 补齐 WebGL2 GPU 像素实测。

## 分项判定与独立复核

按[完成标准 15 项检查](../../docs/engineering/DEFINITION_OF_DONE.md)逐项判定如下（仅明确实跑通过的项标通过，缺失硬件 GPU/跨端或受上游构建阻塞的项据实标阻塞或未测）：

| 检查号与目标 | 预期或断言引用 | 运行号、实测与原始材料 | 判定 | 缺口、负责人、复测条件 |
| --- | --- | --- | :---: | --- |
| 01 功能 | [CORE-36](../../docs/engineering/CORE_ACCEPTANCE.md#core-36)、`CAM-01..05`、`V10-01..04`、`V13-01..05`、`TD-030` 双相机共用姿态、独立读回、旋转与离屏点选 | `RUN-R19-CORE36-TD030`（MSVC + WASM Node + **Headless Chrome ANGLE WebGL2 GPU** 全部 PASS）、`RUN-R19-CORE36-P13`（509 + 8,172 项双端）、`RUN-R19-CORE36-CAM2D`（8,172 项双端）、`RUN-R19-CORE36-HARDEN`（31,295 项×3 档） | 通过 | 桌面 WebGL2 硬件像素已实测通过；D3D12 / Android / iOS 边界见 09。 |
| 02 边界 | 奇数 `257×129` RT、`801×601` 奇像素无缝分屏、DPR 1..4 钳制、16 离屏上限第 17 项拒载、`4097×1`/`UINT32_MAX×4` 溢出、`0×0` 最小化、半开区间右/下边拒载 | `RUN-R19-CORE36-HARDEN`、`RUN-R19-CORE36-P13`、`RUN-R19-CORE36-CAM2D`、`RUN-R19-CORE36-TD030`（含 WebGL2 奇数 RT `oddNonClear=11520`） | 通过 | 无。 |
| 03 错误 | 逻辑/物理别名同 Pass 反馈环、跨 Pass 互环（`CyclicDependency`）、非法尺寸/DPR/安全区/NaN、`VersionMismatch`/`StaleLease`/`CrossContext`/`OutOfMemory`/`DeviceLost` | `RUN-R19-CORE36-HARDEN`、`RUN-R19-CORE36-P13`、`RUN-CORE36-PROBE-20261224`、`RUN-R19-CORE36-TD030`（MSVC + WASM 准入 `allocations=0 submits=0`） | 通过 | 无。 |
| 04 恢复 | 反馈环/非法尺寸/OOM/上传失败后旧像素与点选完好保留；旋转/最小化/调整大小/`OnDeviceLost` 后恢复成功且旧令牌拒载 | `RUN-R19-CORE36-TD030`（WebGL2 `stage=same_size_reinitialized err=0@0() diffAfterClose=0 attachmentRetry=5 leaks=0` + MSVC/WASM 5/5 维度）、`RUN-CORE36-PROBE-20261224`、`RUN-R19-CORE36-P13` | 通过 | 桌面 WebGL2 GPU 上下文重建与同尺寸恢复已实测通过。 |
| 05 生命周期 | 句柄代次递增、跨世界 `CrossContext`、围栏门控瞬态复用、调整大小自动取消旧 `bindingSeq` 读回、设备代次隔离、退出零存活对象 | `RUN-R19-CORE36-P13`、`RUN-CORE36-PROBE-20261224`、`RUN-R19-CORE36-TD030`（MSVC + WASM + WebGL2 退出 0 泄漏） | 通过 | 无。 |
| 06 内存 | `HeapAllocator` 零泄漏 + Emscripten ASan/UBSan 双检测器活检与实跑 | `RUN-R19-CORE36-HARDEN`（ASan LIVE + UBSan LIVE，`allocs=8/8, leaks=0`）；`RUN-R19-CORE36-TD030`（MSVC + WASM + WebGL2 `leaks=0`） | 通过 | 无。 |
| 07 并发 | 快照不可变值语义与单渲染线程发布边界 | `Camera2DDirector`/`RenderTexturePool` 属单渲染线程写入 + 不可变值快照消费契约 | N/A（单写者 + 值快照契约） | 并发任务消费快照由 `CORE-15`/`CORE-16`/`CORE-24` 覆盖。 |
| 08 性能 | 预设负载下 GPU 渲染耗时与稳态 `WaitIdle` 计数 | `RUN-R19-CORE36-TD030`：WebGL2 ANGLE GPU `steadyWaitIdle=0, glErr=0, avgMs=2.533, blurPhys=4, closedPhys=1`；`NullDevice` 120 帧 `steadyWaitIdle=0, blurResidentBytes=1474560` | 通过（桌面 WebGL2 + NullDevice） | 长稳曲线与移动 GPU 档归属后续平台基准。 |
| 09 跨端 | 按 [ADR-0024](../../docs/adr/0024-four-platform-delivery.md) 分列 Windows D3D12、Android GLES3 & Vulkan、iOS Metal、桌面与移动 WebGL2 | **桌面 Chrome WebGL2 GPU（`RUN-R19-CORE36-TD030`）与 Windows MSVC x64 + Emscripten `wasm32` 双端全部 PASS**；D3D12 / Android / 移动 WebGL2 未在本轮实跑；iOS Metal 受 Windows 主机阻塞 | 通过（MSVC + WASM + 桌面 WebGL2 GPU）；其余硬件后端见缺口 | D3D12（需烘焙着色器包）、Android/iOS 与移动 WebGL2 由对应四端真机验收补齐，本记录不外推。 |
| 10 正式集成 | 正式 `Runtime2DApp + RmlUi 6.1` `<nova-view>` 离屏渲染、点选、Path A/B/C 与恢复 | `RUN-R19-CORE36-TD030`：Native MSVC + Emscripten WASM Node + **Headless Chrome WebGL2 GPU** 三端正式消费链全部 PASS（0 失败、0 泄漏） | 通过 | 完整组合帧含 Sprite/Spine/VFX/UI 另由 `CORE-40` 统筹。 |
| 11 真实制品 | 仓外独立构建实际可执行与 WebGL2 WASM 制品运行 | `RUN-R19-CORE36-TD030`、`RUN-R19-CORE36-P13`、`RUN-R19-CORE36-CAM2D`、`RUN-R19-CORE36-HARDEN` 全量仓外干净构建并实跑 | 通过（测试与 WebGL2 制品） | 正式游戏导出包归属平台导出与 N04 同源复核。 |
| 12 可观测性 | 精准 `ErrorCode`、局部 `OffscreenTargetRenderStatus`、`OffscreenRecoveryReport`、确定性哈希与原始日志 | `RUN-R19-CORE36-TD030` JSON 报告、`RUN-R19-CORE36-HARDEN` 哈希 `6e5ab239706c6db3`、`RUN-R19-CORE36-CAM2D` 汇总 | 通过 | 无。 |
| 13 自动化回归 | `harden_camera2d` + `camera2d` + `P13` + `td030_offscreen_blur`（全 4 腿）+ `check_docs.py` + `scripts/test_*.py` | `RUN-R19-CORE36-*` 全量套件退出码 `0`（0 失败、0 泄漏） | 通过 | 无。 |
| 14 兼容 | 公共 API/ABI、ADR-0012 零 STL、PE 导入与 WASM/链接图纯度、独立头文件编译 | `nova_camera_2d` 仅导入 `KERNEL32.dll`；6+7 公开头独立编译全通；5/5 TD-030 文件 0 STL 违规 | 通过 | 无。 |
| 15 独立复核 | 独立复核人核对写集、基线、报告口径并在独立仓外目录复跑 | 待 `@rev-r19-b` 独立复核 Round 19 验证结果 | 未测（待复核） | 复核人：`@rev-r19-b`。 |

### 独立复核栏

- **状态**：待 `@rev-r3-render` 复核签署。
- **独立复现命令**（仓库根 PowerShell 5.1）：
  ```powershell
  # 1. harden_camera2d (Emscripten WASM Release + ASan LIVE + UBSan LIVE, 31,295 checks)
  . "C:\nv41sdk\private.ps1" -Cache "$env:TEMP\nova-rev-r3b-core36\cam-em-cache"
  python -B tests/harden_camera2d/verify.py --output "$env:TEMP\nova-rev-r3b-core36\cam"

  # 2. P13 (MSVC + WASM: nova_p13_tests 509 checks + nova_camera_2d_tests 8,172 checks + 7 standalone headers)
  python -B tests/presentation/P13/verify.py --output "$env:TEMP\nova-rev-r3b-core36\p13"

  # 3. engine/camera/2d dual-target + PE import & link-map purity
  . "C:\nv41sdk\private.ps1" -Cache "$env:TEMP\nova-rev-r3b-core36\cam2d-em-cache"
  cmd /c ('call "D:\UnityBuildTools2022\VC\Auxiliary\Build\vcvars64.bat" >nul && python -B engine/camera/2d/verify.py --output "' + "$env:TEMP\nova-rev-r3b-core36\cam2d" + '"')

  # 4. TD-030 formal Runtime2DApp offscreen suite (MSVC 5/5 PASS; omit --skip-wasm to reproduce runtime_project_textures.cpp:949 WASM blocker)
  python -B tests/presentation/td030_offscreen_blur/run_tests.py --output "$env:TEMP\nova-rev-r3b-core36\td030" --skip-wasm

  # 5. Repository docs & scripts gate
  python -B scripts/check_docs.py
  python -B -m unittest discover -s scripts -p "test_*.py"
  ```

---

## Round 5 硬化记录：`target_graph_preflight.{hpp,cpp}` 环路/反馈与边界审计（基线 `670cb16`）

**结论摘要（Round 5 / `r5-core36-targ`）**：在基线 `670cb16` 上对 [target_graph_preflight.hpp](../../engine/runtime_2d/presentation/targets/target_graph_preflight.hpp) 与 [target_graph_preflight.cpp](../../engine/runtime_2d/presentation/targets/target_graph_preflight.cpp) 执行全量边界与依赖图审计，定位并修复 **7 类真实边界/代次/版本/子资源缺陷**（严格遵守 [ADR-0012](../../docs/adr/0012-stl-boundary.md) 零 STL、零动态堆分配、零公共 API/ABI 破坏）。仓外目录 `%TEMP%\nova-r5-core36\` 实跑 **P13 双端（MSVC x64 + Emscripten wasm32 + 7 公开头独立编译）**、**TD-030 MSVC 5 维度正式消费链（`--skip-wasm`）**、**仓外零 STL 边界探针 `probe_target_graph_preflight` 双端（MSVC x64 + Emscripten wasm32，9 组用例 / 387 项断言，0 失败、0 泄漏、0 STL 违规）** 与 **`scripts/check_docs.py`** 全部 PASS。上游跨文件构建阻塞 [engine/runtime_2d/runtime_project_textures.cpp](../../engine/runtime_2d/runtime_project_textures.cpp#L949)（Emscripten `-Werror,-Wunused-but-set-variable`）位于本轮写集之外，仍按实保持阻塞记录、未触碰亦未放宽 `-Werror`。

### 发现与修复清单（零 ABI 破坏）

1. **半初始化句柄与同帧陈旧代次句柄漏检（`ErrorCode::InvalidHandle`）**：此前当 `physicalAllocId` 有效时，半初始化逻辑句柄（如 `{worldKey=1, slot=1, generation=0}`）会被静默放行，且同一 `(worldKey, slot)` 在同帧/同 Pass 内混用不同 `generation`（甚至共享同一 `physicalAllocId`）也会漏检。现严格区分纯瞬态全零逻辑句柄 `{0,0,0}` 与半初始化非法句柄，并在 Pass 1 拒绝同 `(worldKey, slot)` 的跨代次/同 Pass 代次冲突。
2. **被后续覆盖破坏的陈旧 `contentVersion` 读取漏检（`ErrorCode::VersionMismatch`）**：此前若 Pass 0 写 `(hA, physA, v1)`、Pass 1 覆写 `(hA, physA, v2)`、Pass 2 读 `(hA, physA, v1)`（或 Pass 0 覆写 `v2` 后 Pass 1 读导入 `v1`），Pass 2 会跳过 Pass 1 并误命中 Pass 0 返回成功。现按物理后备（`SamePhysicalBacking`）逆序追踪覆盖区间，精准以 `VersionMismatch` 拒绝已被覆写的旧版本读，同时完整保留不同物理后备的 `HistoryDoubleBuffered` 合法场景。
3. **同 `(logicalHandle, non-zero contentVersion)` 物理分配失配漏检（`ErrorCode::StaleLease`）**：此前若写入端绑定 `physA` 而读取端同逻辑句柄同非零版本却绑定 `physB`，因 `ResourcesAlias` 仅按逻辑句柄命中而被静默放行。现对同逻辑句柄同非零版本但不同物理分配 ID 返回 `StaleLease`。
4. **`LoadOp::Load` 越过中间 `StoreOp::DontCare` 与跨物理分配加载漏检（`ErrorCode::InvalidState`）**：此前 `LoadOp::Load` 扫描只匹配 `storeOp == Store`，当中间 Pass 以 `StoreOp::DontCare` 丢弃目标内容时仍误判更早的 `Store` 有效；且在目标切换新物理分配（`physA → physB`）后仍误判 `physB` 已有前置内容。现按 `SamePhysicalBacking` 逆序做精确子资源覆盖，拦截被 `DontCare` 丢弃或未初始化新物理槽的 `LoadOp::Load`。
5. **多子资源分离生产漏保活与部分子资源前向引用漏检（`ErrorCode::CyclicDependency` / `MissingDependency` / `InvalidState`）**：此前读端仅记录单个 `lastEarlierProducerIdx`，导致多 mip/多 layer/多 aspect 分离写入时较早生产者被误裁剪、部分 mip 的 `StoreOp::DontCare` 或缺失生产者被漏检、以及“先写 mip 0 → 读 `[0,2)` → 后写 mip 1”的部分子资源前向环被 `foundEarlierProducer` 掩盖。现使用零堆分配的固定缓冲半开盒减法（`UncoveredSubresources`，上限 128 盒、溢出显式返回 `OutOfCapacity`）精确追踪完整子资源覆盖与全部活生产者边，并优先拦截同非零版本后向写入前向环（确保 `P0:write v1 → P1:read v2 → P2:write v2` 精确返回 `CyclicDependency`）。
6. **非法枚举值与未知位掩码未拦截（`ErrorCode::InvalidArgument`）**：新增对 `PassResourceAccess`、`AttachmentLoadOp`、`AttachmentStoreOp` 及 `SubresourceAspect` / `TargetUsageFlags` 未知高位的显式校验。
7. **物理通道拆分计数（`physicalPassSplits`）漏计切写目标与不兼容 Load/Store**：补齐 `PassesHaveCompatibleWriteTargets`，在菱形 DAG 切换不同写目标（如 `B → C`）、拷贝 Pass 或不兼容 `Clear`/`DontCare` 时准确累加 `physicalPassSplits`，同时在错误返回中将 `offendingPassId` 写入 `Error::position` 提升可观测性。

### Round 5 实测记录（仓外 `%TEMP%\nova-r5-core36\`）

| 运行号与套件 | 命令与构建档 | 实测结果与制品摘要 | 判定 |
| --- | --- | --- | :---: |
| `RUN-R5-CORE36-P13` (`tests/presentation/P13/verify.py`) | `python -B tests/presentation/P13/verify.py --output "$env:TEMP\nova-r5-core36\p13"`（MSVC x64 Release + Emscripten wasm32 Release + 7 公开头独立编译 + `check_docs.py`） | 退出码 **`0`**（`RESULT PASS`）：<br>- `nova_p13_tests`（MSVC + WASM 双端一致）：`cases=9 checks=509 failures=0 failed_cases=0`（`nova_p13_tests.exe` `220,672 B` SHA-256 `3178988FF7EF943A0F9A3DD52FCF3F2E71C05BC1F16907111C9C5F08A628A713`；`nova_p13_tests.wasm` `217,820 B` SHA-256 `614705A23499E0DD0935266C2E2CEE296192611A8DC264688518B263F384DBE7`）；<br>- `nova_camera_2d_tests`（MSVC + WASM 双端一致）：`cases=22 checks=8172 failures=0 failed_cases=0`；<br>- `nova_camera_2d_purity_probe`（MSVC + WASM）与 7/7 公开头独立编译全通。 | 通过 |
| `RUN-R5-CORE36-TD030` (`tests/presentation/td030_offscreen_blur/run_tests.py --skip-wasm`) | `python -B tests/presentation/td030_offscreen_blur/run_tests.py --output "$env:TEMP\nova-r5-core36\td030" --skip-wasm`（MSVC x64 Release `Runtime2DApp + RmlUi 6.1 + NullDevice`） | 退出码 **`0`**：`zeroStl` 5/5 文件 0 违规；`PASS nova_td030_offscreen_blur_tests (5/5 dimensions verified, 0 failures)`；`nova_td030_offscreen_blur_tests.exe` `7,126,528 B` SHA-256 `08C9B6A0500211A22EAFAB6B771E67512F69E9FC5EE39A2752B52B03909D1AFF`。（WASM/WebGL2 腿仍受上游 `runtime_project_textures.cpp:949` `-Werror,-Wunused-but-set-variable` 阻塞，详见上文运行 4。） | 通过（MSVC）；WASM 腿仍受上游阻塞 |
| `RUN-R5-CORE36-PROBE`（零 STL 边界探针 `%TEMP%\nova-r5-core36\probe\probe_target_graph_preflight.cpp`） | MSVC x64 Release + Emscripten wasm32 Release（`nova_apply_own_target_options`，Node `v26.13.0`）+ `scripts/check_docs.py::cpp_violations` + `.map` 符号审计 | 双端退出码 **`0`** 且逐项一致：<br>- `PROBE_TARGET_GRAPH_PREFLIGHT summary cases=9 checks=387 failures=0 failed_cases=0 leaks=0`（覆盖直接自反馈环、2/3 跳跨 Pass 与物理别名/部分子资源环、单层/双层菱形 DAG 与死分支裁剪及物理通道拆分、重复 Pass/写 ID、零/越界/溢出子资源与纹理尺寸及非法枚举、半初始化/陈旧代次/覆写版本/物理失配/`LoadOp::Load` 边界、多子资源分离生产与部分写传播、0/32/33 Pass 与 16/17 Resource 精确与超限容量、拒绝后零局部状态变更与 0 堆泄漏）；<br>- `STL_VIOLATIONS=0`、`MAP_STL_CONTAINER_HITS=0`；<br>- 制品：`probe_target_graph_preflight.cpp` `55,680 B`（SHA-256 `73CCDBD97E8CC8BBCBC05E7A475C0A9274156CEDEB73DC433ED8F8058D6C6823`）、`probe_target_graph_preflight.exe` `122,880 B`（SHA-256 `F06486ADA32B5D22FE794989D1CA5FBDD3BEB46FB115EF27B6656F56290BD812`）、`probe_target_graph_preflight.wasm` `111,679 B`（SHA-256 `83A3B1E0EF87836744774619952EB5354C981E1FC3C8D683DDD61A04C0DD7C78`）。 | 通过 |
| `RUN-R5-CORE36-DOCS` (`scripts/check_docs.py`) | `python -B scripts/check_docs.py` | 退出码 **`0`**（0 断链、0 ADR-0012 STL 违规）。 | 通过 |

---

## Round 19 全量闭环记录：WebGL2 硬件像素 + MSVC/WASM 双端全绿（基线 `09c7af2`）

在 Round 18 Wave A 解除上游 `runtime_project_textures.cpp:949` Emscripten `-Werror` 阻塞后，本轮（`R19-CORE30-36-39`，认领人 `7ec40b9c-a2ca-406b-9d93-fde2418fe34c`，仓外隔离目录 `D:\nova-tmp\r19-core30-36-39`，交付前已清理）于基线 `09c7af2` 全量执行离线验证：

| 运行号与套件 | 命令与构建档 | 实测结果 | 判定 |
| --- | --- | --- | :---: |
| `RUN-R19-CORE36-TD030` (`tests/presentation/td030_offscreen_blur/run_tests.py`) | `. "C:\nv41sdk\env.ps1"; python -B tests/presentation/td030_offscreen_blur/run_tests.py --output "D:\nova-tmp\r19-core30-36-39\td030"`（Zero-STL + Native MSVC x64 + Emscripten WASM Node + Headless Chrome ANGLE WebGL2 GPU） | 退出码 **`0`**：<br>- `zeroStl`：`5/5` 文件 0 违规；<br>- `nativeMsvc`：`PASS nova_td030_offscreen_blur_tests (5/5 dimensions verified, 0 failures)`，`PERF_NULL_DEVICE frames=120 physPasses=4 offscreenPasses=2 offscreenSubmits=2 steadyWaitIdle=0 blurResidentBytes=1474560`；<br>- `wasmNodeNullDevice`：`PASS nova_td030_offscreen_blur_tests (5/5 dimensions verified, 0 failures)`；<br>- **`webgl2ChromeGpu`（Headless Chrome ANGLE GPU）**：`PASS stage=same_size_reinitialized err=0@0() diffRtA=7680 diffRtB=0 oddNonClear=11520 sharpEdge=526400 blurEdge=206354 diffSharpBlur=61440 diffAfterClose=0 blurPhys=4 closedPhys=1 worldMagenta=0 fullMagenta=3752 diffWorldFull=4480 diffMainFull=0 steadyWaitIdle=0 glErr=0 avgMs=2.533 leaks=0 attachmentRetry=5`。 | 通过 |
| `RUN-R19-CORE36-P13` (`tests/presentation/P13/verify.py`) | `. "C:\nv41sdk\env.ps1"; python -B tests/presentation/P13/verify.py --output "D:\nova-tmp\r19-core30-36-39\p13"`（MSVC x64 + Emscripten wasm32 + 7 公开头 + `check_docs.py`） | 退出码 **`0`**（`RESULT PASS`）：`NOVA_P13_TESTS 9 cases / 509 checks / 0 failures` 与 `NOVA_CAMERA_2D_TESTS 22 cases / 8172 checks / 0 failures` 双端一致，7/7 公开头通过。 | 通过 |
| `RUN-R19-CORE36-CAM2D` (`engine/camera/2d/verify.py`) | `. "C:\nv41sdk\env.ps1"; cmd /c 'call "D:\UnityBuildTools2022\VC\Auxiliary\Build\vcvars64.bat" >nul && python -B engine/camera/2d/verify.py --output "D:\nova-tmp\r19-core30-36-39\cam"'` | 退出码 **`0`**（`RESULT PASS`）：22/22 用例 8,172 项双端一致，PE 仅导入 `KERNEL32.dll`，6/6 公开头 `cl`/`em++` 全通，`check_docs.py` 与 `scripts/test_*.py` 全绿。 | 通过 |
| `RUN-R19-CORE36-HARDEN` (`tests/harden_camera2d/verify.py`) | `. "C:\nv41sdk\env.ps1"; python -B tests/harden_camera2d/verify.py --output "D:\nova-tmp\r19-core30-36-39\hcam"`（Emscripten WASM Release + UBSan LIVE + ASan LIVE） | 退出码 **`0`**：`PASS targets=3 checks=31295 leaks=0 overall_hash=6e5ab239706c6db3`（UBSan/ASan 双活检 `LIVE`）。 | 通过 |
