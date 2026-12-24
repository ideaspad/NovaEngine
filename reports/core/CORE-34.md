# CORE-34 任务证据记录：Shader 与管线缓存实测验证

按 [核心验收矩阵 CORE-34](../../docs/engineering/CORE_ACCEPTANCE.md#core-34)、[C08 设备缓存身份与预热事务](../../specs/c08-cache-identity.md) 与 [证据模板](../../docs/templates/EVIDENCE.md) 归集本轮实跑、反例、延迟对照、遥测与离线检查边界。首轮验收交付纯证据记录；Round 5（基线 `670cb16`）在独占写集 `engine/rendering/rhi/binding/{pipeline.cpp,pipeline_cache.{hpp,cpp}}` 与 `engine/rendering/rhi/tests/test_binding.cpp` 内补齐 **G-03** 独立 `PipelineLayoutHandle` 互换失效单测与 RHI `PipelineCache` 边界加固（零修改 `engine/rendering/shader/`、`tests/wire05_shader_prewarm/`，严格保留 legacy 2026-12-21 `Review` 锁 `high20-lead: C08-1220-renderer, C08-1221-cache`）。

---

## 任务与预登记

| 项目 | 填写一次，变更时保留旧版本 |
| --- | --- |
| 归属 | [25 领域交付总表](../../docs/engineering/PRODUCTION_READINESS.md) 领域 `08 Shader`（当前 `L3`）；主责 `CORE-34` / `C08-01`（`TASK-009-08`）；关联 `WIRE-05`、`EXPORT-08`、`C22-04`、`C25-01`；需求 `PRD-004`、`PRD-005`；规格 [c08-cache-identity.md](../../specs/c08-cache-identity.md)、[core-work.md](../../specs/core-work.md)；前次记录 [tests/wire05_shader_prewarm/evidence.md](../../tests/wire05_shader_prewarm/evidence.md)、[tests/shader_runtime/evidence.md](../../tests/shader_runtime/evidence.md) |
| 验收范围 | 交付物：`reports/core/CORE-34.md`（纯验收实测与源码核查，零源码变更）。正式消费者：`Runtime2DApp` / `Renderer2D`（`engine/runtime_2d/renderer_2d.cpp`、`engine/runtime_2d/renderer_shader_v2.inc`）、`ShaderLibrary`（`engine/rendering/shader/shader_runtime.cpp`）、`PipelineCache`（`engine/rendering/core/pipeline_cache.cpp`）及离线打包与检验工具 `tools/project_builder/nova_build.py shader-inspect`。目标等级：维持模块与桌面硬件工程复核（不自行晋级 `L4`）。适用目标：Windows x64 D3D12 硬件、Desktop Chrome WebGL2（Emscripten wasm32）、Emscripten wasm32 Release/ASan+LSan/UBSan、MSVC x64 NullDevice。排除/未测范围：Android（GLES3/Vulkan）、iOS（Metal）、移动浏览器真机与 30 分钟长稳 |
| 预期 | 1. 同变体重复加载命中缓存且零冷编译（`newModules=0`, `newPipelines=0`, `coldRuntimeCompiles=0`, `HasRuntimeHitch()=false`）。<br>2. 设备身份（vendor/device/driver/buildId/epoch）或管线布局/混合状态变更时强制缓存失效并重建（旧句柄销毁、新句柄不同、零泄漏）。<br>3. 损坏/截断/缺必需变体缓存严格拒载（fail-closed，保留既有活动集合或零发布），修复/补包后干净重建并绘制 0 像素差。<br>4. 记录冷/暖首帧与 PSO 创建实测耗时及 `PipelineCacheTelemetry` 计数；明确区分**运行时绑定验证**与**离线 `shader-inspect` CLI 检查**，互不替代。<br>5. 预算与统计方法：WebGL2 3 轮冷暖中位数（`warmMedianFirstFrameUs < coldMedianFirstFrameUs` 且 `warmPrepUs < coldPrepUs`，像素差 `maxChannel=0, pixels=0`）；D3D12 51 代最近秩分位数（`p50/p95/p99`），0 驱动校验错误，0 堆与 RHI 泄漏 |
| 输入 | 基线修订 `bc8b5aff6146ce979e1d876dfb49daa336a5bbb1`（`bc8b5af`），工作区干净。所有构建、缓存与输出隔离于 `%TEMP%\nova-core-34\`：<br>- `wire05`：Slang 2026.24 实时离线编译 8 份 WebGL2 GLSL ES 3.00 变体（`shaders_webgl2_full.nvsh` `6,369 B`，SHA-256 `9e80dc3a78ddd841...`，头校验和 `d07a2eba7b209714...`）与 3 份清单（正常/错驱动/错构建）。<br>- `project_shader_recovery`：外部脚手架工程 `core34-d3d12`（`starter-2d` + 64×64 白图 `sprite_white.png`）经正式 `export.py` 注入 `project.c08_green`/`project.c08_red` 两套自定义 Slang 材质，导出 `release-2d-windows-static` DXIL 包（`shaders.nvsh` `43,304 B`，SHA-256 `bc154ce950540e90...`；`pso_prewarm.json` SHA-256 `0913801dea27ae2a...`；`buildId=nova-60f759eb349e047b`）。<br>- `shader_runtime`：Slang 2026.24 实时离线编译 9 份产物（Vulkan 8 变体 `11,640 B`、WebGL2 8 变体 `6,889 B`、Multi 17 变体 `19,344 B` + G06 样本）。<br>- `shader-inspect` CLI：上述真实 WebGL2/D3D12 `.nvsh` 文件 + 末字节翻转损坏样本 `corrupt_test.nvsh`（SHA-256 `37772ec1d93ccf85...`） |

---

## 运行与复测

### 轮次 1 — `WIRE-05` Desktop Chrome 159 WebGL2（真实 GPU 硬件）

| 项目 | 记录 |
| --- | --- |
| 身份 | 2026-12-24；运行号 `wire05/run-knr2t904`；执行者 `core-34`（Claim owner `7ec40b9c-a2ca-406b-9d93-fde2418fe34c`）；设备：Windows 10 x64 + RTX 3060 Ti；关联前次 [tests/wire05_shader_prewarm/evidence.md](../../tests/wire05_shader_prewarm/evidence.md) |
| 构建 | 源码修订 `bc8b5af`（0 本地补丁）；Emscripten `3.1.41-git (71634e03)`、CMake `4.5.1`、Ninja `1.13.2`、Slang `2026.24`、SPIRV-Tools `v2026.4-0-gef96ed76`、SPIRV-Cross `vulkan-sdk-1.4.363.0`、glslangValidator `11:16.6.0`、Python `3.14.6`、Pillow `13.0.0`；隔离目录 `%TEMP%\nova-core-34\wire05`；产物 `wire05_shader_prewarm.wasm`（`477,000 B`，SHA-256 `3811669a3122e4a3...`；`gpu.map` SHA-256 `c8afc656b28c9dec...`）；ADR-0012 零 STL / `-H` 头文件 / `llvm-nm -C` / 链接图审计全通过 |
| 环境 | Windows 10 `10.0.19045` x64；NVIDIA GeForce RTX 3060 Ti，驱动 `560.94`（`32.0.15.6094`）；Headless Chrome `159.0.8154.113`，WebGL 2.0（OpenGL ES 3.0 Chromium），`ANGLE (NVIDIA, NVIDIA GeForce RTX 3060 Ti (0x000024C9) Direct3D11 vs_5_0 ps_5_0, D3D11)`；离线本地 HTTP（独立 `--user-data-dir`）；桌面独占运行，不外推至移动浏览器 |
| 执行 | 命令：`python -B tests/wire05_shader_prewarm/verify.py --output $env:TEMP\nova-core-34\wire05`；退出码 `0`（耗时 36 s）。离线 EXPORT-08 缺必需变体门禁阻断 PASS；3 轮冷暖配对实测 PASS；WebGL2 不可靠身份拒命中 PASS；`stale_driver`/`stale_build` 缓存作废重建 PASS；5 项内容篡改与 2 项混合碰撞拒载 PASS；缺必需变体严格拒载 + 同会话补丁包单次重试 PASS；5 幅 256×256 RGBA8 回读全量 0 通道差 / 0 像素差；`compileCalls=72, linkCalls=45, drawCalls=65, glErrors=0, live=0, pending=0, leaks=0` |
| 原始材料 | `%TEMP%\nova-core-34\wire05\run-knr2t904\{report.json,offline_packages.json,browser.json,commands.json,gl-{cold,warm,rebuilt_driver,rebuilt_build,retry}.png}`；两会话 `gl_diag`：`cold`（`epoch=1, gen=1, glErrors=0`）与 `warm_neg`（`epoch=2, gen=1, glErrors=0`） |

### 轮次 2 — `project_shader_recovery` MSVC x64 诊断单测与 Null 事务回归

| 项目 | 记录 |
| --- | --- |
| 身份 | 2026-12-24；运行号 `core34-msvc-null-01`；执行者 `core-34`；目标：MSVC x64 Release（`c08_shader_diag_tests.exe` + `c08_project_shader.exe --transactions`） |
| 构建 | 源码修订 `bc8b5af`；MSVC `19.44.35229.0`（VS 2022 Build Tools `v17.14.44` x64）、CMake `4.5.1`、Ninja `1.13.2`；构建目录 `%TEMP%\nova-core-34\project_shader_recovery\build`；`-DCMAKE_BUILD_TYPE=Release`、`/W4 /WX`、禁异常/RTTI；产物：<br>- `c08_shader_diag_tests.exe` SHA-256 `3987a5172ce402061cff8a7968a1097ff1522d7592f86a92cf8df0dfd5e40063`<br>- `c08_project_shader.exe` SHA-256 `2b9c1fd84f13c01d1d5a2e330a14c04b10a56b79f63522c324866dbdc44a6b18` |
| 环境 | Windows 10 x64；NullDevice / `EpochControlDevice` / `CacheEpochDevice`（无 GPU 依赖，用于确定性状态机、OOM、代次与遥测断言） |
| 执行 | 命令：`c08_shader_diag_tests.exe`（退出码 `0`）与 `c08_project_shader.exe --transactions`（退出码 `0`）。前者通过 NVSH v1/v2 `InspectShaderPackageSummary` 有效/全前缀截断/篡改负例及 `PipelineCacheTelemetry` 10 段状态断言（0 堆泄漏）；后者通过 `CheckEpochIdentity`（Epoch 1..5 兼容序列 `1/0/0/0/1`、重置序列 `0/1/1/1/0`）、`Runtime2DApp` 缓存身份/损坏包/重复键/OOM 回滚/绘制命中/设备重绑及 C10 项目纹理 64 槽替换事务（0 堆泄漏、0 残留 RHI 资源） |
| 原始材料 | `%TEMP%\nova-core-34\project_shader_recovery\build\{c08_shader_diag_tests.exe,c08_project_shader.exe}`；stdout 关键行：`PASS W11 C08 shader package inspector (NVSH v1/v2 valid + fail-closed) & pipeline cache hitch telemetry (0 leaks)`、`PASS C08 Null cache identity, corrupt bundle, late duplicate and OOM rollback, draw and device rebind`、`PASS C10 project texture transaction, 64 replacements, duplicate, OOM, upload refusal, rebind and release` |

### 轮次 3 — `project_shader_recovery` Windows D3D12 硬件实测（51 代 PSO + 身份失效 + 图集读回）

| 项目 | 记录 |
| --- | --- |
| 身份 | 2026-12-24；运行号 `core34-d3d12-hw-01`；执行者 `core-34`；设备：Windows 10 x64 + NVIDIA GeForce RTX 3060 Ti D3D12 |
| 构建 | 同轮次 2 `c08_project_shader.exe`（SHA-256 `2b9c1fd84f13c01d...`）；导出工程 `core34-d3d12`（`export.py` 3.15 s，正式 `run_export_pipeline` `release-2d-windows-static`），DXIL 包 `shaders.nvsh`（`43,304 B`，SHA-256 `bc154ce950540e90...`），清单 `pso_prewarm.json`（SHA-256 `0913801dea27ae2a...`），`inputs.json`（SHA-256 `24e1f23857bbcb9e...`） |
| 环境 | Windows 10 `10.0.19045-SP0`；D3D12 硬件适配器 `vendorId=4318 (0x10DE)`, `deviceId=9417 (0x24C9)`, `NVIDIA GeForce RTX 3060 Ti`, 驱动 `32.0.15.6094`；QPC 计时均值 `9.317 ns`；程序主动触发 `OnDeviceLost` 与设备重建（未模拟物理 `DEVICE_REMOVED`，未清空驱动磁盘缓存，无 UI） |
| 执行 | 1. `python -B -X utf8 tests/project_shader_recovery/measure.py ... --generations 51`：退出码 `0`。51 代 + 1 对照代 = 105 次 640×384 RGBA8 硬件读回全部通过（红/绿材质槽交换精确命中，0 D3D12 错误，每代退出 `live=0, pending=0`，0 堆泄漏）；对照代确认重复精确描述符命中 2/2 且截断包拒载保留旧管线可继续绘制。<br>2. `python -B -X utf8 tests/project_shader_recovery/cache_identity.py ...`：退出码 `0`。在真实适配器 `(4318, 9417, '32.0.15.6094')` 上验证 `unbound`/`same_adapter`/`stale_driver`/`other_device`/`other_vendor` 五组清单判定。<br>3. `c08_project_shader.exe ... --atlas-null` 与 `--atlas`：退出码均为 `0`，9/9 图集切片/越界拒载/交换/线性放大/显式 UV/改尺寸拒载/同尺寸替换/无表整图/卸载重用全部通过 |
| 原始材料 | `%TEMP%\nova-core-34\d3d12_run\{device.json,device.log,cache_identity\*.{json,log},atlas\*,export\inputs.json}` |

### 轮次 4 — `tests/shader_runtime` Emscripten WASM32 三档消毒回归（Release / ASan+LSan / UBSan）

| 项目 | 记录 |
| --- | --- |
| 身份 | 2026-12-24；运行号 `core34-wasm-san-01`；执行者 `core-34`；目标：Emscripten wasm32 + Node `v26.13.0` |
| 构建 | 源码修订 `bc8b5af`；Emscripten `3.1.41-git`、CMake `4.5.1`、Ninja `1.13.2`、Slang `2026.24`；隔离目录 `%TEMP%\nova-core-34\shader_runtime`；3 档并行产物（Release / `-fsanitize=address`+LSan / `-fsanitize=undefined`），消毒器活性自检 3/3 `LIVE`（ASan `heap-buffer-overflow`、LSan `memory leaks`、UBSan `signed integer overflow` 负例均非零退出）；ADR-0012 静态扫描 24 份自有 C++/H 零违规；链接图与 `llvm-nm` 纯度全通过 |
| 环境 | Windows 10 x64 + Node `v26.13.0` + Emscripten wasm32（NullDevice 运行时回归与离线 Slang 产物消费） |
| 执行 | 命令：`python -B tests/shader_runtime/verify.py --output $env:TEMP\nova-core-34\shader_runtime`；退出码 `0`（耗时 1m 47s）。三档全部 `9,835` checks / `0` failures / `0` leaks，字节级一致摘要 `digest=948fdd1be12da12c`（`stdout_sha256=73aa52c634993847...`）；内嵌仓库门禁 `check_docs`（211 文档）与 `scripts unittest`（122/122）全通过 |
| 原始材料 | `%TEMP%\nova-core-34\shader_runtime\summary.json`（含 S1–S8 分项统计与 3 档完整日志） |

### 轮次 5 — 离线 `nova_build.py shader-inspect` CLI 静态检查（明确独立于运行时绑定）

| 项目 | 记录 |
| --- | --- |
| 身份 | 2026-12-24；运行号 `core34-cli-inspect-01`；执行者 `core-34`；工具：`tools/project_builder/nova_build.py shader-inspect` |
| 构建 | 源码修订 `bc8b5af`；Python `3.14.6`（纯标准库，无外部依赖） |
| 环境 | Windows 10 x64 离线 CLI，不启动 RHI 设备、不调用图形驱动 |
| 执行 | 1. 检视真实 WebGL2 包 `shaders_webgl2_full.nvsh`（`6,369 B`）：退出码 `0`，`ok=true, integrityStatus="ok", bundleBackend="WebGL2", formatVersion=1, variantCount=8, stageMask=["VS","PS"], payloadFormats=["GlslEs300"], uniformBlockCount=3, samplerBindingCount=5, totalBindingCount=8`。<br>2. 检视真实 Windows D3D12 包 `shaders.nvsh`（`43,304 B`）：退出码 `0`，`ok=true, integrityStatus="ok", bundleBackend="D3D12", formatVersion=1, variantCount=8, stageMask=["VS","PS"], payloadFormats=["Dxil"], uniformBlockCount=4, samplerBindingCount=13, totalBindingCount=17`。<br>3. 检视末字节位翻转损坏包 `corrupt_test.nvsh`：退出码 `1`，`ok=false, integrityStatus="corrupt_table", cppIntegrityStatus="ChecksumMismatch"`，全部未可信阶段/绑定/入口汇总字段清零（fail-closed）。<br>4. 回归单测 `python -B -m unittest tools.project_builder.test_dx_workflow.ShaderInspectCliTests -v`：4/4 PASS（1.934 s），覆盖 NVSH v1（SPIR-V/DXIL/GLSL/Auto）、NVSH v2（Metal MTLB）及截断/损坏拒载 |
| 原始材料 | CLI JSON 输出已留证于本次运行日志；单测源码 [tools/project_builder/test_dx_workflow.py](../../tools/project_builder/test_dx_workflow.py) |

### 轮次 6 — Round 5 G-03 `PipelineLayoutHandle`-Swap 失效与 RHI `PipelineCache` 边界加固（MSVC x64 + Emscripten WASM32）

| 项目 | 记录 |
| --- | --- |
| 身份 | 2026-12-24；运行号 `core34-r5-rhi-pipecache-01`；执行者 `r5-core34-pipe`（Claim owner `7ec40b9c-a2ca-406b-9d93-fde2418fe34c`）；基线修订 `670cb16` |
| 构建 | 独占写集变更：`engine/rendering/rhi/binding/pipeline.cpp`、`engine/rendering/rhi/binding/pipeline_cache.hpp`、`engine/rendering/rhi/binding/pipeline_cache.cpp`、`engine/rendering/rhi/tests/test_binding.cpp`（严格 ADR-0012 零 STL）；隔离目录 `%TEMP%\nova-r5-core34\rhi`；工具链：MSVC `19.44.35229.0`（VS 2022 Build Tools x64，`/W4 /WX /GR- /EHs-c-`）、Emscripten `3.1.41-git`（`-Wall -Wextra -Werror -fno-exceptions -fno-rtti`）、CMake `4.5.1`、Ninja `1.13.2`、Node `v26.13.0` |
| 边界修复 | 1. `engine/rendering/rhi/binding/pipeline.cpp`：`ProgramDescMatchesOwned` 补齐 `desc.structSize != sizeof(PipelineProgramDesc)` 校验（消除畸形 `structSize` 命中既有缓存的假命中），`RenderPipelineDescMatchesInfo` 拦截无效句柄，`CompileVertexLayout`/`ValidateRenderPipelineState`/`ValidatePipelineProgramDesc`/`CopyPipelineProgramDesc` 增加非空零指针 span 防御检查。<br>2. `engine/rendering/rhi/binding/pipeline_cache.{hpp,cpp}`：`Initialize` 改为先分配后提交（OOM / 无效 epoch / 无效分配器下零污染原子回滚，支持可选上限 `maxEntries`）；`IsEntryLive` 全量校验 `handle`/`layout`/`vertexShader`/`fragmentShader` 代次与 `vsStage == ShaderStage::Vertex`、`fsStage == ShaderStage::Fragment` 及 `groupCount <= maxBindGroups`；`GetOrCreate` 拦截 `currentEpoch == 0`、新增全表死项回收 `PruneStaleEntries`、溢出安全倍增扩容 `EnsureCapacityForInsert`、入队前容量/OOM 预检（避免浪费编译与句柄泄漏）、`DestroyAllPipelines()`、诊断计数（`HashCollisions`/`StaleEvictions`/`EpochInvalidations`）与非 Shipping 强制碰撞钩子 `GetOrCreateWithForcedKeyForTest` |
| 执行 | 命令：`python -B engine/rendering/rhi/verify.py --output $env:TEMP\nova-r5-core34\rhi`（加载 `vcvars64` + `C:\nv41sdk\env.ps1`）；退出码 `0`（`RESULT PASS`）：<br>- `nova_rhi_tests`：MSVC x64 与 Emscripten wasm32 字节一致 `cases=50, checks=6307, failures=0, failed_cases=0`（新增 `BIND-06` 55 checks、`BIND-07` 23 checks、`BIND-08` 111 checks；覆盖独立 `PipelineLayoutHandle` 互换、销毁重建代次递增、BindGroupLayout 类型/可见性错配、`structSize` 篡改拒命中、Shader 阶段错配与代理损坏驱逐、128 位强制哈希碰撞下 layout/blend/vertex/depth/program 分辨与规范重排命中、原地 Epoch 切换 1→2→3 及零 Epoch 拒载、有界容量 `maxEntries=3` 耗尽与死项回收、`Initialize`/扩容/设备侧 OOM 回滚；0 泄漏）。<br>- `nova_render_core_tests`：MSVC x64 与 Emscripten wasm32 字节一致 `cases=14, checks=707, failures=0, failed_cases=0`。<br>- 40 份 RHI + 7 份 core 独立头编译（`cl`）与合并头检查（`em++`）PASS；RHI/core 依赖闭包与私钥 SDK 负例（exit `2`）PASS；Native（仅 `KERNEL32.dll`，4 archive refs）与 WASM 链接纯度 PASS；`scripts/check_docs.py` exit `0`（零 ADR-0012 STL 违规） |
| 原始材料 | `%TEMP%\nova-r5-core34\rhi\{verification_summary.json,native_rhi_tests.txt,wasm_rhi_tests.txt,native_render_core_tests.txt,wasm_render_core_tests.txt,logs\*}` |

---

## 核心验收项实测明细

### 1. 同变体重复加载命中缓存（零冷编译）

| 验证路径 | 场景与输入 | 实测观测 | 结论 |
| --- | --- | --- | --- |
| Chrome 159 WebGL2（`wire05`） | 3 轮预热后首帧 + 同会话清单重放 + 4 轮尾帧重绘 | 暖首帧 `newModules=0, newPipelines=0, cacheHits=10, liveModules=8`；`manifest_replay hits=8 resetRequired=0`；4 轮 `tail_draw` 均为 `hits=10, newModules=0, newPipelines=0, pixelDiff=0` | 通过 |
| Windows D3D12（`measure.py`） | 51 代常规帧 + 第 52 对照代精确重放两个项目 PSO 描述符 | 对照代 `identicalLookupHitsInSeparateControl=2`（句柄相等）；全部 105 次硬件绘制读回期间 `newProjectPsosDuringFrames=0` | 通过 |
| `PipelineCacheTelemetry`（`c08_shader_diag_tests`） | 预热 `psoA`/`psoB` 后以 `GetOrCreateEx` 重复查询 3 次 | `fromCache=true`、句柄相同、0 堆分配、0 时钟调用；`totalLookups=5, cacheHits=3, prewarmHits=3, prewarmCompiles=2, coldRuntimeCompiles=0, HasRuntimeHitch()=false, HitRate()=0.60` | 通过 |
| WASM 3 档（`shader_runtime` S1/S5/S7） | Bootstrap→Optional 增量预热、直接 `AcquireVariant`、25 轮压力循环、4 种混合 PSO 复查 | S1 `created=8, cache_hits=12`；S5 `dup_hits=19`；S7 4/4 混合 PSO 立即复查命中同句柄（`hits=4, misses=4`），`MaterialBindingCache` `dedupHits=1` | 通过 |

### 2. 设备身份或管线布局变更强制缓存失效

| 变更维度 | 验证路径 | 实测观测 | 结论 |
| --- | --- | --- | --- |
| D3D12 真实适配器身份（vendor/device/driver） | `cache_identity.py`（RTX 3060 Ti `4318 / 9417 / 32.0.15.6094`） | `same_adapter`：`diskCacheCompatible=1, reset=0`；`unbound`、`stale_driver`（`32.0.15.6094-old`）、`other_device`（`1`）、`other_vendor`（`1`）均返回 `diskCacheCompatible=0`（注：v2 路径 `diskCacheResetRequired` 恒为 `0`，见下方缺陷发现 G-01） | 部分通过（兼容判定正确；发现 G-01） |
| WebGL2 不可靠身份与错驱动/错构建 | `wire05`（Chrome 159 WebGL2） | 初始加载 `identityAvailable=0, compatible=0, resetRequired=1, invalidations=1`（离线配置不得伪造磁盘命中）；`stale_driver` 与 `stale_build` 均触发 `compatible=0, resetRequired=1, destroyedOldModules=8, rebuiltModules=8, distinctModules=10, distinctPipelines=5`（`invalidations=2/3`），重绘 0 像素差 | 通过 |
| 设备代次切换（Epoch 变更） | `c08_project_shader --transactions` & `c08_shader_diag_tests` | `CheckEpochIdentity`：Epoch 1..5 切换 driver/device/空身份/还原 -> `compatible=1/0/0/0/1, reset=0/1/1/1/0`；`Runtime2DApp::RebindDevice` 换新驱动后 `diskCacheCompatible=0, diskCacheResetRequired=1`；`PipelineCache` Epoch 1→2→3 触发 `deviceGenerationInvalidations=1→2`、驱逐 2+1 项并强制新代编译 | 通过 |
| 管线布局 / 顶点布局 / 混合状态 / 租约变更 | `wire05`、`shader_runtime` S7 与 `nova_rhi_tests`（`BIND-06`/`BIND-07`） | `wire05` 篡改 `layout` SHA-256（`kBadLayout`）等 5 项内容均被 `ErrorCode::IncompatibleContent` 拒载，2 项强制 128 位哈希碰撞的混合状态互换被 `WarmupPipelineIndex::Find` 拒绝（`content_rejected cases=5 blendRejected=2`）；`shader_runtime` S7 强制相同 128 位哈希下替换顶点布局（48 B Quad vs 20 B Mesh）与混合模式，全部触发 miss 创建 3 条独立 PSO（`hashCollisions >= 2`）；Round 5 新增独立 `BIND-06`（55 checks）与 `BIND-07`（23 checks）直接验证同一 VS/FS 下互换多个 `PipelineLayoutHandle`（空/UBO/Texture/双组/销毁重建代次递增）、`programDesc` 绑定类型/可见性错配、`structSize` 畸形拒命中、VS/FS 阶段错配与强制 128 位哈希碰撞（layout/blend/vertex/depth/program）均强制 miss 且 0 泄漏；撤销租约 `leaseA` 拒绝查用并 `InvalidateLease` 精确驱逐 4 项、保留 `leaseB` 3 项 | 通过（G-03 独立 `PipelineLayoutHandle` 互换与 RHI `PipelineCache` 加固已闭合） |

### 3. 损坏缓存拒载与干净重建

| 故障注入 | 验证路径 | 失败前/后状态 | 恢复与下一次有效操作 | 结论 |
| --- | --- | --- | --- | --- |
| 缺必需启动变体 + 错误片段包 + 截断清单 | `wire05`（Chrome 159 WebGL2） | `kWrongFragment` 挂载以 `IncompatibleContent` 拒绝（`mountedBundles=0`）；`kTruncatedManifest` `Require` 拒载；缺 `sdf_text_fs_base` 时 `WarmupFromManifest(Bootstrap)` 返回 `ErrorCode::NotFound(2)`、`failedEntries=1, fallbackUsed=0, modulesCreated=0, liveShadersAfterCleanup=0, livePipelinesAfterCleanup=0` | 同会话补挂 1 变体补丁包（`mountedBundles=2`），单次重试 `WarmupFromManifest(Optional)` 成功（`succeeded=8, failed=0, liveModules=8`），重绘 256×256 帧 `pixelDiff=0` | 通过 |
| 截断 NVSH 包替换（`size/2`） | D3D12 `measure.py` 对照代（RTX 3060 Ti） | `RegisterProjectMaterialsFromPackage` 返回错误，既有 `activeMaterialCount == 2` 不变 | 随后正常 `AdvanceFrame` 硬件读回红绿双精灵像素全部通过（0 错误） | 通过 |
| 字节篡改包 + 重复键 + OOM 注入 | `c08_project_shader --transactions`（NullDevice） | 首字节异或损坏包拒载、符号键与内置索引重名拒载、创建模块后索引数组分配 OOM 返回 `OutOfMemory`；全部保持既有 5 项索引与 1 项项目着色器有效（`stable() == true`） | 失败后 `AdvanceFrame` 命中索引（`pipelineIndexHits` 递增），`RebindDevice` 与 `strict=false` 加载新包成功，退出 0 泄漏 | 通过 |
| 全前缀截断与 113 项完整性负例 | `c08_shader_diag_tests` & `shader_runtime` S3 | `InspectShaderPackageSummary` 扫遍 `0..size-1` 每一截断前缀及坏魔数/版本/校验和/表越界/非零填充/非法 SPIR-V 与 MTLB 标志，全部 fail-closed 清零聚合；`shader_runtime` S3 113 项负例全拒（WASM Release/ASan/UBSan 0 泄漏） | 合法包加载与预热不受污染，0 泄漏 | 通过 |

### 4. 冷/暖创建耗时实测与 `PipelineCacheTelemetry` 计数

#### 4.1 Chrome 159 WebGL2 冷暖首帧对照（RTX 3060 Ti ANGLE D3D11，5 管线 / 8 变体）

| 轮次 | 模式 | 帧前预热 `prewarmUs` | 帧内着色器 `shaderAcquireUs` | 帧内建管线 `pipelineCreateUs` | 帧内准备合计 `prepUs` | 帧内绘制提交 `drawSubmitUs` | 首帧总耗时 `firstFrameUs` | 新建模块 / 管线 / 命中 |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: | --- |
| Trial 0 | Cold | `0.0` | `6,000.0` | `52,200.0` | `58,200.0` | `4,600.0` | `62,900.0` | `8 / 5 / 2` |
| Trial 1 | Cold | `0.0` | `4,500.0` | `22,700.0` | `27,200.0` | `1,300.0` | `28,500.0` | `8 / 5 / 2` |
| Trial 2 | Cold | `0.0` | `4,900.0` | `23,700.0` | `28,600.0` | `1,500.0` | `30,100.0` | `8 / 5 / 2` |
| **Median** | **Cold** | **`0.0`** | — | — | **`28,600.0`** | — | **`30,100.0`** | **`8 / 5 / 2`** |
| Trial 0 | Warm | `28,100.0` | `0.0` | `0.0` | `0.0` | `2,100.0` | `2,100.0` | `0 / 0 / 10` |
| Trial 1 | Warm | `26,500.0` | `100.0` | `0.0` | `100.0` | `1,200.0` | `1,300.0` | `0 / 0 / 10` |
| Trial 2 | Warm | `27,700.0` | `0.0` | `0.0` | `0.0` | `1,600.0` | `1,600.0` | `0 / 0 / 10` |
| **Median** | **Warm** | **`27,700.0`** | — | — | **`0.0`** | — | **`1,600.0`** | **`0 / 0 / 10`** |

- 冷→暖首帧中位加速 **`18.81×`**（新上下文首轮 `62.9 ms → 2.1 ms`，`29.95×`）；暖首帧含帧前预热中位总耗时 `29,300.0 us`（预热拆分：`manifestUs=200–1,300 us`、`modulesUs=3,500–4,200 us`、`pipelinesUs=22,600–24,000 us`）；过期缓存重建含提交 `stale_driver=27,600.0 us`、`stale_build=27,800.0 us`。

#### 4.2 Windows D3D12 项目 PSO 与重建耗时（RTX 3060 Ti，驱动 `32.0.15.6094`，51 代 + 1 对照代）

| 指标（CPU 主机时间，最近秩分位数，QPC 均值 `9.317 ns`） | 样本数 `n` | `min (us)` | `p50 (us)` | `p95 (us)` | `p99 (us)` | `max (us)` |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| `projectCreateRenderPipelineCpuUs`（全部项目 PSO 创建） | 102 | `425.9` | `529.9` | `885.7` | `1,016.4` | `1,093.9` |
| `firstGenerationProjectCreateCpuUs`（首代双材质 PSO） | 2 | `532.0` | — | — | — | `788.9` |
| `recoveryProjectCreateCpuUs`（第 2–51 代重建 PSO） | 100 | `425.9` | `528.2` | `885.7` | `1,016.4` | `1,093.9` |
| `initialInitializeAndMountCpuUs`（首代初始化与挂载） | 1 | `20,888.4` | — | — | — | `20,888.4` |
| `rebindCpuUs`（`RebindDevice`，不含 `device.Open`） | 50 | `7,897.2` | `10,911.4` | `13,343.3` | `13,603.8` | `13,603.8` |
| `firstAdvanceFrameCpuUs`（首代首帧提交，不含读回） | 1 | `972.1` | — | — | — | `972.1` |
| `recoveryFirstAdvanceFrameCpuUs`（重建后首帧提交） | 50 | `451.2` | `698.8` | `956.9` | `2,563.2` | `2,563.2` |
| `swappedAdvanceFrameCpuUs`（次帧交换材质槽提交，热管线） | 51 | `134.9` | `178.3` | `276.2` | `319.1` | `319.1` |

- 口径说明：D3D12 未清空驱动着色器磁盘缓存、未计 GPU 时间；`projectPsoMisses=102, projectPsoHits=0`（每代设备重建各创 2 条项目 PSO），`identicalLookupHitsInSeparateControl=2`，`newProjectPsosDuringFrames=0`。

#### 4.3 `PipelineCacheTelemetry` 状态机计数明细（`c08_shader_diag_tests.exe` 实测断言）

| 阶段 | `totalLookups` | `cacheHits` | `prewarmHits` | `prewarmCompiles` | `coldRuntimeCompiles` | `deviceGenerationInvalidations` | `evictions` | `maxSingleCompileUs` | `maxColdRuntimeCompileUs` | `HasRuntimeHitch()` / `HitRate()` |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | --- |
| 1. 初始空闲（0 时钟调用） | 0 | 0 | 0 | 0 | 0 | 0 | 0 | `0.0` | `0.0` | `false` / `0.00` |
| 2. 预热 `psoA`(450 us) + `psoB`(1200 us) | 2 | 0 | 0 | 2 | 0 | 0 | 0 | `1200.0` | `0.0` | `false` / `0.00` |
| 3. 运行时命中 `psoA`×2 + `psoB`×1（0 分配、0 时钟） | 5 | 3 | 3 | 2 | 0 | 0 | 0 | `1200.0` | `0.0` | `false` / `0.60` |
| 4. 未预热 `psoC`(850 us) 运行时冷编译 | 6 | 3 | 3 | 2 | 1 | 0 | 0 | `1200.0` | `850.0` | `true` / `0.50` |
| 5. `psoC` 命中×2 + `psoD`(2400 us) 冷编译 | 9 | 5 | 3 | 2 | 2 | 0 | 0 | `2400.0` | `2400.0` | `true` / `0.56` |
| 6. `ResetTelemetry()` 后保留 4 PSO 再命中 `A`+`C` | 2 | 2 | 1 | 0 | 0 | 0 | 0 | `0.0` | `0.0` | `false` / `1.00` |
| 7. 撤销 `lease1`(驱逐 2) + 过期 `lease2` 重编 `C`(300 us) | 3 | 2 | 1 | 0 | 1 | 0 | 3 | `300.0` | `300.0` | `true` / `0.67` |
| 8. Epoch 1→2（清 2 项）+ 预热 `G2`(600 us) + 命中 `G2` | 5 | 3 | 2 | 1 | 1 | 1 | 5 | `600.0` | `300.0` | `true` / `0.60` |
| 9. Epoch 2→3（清 1 项）+ 冷编译 `G3`(3100 us) | 6 | 3 | 2 | 1 | 2 | 2 | 6 | `3100.0` | `3100.0` | `true` / `0.50` |
| 10. 销毁旧 PSO 句柄触发过期依赖重建(150 us) + `DestroyAllPipelines()` 保留计数 | 7 | 3 | 2 | 1 | 3 | 2 | 7 | `3100.0` | `3100.0` | `true` / `0.43` |

### 5. 运行时绑定验证与离线 `shader-inspect` CLI 检查的明确分离

| 维度 | 离线 `nova_build.py shader-inspect` CLI | 运行时绑定验证（`wire05` / `project_shader_recovery` / `shader_runtime`） |
| --- | --- | --- |
| 验证对象 | 静态 `.nvsh` v1/v2 二进制容器字节（无 GPU / 无 RHI 设备） | 真实图形后端设备（Chrome 159 WebGL2、Windows D3D12）+ Null/WASM 运行时 |
| 能证明的内容 | 魔数、版本、段表边界、全包/单变体 SHA-256、canonical `variantHash64`、SPIR-V/DXIL/GLSL/MTLB 载荷头格式、绑定重映射表一致性与 fail-closed 拒载 | 设备身份实际采集与匹配（`IDevice::GetShaderCacheIdentity()`）、驱动编译与链接、真实管线布局/混合/顶点格式绑定、热命中与零冷编译、`PipelineCache` 失效重建、GPU 绘制提交与 RGBA8 像素回读、退出零泄漏 |
| **不能替代的范围** | **不能证明**驱动实际接受载荷、运行时设备身份匹配、管线状态/布局兼容、缓存命中性能或像素正确性 | **不替代**离线构建门禁对跨平台包（如无 Mac 硬件时的 Metal NVSH v2 MTLB）的静态结构审计 |

---

## 本轮发现的工程缺口（源码核查 + 实测证据）

因 `engine/rendering/shader/` 与 `tests/wire05_shader_prewarm/` 处于 legacy Review 锁且本任务写集独占为 `reports/core/CORE-34.md`，以下实测与源码发现如实保留待责任人解冻后修复：

1. **G-01（P2 · v2 `WarmupPackageTier` 遗漏 `diskCacheResetRequired` 与 `diskCacheInvalidations`）**
   - **出处**：`engine/rendering/shader/shader_runtime.cpp:829`（`ShaderLibrary::WarmupPackageTier`）仅赋值 `report.diskCacheCompatible = manifest.Header().MatchesRuntime(...)`，未在 `!report.diskCacheCompatible` 时设置 `report.diskCacheResetRequired = true` 或递增 `m_stats.diskCacheInvalidations`（对比 v1 `WarmupFromManifest` 在 `shader_runtime.cpp:502-518` 已完整维护）。`engine/runtime_2d/renderer_shader_v2.inc:329-330` 原样透传该字段。
   - **实测反例**：轮次 3 `cache_identity.py` 在真实 RTX 3060 Ti D3D12 上运行 `unbound`、`stale_driver`、`other_device`、`other_vendor` 四组不匹配清单，原始日志均输出 `cache_identity <gen> 4318 9417 32.0.15.6094 0 0`（`diskCacheCompatible=0` 但 `diskCacheResetRequired=0`）。`tests/project_shader_recovery/cache_identity.py:18` 仅断言 `(compatible and reset != "0")`，未拦截 `compatible=0, reset=0`。
   - **影响与复测条件**：实际运行安全未受破坏（`WarmupPackageTier` 在新设备/重建下不复用磁盘缓存且 `diskCacheCompatible` 正确报 `0`），但 v1/v2 遥测契约不一致；修复后应令不匹配时 `diskCacheResetRequired == 1` 且 `diskCacheInvalidations` 递增，并在 `cache_identity.py` 补全 `not compatible => reset == 1` 断言。
2. **G-02（P2 · `PipelineCacheTelemetry` 与 `PipelineCache::Prewarm()` 尚未接入正式 `Renderer2D` 消费者）**
   - **出处**：全仓检索确认 `PipelineCache::Prewarm()` 与 `PipelineCache::Telemetry()` 仅由独立单测 [tests/project_shader_recovery/test_shader_diagnostics.cpp](../../tests/project_shader_recovery/test_shader_diagnostics.cpp) 调用。正式消费者 `engine/runtime_2d/renderer_shader_v2.inc:281,303` 在 `WarmupBuiltins` 内创建局部临时 `PipelineCache` 并调用 `GetOrCreateEx(..., Runtime)`，退出函数即销毁，且 `Runtime2DApp::LastShaderWarmupStats()` 仅暴露 v1 `ShaderWarmupStats`，未导出 `PipelineCacheTelemetry`。
   - **影响与复测条件**：正式运行时暂无法直接采集热路径 `coldRuntimeCompiles` / `prewarmHits` / `maxColdRuntimeCompileUs` 卡顿遥测；建议由 `C08-01` / `C22-04` 责任人在持久化 `PipelineCache` 上接入 `Prewarm()` 与只读 `PipelineCacheTelemetry` 查询并补真实消费者回归。
3. **G-03（P3 · 独立 `PipelineLayoutHandle` 互换单测与 RHI `PipelineCache` 加固 — 已闭合；四端真机覆盖仍待补验）**
   - **已闭合部分（Round 5 · `core34-r5-rhi-pipecache-01`）**：在 `engine/rendering/rhi/binding/{pipeline.cpp,pipeline_cache.{hpp,cpp}}` 完成边界加固（`ProgramDescMatchesOwned` `structSize` 校验、`Initialize` OOM 原子回滚、可选 `maxEntries` 上限、死项回收 `PruneStaleEntries`、溢出安全倍增扩容、`IsEntryLive` 着色器阶段与代次全检、零 Epoch 拒载与 `DestroyAllPipelines`），并在 `engine/rendering/rhi/tests/test_binding.cpp` 新增 `BIND-06`（55 checks）、`BIND-07`（23 checks）、`BIND-08`（111 checks）独立回归，经 `engine/rendering/rhi/verify.py` 双目标（MSVC x64 + Emscripten wasm32）字节一致全量通过（`cases=50, checks=6307, failures=0, leaks=0`）。
   - **保留的跨端范围说明（与检查 09 一致）**：硬件真机实测仍仅覆盖 Windows D3D12 与 Desktop Chrome WebGL2，Android（GLES3/Vulkan）、iOS（Metal）与移动浏览器真机仍待对应设备环境补验。

---

## 分项判定与独立复核

按 [十五项验收检查](../../docs/engineering/DEFINITION_OF_DONE.md) 逐项判定（本次为 `CORE-34` 工程验收实测，不自动升级领域至 `L4`）：

| 检查号与目标 | 预期或断言引用 | 运行号、实测与原始材料 | 判定 | 缺口、负责人、复测条件 |
| --- | --- | --- | --- | --- |
| 01 功能 | `CORE-34` / `C08-01` / `PRD-004,005`：预热、缓存命中、身份校验、损坏重建 | `wire05/run-knr2t904`（Chrome 159 WebGL2 PASS）、`core34-d3d12-hw-01`（51 代 D3D12 PASS）、`core34-msvc-null-01`（PASS）、`core34-wasm-san-01`（9,835 checks PASS） | 通过 | 见 G-01（v2 `diskCacheResetRequired` 标志） |
| 02 边界 | 空输入、全前缀截断、超 32 入口上限、强制 128 位哈希碰撞、独立 `PipelineLayoutHandle` 互换、容量/OOM 回滚、多后端过滤、依赖方向 | `core34-msvc-null-01`（全前缀 `0..size-1`、36 入口截断计数=4）、`core34-wasm-san-01`（S2/S7 强制碰撞 3 PSO + 24 文件零 STL + 链接图审计）、`wire05/run-knr2t904`（`-H`/符号/链接图）、`core34-r5-rhi-pipecache-01`（`BIND-06`/`07`/`08` 189 checks 双目标字节一致 0 泄漏） | 通过 | G-03 独立 `PipelineLayoutHandle` 互换与 RHI `PipelineCache` 边界已闭合 |
| 03 错误 | 错魔数/版本/校验和/表越界/跨后端/缺必需变体/错身份返回明确错误码，区分不可用身份与匹配身份 | `wire05/run-knr2t904`（`NotFound=2`, `IncompatibleContent`, `identityAvailable=0`）、`core34-msvc-null-01`（`VersionMismatch`, `DuplicateKey`, `OutOfMemory`）、`core34-wasm-san-01`（S3 113 项负例）、`core34-cli-inspect-01`（损坏包 exit `1`） | 通过 | 无 |
| 04 恢复 | 失败保留原活动管线/索引，补包或修复后单次重试成功且像素 0 差 | `wire05/run-knr2t904`（缺包拒载→补丁包单次重试 0 差）、`core34-d3d12-hw-01`（50 次 `OnDeviceLost`→`RebindDevice` + 对照代截断包拒载保旧管线绘制）、`core34-msvc-null-01`（OOM/损坏/重名回滚保旧索引） | 通过 | 无 |
| 05 生命周期 | 创建/命中/失效/销毁/重建；旧句柄与旧租约不得复用；退出零残留 | `wire05/run-knr2t904`（`stale_driver`/`stale_build` `destroyedOldModules=8`, `distinctModules=10`, `distinctPipelines=5`, `live=0, pending=0`）、`core34-d3d12-hw-01`（52 代每代退出全资源 `live=0, pending=0`）、`core34-wasm-san-01`（S5 25 轮 400 创/400 毁、S7 租约失效驱逐） | 通过 | 无 |
| 06 内存 | 0 堆泄漏、0 非法释放、OOM 注入回滚、ASan/LSan/UBSan 活性自检 `LIVE` | `core34-wasm-san-01`（ASan/LSan/UBSan 3/3 `LIVE`，9,835 checks 0 泄漏）、`core34-msvc-null-01`（OOM 注入回滚 + 0 堆泄漏）、`wire05/run-knr2t904`（`leaks=0 bytes=0 invalid=0`）、`core34-d3d12-hw-01`（0 堆泄漏） | 通过 | 无 |
| 07 并发 | 线程归属与单线程所有者约定（`ShaderLibrary` / `PipelineCache` 属设备所有者线程） | `specs/c08-cache-identity.md` 与 `shader_runtime.hpp` 约定设备所有者线程串行调用；无多线程写路径 | N/A | 依据：本模块接口契约明确限定设备所有者线程，无多线程并发写入路径；待独立复核人确认 |
| 08 性能 | 实测冷暖首帧耗时与 51 代 D3D12 PSO 创建分位数，不外推移动真机 | `wire05/run-knr2t904`（WebGL2 中位 `30,100.0 → 1,600.0 us`, `18.81×`；帧内准备 `28,600.0 → 0.0 us`）、`core34-d3d12-hw-01`（D3D12 PSO p50 `529.9 us`, p95 `885.7 us`, p99 `1,016.4 us`; Rebind p50 `10,911.4 us`; Swapped frame p50 `178.3 us`） | 通过 | 桌面 RTX 3060 Ti 单档数据；移动真机冷启与 30 分钟长稳未测 |
| 09 跨端 | 四平台（Windows/Android/iOS/Web）分列实测，不互代 | 已测 Windows D3D12（`core34-d3d12-hw-01`）、Desktop Chrome 159 WebGL2（`wire05/run-knr2t904`）、WASM32 Node（`core34-wasm-san-01`）；未测 Android GLES3/Vulkan、iOS Metal、移动浏览器 | 未测 | 缺口：Android/iOS/移动浏览器设备实跑；负责人：跨端真机验收人；复测条件：目标设备与 Xcode/NDK 环境就绪后补录 |
| 10 正式集成 | 正式 `Runtime2DApp`/`Renderer2D` 与正式 `ProjectBuilder` 导出包消费，区分仅单测路径 | `core34-d3d12-hw-01` 经正式 `run_export_pipeline` + `Runtime2DApp::Initialize/RegisterProjectMaterialsFromPackage/RebindDevice` 完成 105 帧真实硬件绘制读回；但 `PipelineCacheTelemetry` 与 `PipelineCache::Prewarm()` 仅单测调用（见 G-02） | 部分通过 | 缺口：G-02（`PipelineCacheTelemetry` 与 `Prewarm()` 接入正式 `Renderer2D`）；负责人：`C08-01`/`C22-04`（legacy Review 解冻后）；复测条件：正式 `Runtime2DApp` 暴露并断言零 `coldRuntimeCompiles` |
| 11 真实制品 | 记录构建/导出命令、源码修订、工具版本、制品清单与 SHA-256，实际运行交付物 | `bc8b5af` 下真实 Slang 2026.24 编译产物 `shaders_webgl2_full.nvsh`（`9e80dc3a...`）、`wire05_shader_prewarm.wasm`（`3811669a...`）、D3D12 `shaders.nvsh`（`bc154ce9...`）、`c08_project_shader.exe`（`2b9c1fd8...`）、`c08_shader_diag_tests.exe`（`3987a517...`）均已实际执行 | 通过 | 无 |
| 12 可观测性 | 运行号关联日志、耗时、`PipelineCacheTelemetry` 与离线 `shader-inspect` 分列 | `core34-msvc-null-01` 验证全量 `PipelineCacheTelemetry` 计数；`core34-cli-inspect-01` 独立验证离线 `shader-inspect` CLI；`wire05/run-knr2t904` 与 `core34-d3d12-hw-01` 留存完整 JSON/PNG/log | 部分通过 | 缺口：G-01（v2 `diskCacheResetRequired` 恒为 0）与 G-02（正式 `Renderer2D` 未暴露 `PipelineCacheTelemetry`）；负责人：`C08-01`/`C22-04` |
| 13 自动化回归 | 文档检查、脚本单测与全部关联 C++/Python 套件实跑退出码 `0` | `wire05/verify.py` (0)、`c08_shader_diag_tests` (0)、`c08_project_shader --transactions/--atlas-null/--atlas` (0)、`measure.py` (0)、`cache_identity.py` (0)、`shader_runtime/verify.py` (0，含 `check_docs` 211 文档与 `scripts` 122/122)、`ShaderInspectCliTests` (4/4, 0)、`engine/rendering/rhi/verify.py` (`core34-r5-rhi-pipecache-01`, `RESULT PASS`, RHI `50/6307` + core `14/707` 双目标字节一致) | 通过 | 无 |
| 14 兼容 | 核对 `IDevice::GetShaderCacheIdentity()` ABI 全量重编约束与 NVSH v1/v2 错配拒载 | 按 `specs/c08-cache-identity.md` 在全新仓外目录从源码全量编译 MSVC D3D12 与 Emscripten WebGL2/WASM 目标（零混链旧目标文件）；NVSH v1/v2 错版、错后端、错驱动与错构建均拒载 | 通过 | 无 |
| 15 独立复核 | 由实现者/执行者以外的独立复核人核对原始证据、缺口与 N/A 依据 | 待 `@rev-core-gfx` 独立复核 | 未测 | 负责人：`@rev-core-gfx`；复测条件：审阅本报告、复核 G-01/G-02/G-03 及检查 07 N/A 依据并按需复跑命令 |

### 独立复核结论（待填写）

- 复核人：待 `@rev-core-gfx` 填写
- 日期：待填写
- 复核意见 / 分歧 / N/A 确认：待填写
