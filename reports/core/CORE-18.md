# CORE-18 任务证据记录：初始化失败注入与重复重启（Init Failure Injection & Repeated Restart）

依据 [核心研发验收矩阵 CORE-18](../../docs/engineering/CORE_ACCEPTANCE.md#core-18)、[核心派工台账](../../specs/core-work.md)、[任务证据模板](../../docs/templates/EVIDENCE.md)、[研发交付与验收标准](../../docs/engineering/DEFINITION_OF_DONE.md) 与 [验证指南](../../docs/engineering/TESTING.md) 记录本次同版实跑与源码核查证据。

**结论摘要（2026-12-24 · 基线 `f82b667` · 结论：PASS / 零源码修改）**

- **既有长稳套件 [tests/soak_2d_lifecycle/verify.py](../../tests/soak_2d_lifecycle/verify.py) 全绿（PASS）**：Emscripten WASM32 Release / UBSan / ASan+LSan 三档（全部 3 项消毒器活性自检 `LIVE`）退出码 `0`，`434,349` 项断言 `0` 失败、`0` 内存泄漏，100 轮完整重启 6 内存域稳态 `1,301,232 B → 1,301,232 B`（`delta_steady_bytes=0`、`monotonic_growth_rounds=0`），三档跨端 SHA-256 `a5979fe42ad12cf26df5a4eee7430352e271a9e0d3fbc95caa00da5fed08532a` 逐位一致。
- **真实 `Runtime2DApp` 仓外零 STL C++20 专项探针 `probe_core18.cpp` 全绿（PASS）**：MSVC x64 Release（`19.44.35229`，`/W4 /WX /GR- /EHs-c-`，含真实 RmlUi 6.1 HUD 与多核 `JobSystem`）退出码 `0`，`3,637` 项断言 `0` 失败：
  - **Suite 1（36 项逐阶段初始化失败注入）**：覆盖非法工作线程策略/分块、非法配置与会话标识、非法驱动选择、Stage 2 着色器清单/项目 PNG/外置纹理失败、Stage 3 输入映射失败、Stage 4 本地化/循环回退/坏 CSV 失败、Stage 6 UI 路径/UTF-8 主题/`configureHud`/`prepareHudLocale`/失败字体光栅器 `FailingGlyphRasterizer`（`init=Err code=8, rasterCalls=18`）、Stage 7 脚本 `LoadSource` 失败、Stage 8 启动工作线程后的 `PackageMount` 失败与自取消、Stage 9 晚阶段 `OnReset`/`ResetWorld` 失败及运行中重入保护；全部回滚至基线（`appHeap=0 B / 0 blocks`、`gpu.liveResources=0`、`WorkerThreadCount=0`、回调计数精确匹配），随后恢复启动、完成首个有效固定步 `StepFixedTicks(1)` 与 `RenderFrame()` 并干净关停。
  - **Suite 2（777 个单点 OOM 穷举注入）**：对 `HEADLESS_0W`（362 个分配点）与 `UI_2W`（415 个分配点）逐一注入第 `k` 次分配失败（共 777 次）：356 + 394 次返回 `Err` 并严格回滚至零基线；6 + 21 次非致命可选分配降级后返回 `Ok`，且全部 27 例均可干净完成 `StepFixedTicks(1)` + `RenderFrame()` + `Shutdown()` 并归零；777 次注入全程 `0` 崩溃、`0` 内存泄漏、`0` GPU 残留、`0` 滞留工作线程，解除故障后立即恢复成功。
  - **Suite 3（25 轮全周期重启 + 20 轮连续 `Restart()` 长稳）**：覆盖工作线程策略 `{0, 2, 4, Auto(-1)}`、`CustomSimulation` 与 `ScriptDriven`、`enableUi=true/false`、触觉反馈与在途异步读（验证 `Restart()` 后迟到异步回调零投递、`Shutdown()` 时马达归零）；同档稳态内存 `7,048,761 B → 7,048,761 B`（`Δ=0 B`）、GPU `liveResources` `61 → 61`（`Δ=0`）；20 轮连续 `Restart()` 稳态 `R5=7,051,369 B → R20=7,051,369 B`（`Δ=0 B`）、GPU `61 → 61`（`Δ=0`），每轮重启后 `WorldKey` 递增、`simTick` 归零且首个固定步与渲染正常完成；最终 `Shutdown()` 严格归零（`appHeap=0 B`、`gpu.liveResources=0`、`devHeap delta=0 B`、`workers=0`）。
- **零源码修改与权属边界**：[engine/runtime_2d/runtime_app.cpp](../../engine/runtime_2d/runtime_app.cpp) 与 `tests/soak_2d_lifecycle/` 当前由遗留 2026-12-21 `high20-lead` 持有 `Review` 认领，本轮实测未检出需要修改源码的阻塞或功能缺陷，严格限定写集为本证据报告 `reports/core/CORE-18.md`（按[完成标准](../../docs/engineering/DEFINITION_OF_DONE.md)零代码变更交回同版复核）。

---

## 任务与预登记

| 项目 | 记录内容 |
| --- | --- |
| 归属 | [25 领域交付总表](../../docs/engineering/PRODUCTION_READINESS.md) 领域 `22 Runtime Assembly`（关联 `02 Memory`、`03 Jobs`、`04 Kernel`）；主责 `CORE-18` / 原主责 [C22-05](../../specs/009-industrial/work.md)；需求 `PRD-002`、`PRD-004`；前置已完成基线 `CORE-12`（分配失败注入）、`CORE-15`（任务取消与排空）；关联契约 [RFC-0019 运行时事务与恢复](../../docs/rfc/0019-runtime-transactions.md)、[ADR-0012 零 STL 边界](../../docs/adr/0012-stl-boundary.md)、[ADR-0024 四端交付](../../docs/adr/0024-four-platform-delivery.md)；前次记录 [tests/soak_2d_lifecycle/evidence.md](../../tests/soak_2d_lifecycle/evidence.md) |
| 验收范围 | **交付物**：本证据报告 `reports/core/CORE-18.md`（零源码改动）及仓外可复现零 STL C++20 探针 `%TEMP%\nova-core-18\probe_core18.cpp`。<br>**正式消费者**：`nova::runtime2d::Runtime2DApp`（[runtime_app.hpp](../../engine/runtime_2d/runtime_app.hpp)、[runtime_app.cpp](../../engine/runtime_2d/runtime_app.cpp)、[runtime_app_sim.cpp](../../engine/runtime_2d/runtime_app_sim.cpp)）及其装配的 12+ 引擎核心静态库与 RmlUi 6.1 UI 栈。<br>**适用目标**：Windows x64 MSVC Release（真实 `Runtime2DApp` + 多核 `JobSystem` + RmlUi 6.1 + `NullDevice`）与 Emscripten wasm32 Release / UBSan / ASan+LSan（Node 宿主 `tests/soak_2d_lifecycle/`）。<br>**排除范围**：不修改被遗留 `high20-lead` `Review` 占用的 `engine/runtime_2d/runtime_app.cpp` 与 `tests/soak_2d_lifecycle/`；不含真机 GPU（D3D12/Vulkan/GLES3/Metal/WebGL2）小时级长稳、Android/iOS 真机热降频及独立游戏包产品放行审批（不外推）。 |
| 预期 | **正常输入**：合法配置下 `Initialize` / `InitializeWithWorkers` / `InitializeWithPackage` 成功，工作线程数等于 `InspectWorkerThreadPolicy(policy).resolvedWorkers`，首个固定步 `StepFixedTicks(1)` 与 `RenderFrame()` 成功；`Restart()` 递增 `WorldKey`、重置 `simTick=0` 并保持会话累积 `CommittedStepCount()` 不回退，随后首个固定步成功；`Shutdown()` 完整回收全部资源。<br>**失败输入**：在 Stage 0–9 各初始化阶段注入非法配置、非法工作线程数、非法主题/字体/光栅器、脚本/挂载/重置失败，以及在初始化全程第 `k=1..N` 次堆分配逐点注入 OOM，均不得崩溃、不得泄漏堆内存/GPU 资源/工作线程、不得残留悬挂或多余回调，且 `IsInitialized()==false`、`HasRetainedMemory()==false`、`gpu.Stats().liveResources==0`、`HeapAllocator.ActiveCount/ActiveBytes/InvalidFree/CrossFree==0`、`WorkerThreadCount()==0`。<br>**恢复后首次操作**：每次失败回滚或 `Shutdown()` 后，解除故障立即重新 `Initialize` 并执行首个有效固定步 `StepFixedTicks(1)` 与 `RenderFrame()` 必须成功；重复 25 轮全生命周期与 20 轮连续 `Restart()`、以及 100 轮 `soak_2d_lifecycle` 重启均满足稳态零单调增长（`ΔBytes == 0`、`ΔGpuLive == 0`）。 |
| 输入 | 1. [tests/soak_2d_lifecycle/verify.py](../../tests/soak_2d_lifecycle/verify.py)：固定种子 `0x20261215534F414B`，S1 `10,000` 固定步、S2 `100` 轮完整重启（每轮 100 步 + 场景切换 + 本地化切换/回滚）、S3 设备重建恢复、S4 `70,000` 帧外部纹理视图代次回绕（越过 `65,535`）。<br>2. 仓外零 STL C++20 探针 `%TEMP%\nova-core-18\probe_core18.cpp`（SHA-256 `82BB0EFC9DC272B5D178EAE53F9751C52D2D495F648B40D84433017541F61C84`，`check_docs.py::cpp_violations` 静态扫描 `0` 违规），固定 60 Hz 步长、`320x180` 离屏目标、含中英文静态文本与数据绑定 HUD RML/RCSS、单调确定性时钟回调 `ProbeClockNs`。 |

---

## 运行与复测

全部构建、缓存、探针源码、可执行文件与原始日志均严格隔离在仓外 `%TEMP%\nova-core-18\`（实际路径 `C:\Users\admin\AppData\Local\Temp\nova-core-18\`），未污染仓库工作树。

| 项目 | 实测记录 |
| --- | --- |
| 身份 | 日期：`2026-12-24`；执行者：`core-18`（Claim owner `7ec40b9c-a2ca-406b-9d93-fde2418fe34c`）；运行号：`CORE18-20261224-f82b667`；宿主：`Microsoft Windows NT 10.0.19045.0`（Windows 10 x64，32 逻辑核）；前次记录：`2026-12-15`（[tests/soak_2d_lifecycle/evidence.md](../../tests/soak_2d_lifecycle/evidence.md)） |
| 构建 | 源码基线：`f82b667d938374c34b20fa7f81fda259df2e9ffa`（`f82b667`，零源码补丁）；工具链：MSVC `19.44.35229.0`（VS 2022 BuildTools `D:\UnityBuildTools2022\VC\Auxiliary\Build\vcvars64.bat`）、Emscripten `emcc 3.1.41-git (71634e036d20209a5d81c2b2171e145b44de1e12)`（`C:\nv41sdk\env.ps1`）、CMake `4.5.1`、Ninja `1.13.2`、Node `v26.13.0`、Python `3.14.6`、RmlUi 6.1 锁定源 `C:/AA/.temp/NovaEngine/deps/rmlui-58c75153`；编译开关：MSVC `/nologo /MD /std:c++20 /O2 /W4 /WX /permissive- /utf-8 /GR- /EHs-c-`（`NOVA_RUNTIME_2D_ENABLE_UI=ON`、`NOVA_RUNTIME_2D_ENABLE_AI_PROBE=ON`）；WASM `-std=c++20 -Wall -Wextra -Werror -fno-rtti -fno-exceptions -ffp-contract=off`（Release `-O2`，UBSan/ASan `-O1 -g -fno-sanitize-recover=all`）；隔离缓存：`%TEMP%\nova-core-18\soak_2d_lifecycle\em_cache` |
| 环境 | 离线本地 Windows 10 x64 开发机（`CPU_CORES=32`），无头 CPU + `NullDevice` + Node.js WASM 实测；不含真实物理 GPU 驱动测量 |
| 执行 | 见下方 4 组实跑记录汇总表，全部命令退出码均为 `0`，`0` 失败、`0` 跳过、`0` 内存泄漏、`0` GPU 残留、`0` Sanitizer 报错 |
| 原始材料 | 1. `%TEMP%\nova-core-18\soak_2d_lifecycle\summary.json`（SHA-256 `C49F5D8EEE0F53DBAE262C4DAE302F80F5747530E66D8FED7D8AC83B270CE19F`）与 `sanitizer_selfcheck.json`（SHA-256 `0DD3E3624032BBA8088A97F55EA518AC9893C644563CA4879C093F92F6ACA627`）。<br>2. `%TEMP%\nova-core-18\msvc_r2d\`（355/355 构建目标，含 `nova_runtime_2d.lib` 与全部核心静态库及 RmlUi 6.1）。<br>3. `%TEMP%\nova-core-18\probe_core18.cpp`（SHA-256 `82BB0EFC9DC272B5D178EAE53F9751C52D2D495F648B40D84433017541F61C84`）、`probe_core18.exe`（SHA-256 `F11BB40C490109875407744AAC17B1CADAB4EB03804E000899EF597065A87222`）、`probe_core18.log`（SHA-256 `B1DF673DFCB3BC37BCB5E65EC172E2858B44DFA34F0DD9E1DF59C3BE38DF4B4D`）。 |

### 实跑命令与观测汇总

| 运行号 | 目标 / 构建档 | 实际命令（仓根执行） | 退出码 | 实测结果与指纹 |
| --- | --- | --- | ---: | --- |
| `RUN-C18-01` | `tests/soak_2d_lifecycle`（Emscripten wasm32 Release / UBSan / ASan+LSan 三档） | `. C:\nv41sdk\env.ps1; python -B tests/soak_2d_lifecycle/verify.py --output "$env:TEMP\nova-core-18\soak_2d_lifecycle"` | `0` | 3 项消毒器活性自检全 `LIVE`（`undefined` defect=`1`/clean=`0`、`address` defect=`1`/clean=`0`、`leak` defect=`1`）；3 档全通：`checks=434,349`、`failures=0`、`leaks=0`、`s2_delta=0B / 0 blocks`、`s4_frames=70,000`、`s4_max_gen=65,535`、`overall_sha256=a5979fe42ad12cf26df5a4eee7430352e271a9e0d3fbc95caa00da5fed08532a`、`cross_target_parity=TRUE`（构建/运行耗时：Rel `24.68s/0.29s`、UBSan `65.46s/0.46s`、ASan `79.52s/5.35s`）；ADR-0012 STL 审计 0 违规、单头独编 PASS、链接图/符号/WASM 导入纯净 |
| `RUN-C18-02` | `nova_runtime_2d` 静态库（MSVC x64 Release，UI=ON，AI_PROBE=ON） | `"D:\UnityBuildTools2022\VC\Auxiliary\Build\vcvars64.bat" >NUL && cmake -S engine/runtime_2d -B "%TEMP%\nova-core-18\msvc_r2d" -G Ninja -DCMAKE_BUILD_TYPE=Release -DNOVA_RUNTIME_2D_ENABLE_UI=ON -DNOVA_RUNTIME_2D_ENABLE_AI_PROBE=ON -DNOVA_BUILD_RUNTIME_2D_TESTS=OFF && cmake --build "%TEMP%\nova-core-18\msvc_r2d" --target nova_runtime_2d --parallel 8` | `0` | 355/355 编译与打包成功（1m46s），产出 `nova_runtime_2d.lib` 及全部依赖核心静态库（含 RmlUi 6.1） |
| `RUN-C18-03` | 仓外零 STL 探针 `probe_core18.cpp`（MSVC x64 Release，链接真实 `Runtime2DApp`） | `vcvars64.bat >NUL && cl /nologo /MD /std:c++20 /O2 /W4 /WX /permissive- /utf-8 /GR- /EHs-c- /DNOVA_RHI_ENABLE_TEST_HOOKS=1 /DNOVA_RUNTIME2D_HAS_UI=1 ... "%TEMP%\nova-core-18\probe_core18.cpp" /Fe:"%TEMP%\nova-core-18\probe_core18.exe" /link <msvc_r2d\*.lib> user32.lib gdi32.lib advapi32.lib` 并运行 `probe_core18.exe` | `0` | `CORE18_PROBE_SUMMARY checks=3637 failures=0`（0 编译警告、0 静态 STL 违规）：Suite 1 `36/36` 阶段失败注入全回滚并恢复；Suite 2 `777` 次单点 OOM 注入（362 + 415）全零泄漏/零 GPU 残留；Suite 3 `25` 轮全重启 + `20` 轮连续 `Restart()` 零增长（`Δ=0 B / Δ=0 GPU`） |
| `RUN-C18-04` | 仓库文档与脚本自动化门禁 | `python -B scripts/check_docs.py` 及 `python -B -m unittest discover -s scripts -p "test_*.py"` | `0` | `check_docs.py`: `OK 211 documents, 7 PRDs, 32 ADRs, 7 specs, 45 requirements, 45 scenarios, 45 tasks, 12 experiments, 461 execution units`；`unittest`: `Ran 122 tests in 25.283s, OK` |

### `RUN-C18-01`（`soak_2d_lifecycle`）三档分套明细

- **S1（10,000 固定步确定性长稳）**：`ticks=10,000`、`spawns=2,526`、`destroys=2,495`、`final_alive=33`、`step_events=334`、`input_edges=21`、`vfx_extracted=8,592`、`vfx_recycles=50`、`tex_reloads=10`、`peak_bytes=1,371,960 B`，三档 `sha256=fc2fa8bc7aa7fef03846a18be3eebacd6c3e08655aa3424e51ff06d1ebd937a5` 一致。
- **S2（100 轮完整重启零增长）**：`rounds=100`、`total_ticks=10,100`、`scene_switches=100`、`locale_switches=200`、`locale_rollbacks=100`；R10/R20/…/R100 采样全部稳定在 `live_bytes=1,301,232 B`、`live_blocks=140`（分域：`scene=51,552`、`asset=21,744`、`vfx=16,800`、`loc=29,464`、`input=979,864`、`rhi=201,808`），`delta_steady_bytes=0`、`delta_steady_blocks=0`、`monotonic_growth_rounds=0`、`max_post_teardown_bytes=0`、`tracker_leaks=0`、`exit_live_bytes=0`，三档 `sha256=92d38da23e4ca278217349ea9e7c5d0988c34b0f47a1a31df5262bfd0188dc58` 一致。
- **S3（设备丢失重建与旧票据隔离）**：`device_rebuilds=2`、`stale_gpu_rejected=1`、`rebuild_parity=1`、`peak_bytes=779,792 B`、`exit_live_bytes=0`，三档 `sha256=a537e9a4cb196bb57f63b27e8c8b176718ea165eac4612622e08e52d15836c1b` 一致。
- **S4（70,000 帧外部纹理视图代次回绕与状态跟踪器）**：`frames=70,000`、`steady_rebuilds=0`、`explicit_invalidations=7`、`max_gen=65,535`、`rollover_cycle=65,536`、`stale_rejected=30/30`、`stale_false_hits=0`、`cross_epoch_rejected=1`、`tracker_leaks=0`、`exit_live_bytes=0`，三档 `sha256=48438925eb16140e7fb66a39033337fff5ffc465fe382f3d4232921c77845288` 一致。

### `RUN-C18-03`（`probe_core18.cpp` 真实 `Runtime2DApp`）实测明细

1. **Suite 1 — 36 项逐阶段初始化失败注入（全部回滚至零基线并验证恢复首步）**：
   - **Stage 0a（工作线程策略前检，0 分配）**：`workerThreadCount=9`（`InvalidArgument`，0 分配）、`InitializeWithWorkers` 传入 `policy=-2`、`visibilityChunkSize=0`、`transformChunkSize=0`（均 `InvalidArgument`）。
   - **Stage 0b（配置与身份校验）**：无效 `AllocatorContext`、`device=nullptr`、`width=0`、`height=0`、非法 `gameId="../bad id!"`、`requireExplicitSessionIdentity=true` 且空 `buildId`/零 `sessionId`（均 `InvalidArgument`）。
   - **Stage 0c（驱动收敛契约）**：`RuntimeMode::RetiredStatic`（`IncompatibleContent`）、`SimulationMode::Unspecified`（`InvalidArgument`）、`SimulationMode::DefaultSandbox`（`IncompatibleContent`）、`CustomSimulation` 空指针与 `ScriptDriven` 缺脚本宿主（`MissingDependency`）、`ScriptDriven` 同时传入 `simulation` 冲突（`InvalidArgument`）。
   - **Stage 2（渲染器/纹理中途失败，已分配 Stage 1+2 资源后回滚）**：损坏 `shaderManifestV2` JSON、损坏 `initialProjectTextures` PNG 字节、截断 `externalSpritePngBytes` —— 全部触发完整回滚，`gpu.Stats().liveResources=0`、`appHeap=0 B`。
   - **Stage 3（输入映射初始化失败）**：`RuntimeInputMappingPolicy::ExplicitRequired` 且 `customActions` 为空 —— 回滚 Renderer/Graphics/Batcher/WorldManager 至零。
   - **Stage 4（本地化与回退图失败）**：未注册 `initialLocale="ja-JP"`（`NotFound`）、重复键 CSV、循环 `localeFallbacks`（`en-US <-> zh-Hans`）—— 全部回滚至零。
   - **Stage 6（UI/主题/字体/回调失败）**：非法扩展名 `ui/theme.txt`、路径穿越 `../escape.rcss`、非法 UTF-8 主题 `ui/bad_theme.rcss`、`configureHud` 返回 `InvalidArgument`（回调恰好 `1` 次）、`prepareHudLocale` 返回 `InvalidEncoding`（回调恰好 `1` 次）；注入始终失败的自定义 `FailingGlyphRasterizer` 时，在含静态中英文 HUD 文本的初始化阶段精确失败（`init=Err code=8, queryCalls=3, rasterCalls=18`）并完整回滚至零；注入 `DesktopGlyphRasterizer(fontMissing=true)` 时按降级路径 `init=Ok` 并完成步进/渲染与零泄漏关停。
   - **Stage 7（脚本加载失败）**：`ProbeScriptHost::LoadSource` 返回 `InvalidArgument`（`loadCalls=+1`、`resetWorldCalls=+0`），回滚 UI/VFX/Renderer/WorldManager 至零。
   - **Stage 8（内核与工作线程已启动后的 `PackageMount` 失败与取消）**：`InitializeWithPackage` 在 `EngineApp::Initialize()` 启动 2 条工作线程后，`mount` 回调返回 `InvalidArgument` 以及在回调内调用 `app.Shutdown()`（返回 `InvalidState`），均干净停止并汇合工作线程（`WorkerThreadCount()==0`）、释放全部 GPU 与堆资源，`OnReset` 零调用。
   - **Stage 9（最晚阶段 `LoadLevel`/`OnReset`/`ResetWorld` 失败）**：在 `enableUi=true` + `workers=2` 全部就绪后注入 `ProbeSimulation::OnReset` 与 `ProbeScriptHost::ResetWorld` 返回 `InternalError`，回调恰好 `1` 次，全部子系统与工作线程严格回滚至基线。
   - **运行中重入保护**：活动会话执行 2 步后，传入非法 `workerThreadCount=99` 在 `Shutdown()` 前拒绝并保持原会话与 `CommittedStepCount()` 完好且可继续推进；传入非法 `gameId=""` 在 `Shutdown()` 后拒绝并零泄漏退出；随后完整恢复 `Initialize -> StepFixedTicks(1) -> RenderFrame -> Shutdown` 成功。
2. **Suite 2 — 777 点单点 OOM 穷举注入**：
   - `HEADLESS_0W`（`enableUi=false, workers=0`）：共测 `362` 个初始化分配点，`356` 点返回 `Err` 严格回滚，`6` 点（`k=309..314`，含 32 B / 2,544 B 可选路径）非致命降级返回 `Ok` 且全部 `6/6` 通过 `StepFixedTicks(1) + RenderFrame() + Shutdown()`；全 362 点 `leaks=0`、`gpu_live=0`。
   - `UI_2W`（`enableUi=true, workers=2`）：共测 `415` 个初始化分配点，`394` 点返回 `Err` 严格回滚，`21` 点（`k=257` 536 B、 `k=339..354`、`k=412..415`）非致命降级返回 `Ok` 且全部 `21/21` 通过 `StepFixedTicks(1) + RenderFrame() + Shutdown()`；全 415 点 `leaks=0`、`gpu_live=0`。
   - 两档结束后均通过无故障恢复验证（`Initialize -> StepFixedTicks(1) -> RenderFrame -> Shutdown`），`devHeap` 严格回到设备创建基线。
3. **Suite 3 — 25 轮全生命周期重启 + 20 轮连续 `Restart()` 长稳**：
   - 25 轮循环交替组合工作线程策略 `{0, 2, 4, Auto(-1)}`（在 32 核主机上分别解析为 `0, 2, 4, 8` 线程）、`CustomSimulation`/`ScriptDriven` 与 `enableUi=true/false`；每轮校验 `WorkerThreadCount()` 与 `QueryJobDiagnostics().activeWorkerCount` 精确匹配、首步 `StepFixedTicks(1)` + `RenderFrame()` 成功、附加 `ProbeHapticsSink` 触发震动并提交在途异步读后执行 `Restart()`，验证 `WorldKey` 变更、迟到异步读完成回调零投递、重启后首步 `StepFixedTicks(1)` + `RenderFrame()` 成功、`Shutdown()` 将触觉马达清零且全部指标归零。同档（`UI + 2W + CustomSim`）首尾稳态内存 `7,048,761 B → 7,048,761 B`、GPU `liveResources` `61 → 61`（零增长）。
   - 单会话 20 轮连续 `Restart()`（`UI + 2W`）：`R5` 至 `R20` 稳态内存 `7,051,369 B → 7,051,369 B`、GPU `liveResources` `61 → 61`、`workers=2` 稳定无漂移，`Shutdown()` 后 `appHeap=0 B`、`gpu_live=0`、`devHeap delta=0 B`、`workers=0`。

### 文档与脚本门禁

- `python -B scripts/check_docs.py`：退出码 `0`（`OK 211 documents, 7 PRDs, 32 ADRs, 7 specs, 45 requirements, 45 scenarios, 45 tasks, 12 experiments, 461 execution units`）。
- `python -B -m unittest discover -s scripts -p "test_*.py"`：退出码 `0`（`Ran 122 tests in 25.283s, OK`）。

---

## 分项判定与独立复核

按[十五项检查](../../docs/engineering/DEFINITION_OF_DONE.md)逐项记录。仅对本轮实测直接覆盖的条目记 `通过`，未覆盖或待复核条目诚实保留 `未测` 或附依据的 `N/A`（最终由独立复核人确认）。

| 检查号与目标 | 预期或断言引用 | 运行号、实测与原始材料 | 判定 | 缺口、负责人、复测条件 |
| --- | --- | --- | --- | --- |
| 01 功能 | `CORE-18` 正常启动、首个有效固定步、关停、`Restart()` 与再次启动（`PRD-002`/`PRD-004`） | `RUN-C18-01`（S1 10,000 步 + S2 100 轮重启）、`RUN-C18-03`（Suite 3 25 轮全周期 + 20 轮 `Restart()`，每轮验证首步 `StepFixedTicks(1)` 与 `RenderFrame()`），0 失败 | 通过 | 无 |
| 02 边界 | `workerThreadCount` 边界（`-2, -1, 0, 2, 4, 8, 9`）、分块为 0、零宽高、空/非法 `gameId`、驱动收敛互斥与 65,535 视图代次回绕 | `RUN-C18-01`（S4 `70,000` 帧 `max_gen=65,535` 越界回绕 0 误命中）、`RUN-C18-03`（Suite 1 Stage 0a/0b/0c 与 Stage 6 路径/UTF-8 边界） | 通过 | 无 |
| 03 错误 | Stage 0–9 各类非法输入、依赖失败（着色器/PNG/输入/本地化/主题/字体光栅器/脚本/挂载/重置）与 777 点 OOM 返回明确错误码、零崩溃且零多余副作用 | `RUN-C18-03`（Suite 1 36 项阶段失败 + Suite 2 777 点 OOM；`FailingGlyphRasterizer` 返回 `code=8`，各回调调用次数与预期逐项精确匹配） | 通过 | 见下方「设计观察」：27/777 处 OOM 为非致命可选路径降级（步进/渲染/退出均正常且零泄漏），未发现错误吞没导致的崩溃或泄漏 |
| 04 恢复 | 每次初始化失败回滚、777 点 OOM 回滚、设备丢失重建及 `Shutdown()` 后，解除故障立即重新启动并执行首个有效固定步成功 | `RUN-C18-01`（S3 设备丢失 2 次重建 `rebuild_parity=1`）、`RUN-C18-03`（Suite 1/2 故障后全部恢复首步 + 渲染通过，Suite 3 `Restart()` 拦截迟到异步读并完成首步） | 通过 | 无 |
| 05 生命周期 | 创建、运行、`Restart()`、销毁、重建与跨代回调隔离；工作线程完整汇合；触觉马达清零；GPU `liveResources` 归零 | `RUN-C18-01`（S2 100 轮重启 6 域归零）、`RUN-C18-03`（25 轮全周期 + 20 轮 `Restart()`，`WorkerThreadCount()==0`、`liveResources==0`、迟到异步读零投递、退出时马达 `{0,0}`） | 通过 | 无 |
| 06 内存 | 6 域稳态零单调增长、777 点 OOM 零泄漏、退出 `ActiveCount/ActiveBytes/InvalidFree/CrossFree == 0`、WASM ASan/UBSan/LSan 活性自检 `LIVE` 且 0 报错 | `RUN-C18-01`（WASM Rel/UBSan/ASan+LSan 3 档 `leaks=0`、`s2_delta=0B`）、`RUN-C18-03`（MSVC 777 点 OOM 与 25+20 轮重启 `appHeap=0 B`、`devHeap delta=0 B`、`Δsteady=0 B`） | 通过 | Windows 原生 MSVC `/fsanitize=address` 未在本轮启用（以 Emscripten 实活 ASan+UBSan+LSan 覆盖 12 核心库并在 MSVC 以 `HeapAllocator` 严格核对块/字节/非法与跨域释放）；如需原生 ASan 可另行复测 |
| 07 并发 | 多核工作线程池（`0, 2, 4, Auto→8`）在初始化启动、运行中 `RunWorkerJobPass`、`PackageMount`/晚阶段失败回滚及 25 轮反复启停下无死锁、无线程滞留 | `RUN-C18-03`（32 核主机实测 `workers=0/2/4/8` 反复启停 25 轮及 Stage 8/9 已启线程后的失败回滚，全部安全汇合 `WorkerThreadCount()==0`） | 通过 | 多线程确定性归并与乱序完成专项归 `CORE-16` |
| 08 性能 | 长稳内存趋势与运行耗时记录（无新增预算放宽） | `RUN-C18-01`（WASM Rel 10,000 步 + 100 轮重启 + 70,000 帧总耗时 `0.29s`，S2 稳态斜率 `0 B/round`）、`RUN-C18-03`（25 轮 + 20 轮 `Restart()` 稳态斜率 `0 B/cycle`） | N/A | 依据：CORE-18 验收初始化失败回滚与重复重启零增长正确性，帧耗时与稳态分配预算归 `CORE-20` 与性能门禁；待独立复核人确认 N/A |
| 09 跨端 | 同源核心库跨构建档逐位一致 + Native MSVC 与 WASM 双端实跑 | `RUN-C18-01`（WASM Release / UBSan / ASan 三档 `overall_sha256` 逐位一致）、`RUN-C18-03`（Windows x64 MSVC Release 真实 `Runtime2DApp` 全通） | 通过 | Android/iOS 真机端与桌面/移动浏览器 GPU 宿主归四端发布批次，不外推 |
| 10 正式集成 | 直接从正式消费者 `Runtime2DApp` 公开入口验证初始化/重启/关停全链路 | `RUN-C18-03` 直接消费 `nova_runtime_2d` 正式公开接口 `Runtime2DApp::Initialize/InitializeWithWorkers/InitializeWithPackage/StepFixedTicks/RenderFrame/Restart/Shutdown`（含真实 RmlUi 6.1 与多核 `JobSystem`） | 通过 | 正式游戏导出包与真实窗口/GPU 宿主（D3D12/WebGL2）的冷启重启联测由 `CORE-40`/`CORE-50` 与宿主验收补齐 |
| 11 真实制品 | 源码基线、工具链、编译开关、制品哈希与零 STL/导入隔离可追溯 | 基线 `f82b667`；`RUN-C18-01` 核验 3 档 `compile_commands.json`、`.map`、`llvm-nm` 零 STL 与 WASM 导入纯净；`RUN-C18-03` 记录探针源码/二进制/日志 SHA-256 及 `cpp_violations=0` | 通过 | 无 |
| 12 可观测性 | 运行号绑定全部日志、JSON 摘要、SHA-256、阶段注入明细与 OOM 索引清单 | 已完整记录 `RUN-C18-01..04` 命令、退出码、SHA-256、每阶段与 OOM 点统计 | 通过 | 无 |
| 13 自动化回归 | 仓库文档检查、脚本单测、`soak_2d_lifecycle` 及仓外探针全绿 | `RUN-C18-01`、`RUN-C18-03`、`RUN-C18-04` 全部退出码 `0` | 通过 | 探针 `probe_core18.cpp` 当前留存仓外；待遗留 `high20-lead` 释放 `tests/soak_2d_lifecycle/` 或 `engine/runtime_2d/tests/` 认领后可按需并入仓内回归 |
| 14 兼容 | 零公共头/ABI/依赖方向变更，仅新增独立证据文档 | `git diff HEAD` 零源码改动；`Runtime2DApp` 既有公开契约与 `soak_2d_lifecycle` 契约均无破坏 | 通过 | 无 |
| 15 独立复核 | 由实现者以外的复核人核对差异、原始证据、N/A 依据并复跑关键用例 | 待 `@rev-r2-core` 独立复核 | 未测 | 负责人：`@rev-r2-core`；复测条件：在 `core-18` worktree 核对 `f82b667` 父提交、干净工作树、写集仅含 `reports/core/CORE-18.md`，并复核 `tests/soak_2d_lifecycle/verify.py` 与仓外 `probe_core18.cpp` 实跑结果 |

---

## 源码核查与非阻塞设计观察

1. **只读核查与零源码修改依据**：核查 [engine/runtime_2d/runtime_app.cpp](../../engine/runtime_2d/runtime_app.cpp) 的 `InitializeInternal`（L1740–L2532）与 `Shutdown`（L2559–L2737）及 [engine/runtime_2d/runtime_app_sim.cpp](../../engine/runtime_2d/runtime_app_sim.cpp) 的 `Restart`/`LoadLevelTransactional`：所有阶段失败后统一走 `Shutdown()` 逆序拆解（含 `kernel->Shutdown()` 汇合工作线程、`DisableDevObservationImpl()`、`asyncQueue.BeginShutdown()`、`uiWindowStack/uiSystem.Shutdown()`、`vfxSystem.Shutdown()`、`worldManager->Stop()`、`renderer.Shutdown()`、`device->WaitIdle()/CollectGarbage()`、`DestroyWave12AuxState()`（先向硬件槽发送 `{0,0}` 再解绑）、`memSession.DrainRetained/BeginFinalTeardown` 以及 `Runtime2DAppImpl` 自身析构释放）。实测 36 项阶段注入与 777 点 OOM 均未暴露内存泄漏、GPU 残留、工作线程滞留或状态污染，因此零源码修改即可满足 CORE-18 验收判据。
2. **三项非阻塞设计观察（诚实留档，不构成 CORE-18 失败）**：
   - **27/777 处 OOM 非致命降级点**：在 `HEADLESS_0W`（`k=309..314`，6/362）与 `UI_2W`（`k=257, 339..354, 412..415`，21/415）中，少量可选/可降级初始化分配（如 `SeedWave12InitialDisplayMetrics`、默认桌面光栅器可选分配、可选日志/缓存分配）在返回 `nullptr` 时由上层容错降级并继续返回 `Initialize() == Ok`；实测全部 27 例在随后的 `StepFixedTicks(1)`、`RenderFrame()` 与 `Shutdown()` 中均零崩溃、零错误、零泄漏。若后续希望连可选子分配也在启动期 fail-closed，可在 `high20-lead` 释放 `runtime_app.cpp` 后单独评估收紧。
   - **字体缺失光栅器与失败光栅器的契约区分**：自定义 `FailingGlyphRasterizer`（`RasterizeGlyph` 返回 `false` 且 `hostFailed=true`）在含静态 HUD 文本的 `Initialize` 阶段即返回 `ErrorCode::InternalError`（`code=8`）并完整回滚；而 `DesktopGlyphRasterizer::SetFontMissing(true)` 属于内置测试夹具的缺字降级路径，允许初始化与渲染继续并在 `Shutdown()` 零泄漏回收。
   - **`CommittedStepCount()` 与 `Snapshot().simTick` 的重启语义**：`Runtime2DApp::Restart()` 重置世界并使 `Snapshot().simTick == 0`、`ActiveWorldKey()` 递增，而 `CommittedStepCount()` 按会话单调累积不归零（仅在 `Shutdown()` + `Initialize()` 新建会话时归零），与 [runtime_app_sim.cpp](../../engine/runtime_2d/runtime_app_sim.cpp) 既有实现一致。
