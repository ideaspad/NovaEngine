# SPEC-009 `WIRE-05` 专项证据：打包预热清单驱动真实双后端管线创建、冷暖首帧对照与缓存失效重建

| 项目 | 记录 |
| --- | --- |
| 身份 | 2026-12-15；运行号 `run-2kmk4wfs`；执行者 `spec009-wire05`；复核人待 `@verifier` 独立复核；关联 [specs/009-industrial/work.md](../../specs/009-industrial/work.md) `WIRE-05`、`EXPORT-08`、[ADR-0012](../../docs/adr/0012-stl-boundary.md)；前次基线：[tests/shader_runtime/evidence.md](../shader_runtime/evidence.md)、[tests/check01_batcher_gpu/evidence.md](../check01_batcher_gpu/evidence.md) |
| 预登记 | 在真实 RTX 2070 Vulkan 1.3（启用 `VK_LAYER_KHRONOS_validation` 与同步验证，`errors=0 warnings=0 hazards=0 allocations=0 blocks=0 live=0 pending=0 leaks=0`）与真实 Headless Chrome 158 WebGL2（ANGLE D3D11 RTX 2070，`glErrors=0 live=0 pending=0 leaks=0`）上，离线调用真实 `tools/shader_compiler`（Slang→SPIR-V 1.3→GLSL ES 300）与 `tools/project_builder/nova_builder/prewarm.py` 生成目标 `.nvsh` 着色器包及 `pso_prewarm_{vulkan,webgl2}.json` 打包清单；由 `ShaderLibrary::WarmupFromManifest` 直接消费清单驱动真实着色器模块与 5 条图形管线创建并绘制 256×256 RGBA8 验证帧。冻结门禁：3 轮冷暖首帧对照中每轮暖首帧帧内着色器+管线准备耗时严格低于冷首帧且暖首帧中位总耗时严格低于冷首帧（暖首帧 `newModules=0 newPipelines=0 cacheHits=10` vs 冷首帧 `newModules=8 newPipelines=5`）；错版驱动/构建身份 `diskCacheHeader` 触发缓存作废（销毁全部旧模块、换发新句柄、重建 5 条管线并重绘一致）；缺必需变体 `.nvsh` 包严格拒载（`ErrorCode::NotFound=2`、`fallbackUsed=0`、0 泄漏、不静默降级），同会话补装缺包后单次重试成功；全部 10 幅真机回读图像（每端冷/暖/错驱动重建/错构建重建/补包重试各 5 幅）任意两两比对 `maxChannel == 0`、`pixels == 0`。 |
| 构建 | 仅新建 [tests/wire05_shader_prewarm/](CMakeLists.txt)（零修改 `engine/`、`tools/`、根 `CMakeLists.txt`、`docs/`、`specs/`）；隔离工具链 `C:/AA/.temp/NovaEngine/TASK-008-03/toolchain`（MinGW GCC `15.1.0`、Emscripten `3.1.41-git 71634e03`、CMake `3.27.0-rc4`、Ninja `1.13.2`、Slang `2026.24`、Vulkan SDK `1.4.363.1`、SPIRV-Tools `v2026.4-0-gef96ed76`、SPIRV-Cross `vulkan-sdk-1.4.363.0`、glslangValidator `11:16.6.0`、VMA `3.0.1` SHA-256 `087975b663fb5e5c0fd0ff9aac7f9fd5a0fada72f8d1f65b6bd8fcfd3a388359`、Python `3.11.0`、Pillow `10.4.0`）；隔离 `EM_CACHE=C:/AA/.temp/NovaEngine/spec009_wire05/em_cache`；编译开关 `-std=c++20 -O2 -Wall -Wextra -Werror -fno-exceptions -fno-rtti -ffp-contract=off`。 |
| 环境 | Windows x64；GPU：NVIDIA GeForce RTX 2070，驱动 `621.24`（Vulkan 1.3 + dynamicRendering + synchronization2 + timelineSemaphore）；浏览器：Headless Chrome `158.0.8127.108`，WebGL 2.0（OpenGL ES 3.0 Chromium），`ANGLE (NVIDIA, NVIDIA GeForce RTX 2070 (0x00001F02) Direct3D11 vs_5_0 ps_5_0, D3D11)`；独立 `--user-data-dir` 与 `port 0` 本地 HTTP；桌面离线实测（不外推至移动/微信真机）。 |
| 证据 | 归档目录 `C:/AA/.temp/NovaEngine/spec009_wire05/run-2kmk4wfs/`（含 `report.json`、`offline_packages.json`、`commands.json`、`chrome-command.json`、`browser.json`、`vulkan.log`、`packed_artifacts/{shaders_{vulkan,webgl2}_{full,missing_req,patch_req}.nvsh,pso_prewarm_{vulkan,webgl2}{,_stale_driver,_stale_build}.json}`、`vk-{cold,warm,rebuilt_driver,rebuilt_build,retry}.png`、`gl-{cold,warm,rebuilt_driver,rebuilt_build,retry}.png` 及原始 `.rgba`）。 |
| 判定 | **通过（RTX 2070 Vulkan 1.3 + Chrome 158 WebGL2 双硬件后端 `WIRE-05` 完整闭环）**。Vulkan 1.3 冷暖首帧中位耗时 `37,217.3 us -> 22,142.0 us`（`1.68x`，帧内着色器+PSO 准备 `3,204.3 us -> 1.0 us`、`3,204.3x`）；Chrome 158 WebGL2 冷暖首帧中位耗时 `13,200.0 us -> 1,000.0 us`（`13.2x`，新上下文首轮 `88,000.0 us -> 2,100.0 us`、`41.9x`，帧内准备 `12,000.0 us -> 0.0 us`）；两项反例（错版驱动/构建身份缓存作废重建、缺必需变体拒载后同会话补包单次重试）双端全通过；10 幅回读图像跨端与全状态 **0 通道差 / 0 像素差**；ADR-0012 自有零 STL、0 RHI 泄漏、0 堆泄漏。 |
| 复核 | 复现命令见 §1；待 `@verifier` 独立重跑并核对 `report.json`、产物哈希与 0 泄漏。 |

---

## 1. 复现命令

在 `C:/AA/tools/GameEngine` 下使用 PowerShell 执行（全部临时构建、隔离 `EM_CACHE`、Chrome profile 与产物均位于 `C:/AA/.temp/NovaEngine/spec009_wire05/`）：

```powershell
$env:PATH = (($env:PATH -split ';' | Where-Object { $_ -notmatch '^F:' }) -join ';')
$env:NOVA_TOOLCHAIN_ROOT = 'C:/AA/.temp/NovaEngine/TASK-008-03/toolchain'
$env:PYTHONDONTWRITEBYTECODE = '1'
python -B tests/wire05_shader_prewarm/verify.py --output C:/AA/.temp/NovaEngine/spec009_wire05
python -B scripts/check_docs.py
python -B -m unittest discover -s scripts -p "test_*.py"
```

---

## 2. 离线着色器编译与打包产物（`tools/shader_compiler` + `prewarm.py`）

经由真实 `nova_shader.compiler.Compiler`（8 份 Slang 变体：`sprite.{vs,fs}`, `sdf_text.{vs,fs}`, `rmlui.{vs,fs}`, `sprite.fs[BRIGHT=2]`, `sprite.fs[BRIGHT=3]`，全部 `surface="direct"` 并经 `load_variant` 反射校验）与真实 `nova_builder.prewarm.build_pso_prewarm_table`（同时验证缺失必需变体时离线 EXPORT-08 门禁抛出 `ResolveError(code="uncompiled_shader_variant")` 阻断打包）：

| 目标后端 | 完整包 `.nvsh` 字节 | 文件 SHA-256（前 16 位） | NVSH 头校验和 `bundleSha256`（前 16 位） | 缺必需变体包（7 项） | 补丁包（1 项） | `pso_prewarm_*.json`（8 项/过滤 8 项） |
| --- | ---: | --- | --- | ---: | ---: | --- |
| Vulkan (`Spirv13`) | `10,784 B` | `709a28150fd436b9` | `74f9dc83bbd3f843` | `9,532 B` (`02093f29d2273b19`) | `1,340 B` (`49397c765a516983`) | `a3d9d54f05defcc5` |
| WebGL2 (`GlslEs300`) | `6,085 B` | `5d464b4af3359751` | `68c9fb46a0a23991` | `5,453 B` (`56cf976fb3f34908`) | `719 B` (`beb65c0aea4073e9`) | `ac4f2c325985fc71` |

运行时二进制与纯度审计：
- Native `wire05_shader_prewarm.exe`：`4,263,086 B`，SHA-256 `40e13d3460c4f89d...`（`libnova_shader_runtime.a` + `libnova_rhi_vulkan.a`）。
- Web `wire05_shader_prewarm.wasm`：`335,989 B`，SHA-256 `f0cd6ea221c0f50c...`（`libnova_shader_runtime.a` + `libnova_rhi_webgl2.a`）。
- ADR-0012 零 STL 静态扫描、双端 `wire05_scene.hpp` `-H -fsyntax-only` 头文件边界跟踪（0 后端 SDK 泄漏）与 `nm -C`/`llvm-nm -C` 符号检查全部通过。

---

## 3. 真实双后端冷暖首帧实测对照（3 轮全样本保留）

每轮均在真实硬件设备上通过 `ShaderLibrary` 驱动 5 条图形管线（`sprite_base`, `sdf_text`, `rmlui`, `sprite_bright2`, `sprite_bright3`）绘制 256×256 RGBA8 验证帧：
- **冷首帧**：未执行预热，首帧内现场创建 8 个真实着色器模块 + 5 条真实图形管线 + 编码提交等待完成（`newModules=8, newPipelines=5`）。
- **暖首帧**：首帧前经 `ShaderLibrary::WarmupFromManifest` 完成预热与 5 条管线构建，首帧内零着色器编译、零管线构建，直接缓存命中并绘制（`newModules=0, newPipelines=0, cacheHits=10`）。

### 3.1 RTX 2070 Vulkan 1.3（`--validation`）

| 轮次 | 模式 | 帧前预热 `prewarmUs` | 帧内着色器 `shaderAcquireUs` | 帧内建管线 `pipelineCreateUs` | 帧内准备合计 `prepUs` | 帧内绘制提交 `drawSubmitUs` | 首帧总耗时 `firstFrameUs` | 新建模块 / 管线 / 命中 |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: | --- |
| Trial 0 | Cold | `0.0` | `2,105.3` | `1,099.0` | `3,204.3` | `7,503.5` | `10,708.8` | `8 / 5 / 2` |
| Trial 1 | Cold | `0.0` | `767.1` | `2,161.2` | `2,928.3` | `35,318.2` | `38,247.4` | `8 / 5 / 2` |
| Trial 2 | Cold | `0.0` | `1,668.2` | `15,662.7` | `17,330.9` | `19,884.5` | `37,217.3` | `8 / 5 / 2` |
| **Median** | **Cold** | **`0.0`** | — | — | **`3,204.3`** | — | **`37,217.3`** | **`8 / 5 / 2`** |
| Trial 0 | Warm | `1,512.3` | `1.3` | `0.0` | `1.3` | `32,340.1` | `32,341.7` | `0 / 0 / 10` |
| Trial 1 | Warm | `1,038.0` | `1.0` | `0.0` | `1.0` | `22,140.5` | `22,142.0` | `0 / 0 / 10` |
| Trial 2 | Warm | `1,442.5` | `1.0` | `0.0` | `1.0` | `18,421.4` | `18,423.1` | `0 / 0 / 10` |
| **Median** | **Warm** | **`1,442.5`** | — | — | **`1.0`** | — | **`22,142.0`** | **`0 / 0 / 10`** |

- 校验诊断：`vk_diag` 两会话（`cold` 5 管线 8 屏障、`warm_neg` 40 管线 53 屏障）均为 `errors=0 warnings=0 hazards=0 allocations=0 blocks=0`；两会话 `device_clean` 均为 `live=0 pending=0`；堆检查 `leaks=0 bytes=0 invalid=0`。
- 注：单次 `drawSubmitUs` 含 `VK_LAYER_KHRONOS_validation` 校验层与 WDDM 共享 GPU 调度抖动，原始 3 轮样本均如实保留；中位首帧总耗时降为 `1.68x`（帧内着色器+管线准备耗时 `3,204.3 us -> 1.0 us`，降低 `3,204.3x`）。

### 3.2 Headless Chrome 158 WebGL2（ANGLE D3D11 RTX 2070）

| 轮次 | 模式 | 帧前预热 `prewarmUs` | 帧内着色器 `shaderAcquireUs` | 帧内建管线 `pipelineCreateUs` | 帧内准备合计 `prepUs` | 帧内绘制提交 `drawSubmitUs` | 首帧总耗时 `firstFrameUs` | 新建模块 / 管线 / 命中 |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: | --- |
| Trial 0 | Cold | `0.0` | `6,100.0` | `78,200.0` | `84,300.0` | `3,700.0` | `88,000.0` | `8 / 5 / 2` |
| Trial 1 | Cold | `0.0` | `7,300.0` | `4,700.0` | `12,000.0` | `1,100.0` | `13,200.0` | `8 / 5 / 2` |
| Trial 2 | Cold | `0.0` | `4,700.0` | `6,500.0` | `11,200.0` | `800.0` | `12,000.0` | `8 / 5 / 2` |
| **Median** | **Cold** | **`0.0`** | — | — | **`12,000.0`** | — | **`13,200.0`** | **`8 / 5 / 2`** |
| Trial 0 | Warm | `10,300.0` | `0.0` | `0.0` | `0.0` | `2,100.0` | `2,100.0` | `0 / 0 / 10` |
| Trial 1 | Warm | `9,600.0` | `0.0` | `0.0` | `0.0` | `700.0` | `700.0` | `0 / 0 / 10` |
| Trial 2 | Warm | `11,400.0` | `0.0` | `0.0` | `0.0` | `1,000.0` | `1,000.0` | `0 / 0 / 10` |
| **Median** | **Warm** | **`10,300.0`** | — | — | **`0.0`** | — | **`1,000.0`** | **`0 / 0 / 10`** |

- 浏览器 JS 独立插桩核验：`compileCalls=75`、`linkCalls=45`、`drawCalls=45`；两会话 `gl_diag` 均为 `glErrors=0`、`device_clean` 均为 `live=0 pending=0`；堆检查 `leaks=0 bytes=0 invalid=0`。
- 中位冷暖首帧加速 **`13.2x`**（新上下文首轮 `88.0 ms -> 2.1 ms`，加速 **`41.9x`**；帧内着色器+管线准备耗时 `12,000.0 us -> 0.0 us`）。

---

## 4. 双反例实测与全量像素一致性

1. **反例 A — 错版/驱动变更 `diskCacheHeader` 缓存作废与重建（双端一致）**：
   - `stale_driver`（`driverVersion="555.00"` vs 运行时 `"560.94"`）：`WarmupFromManifest` 返回 `diskCacheCompatible=0, diskCacheResetRequired=1`，`invalidations=1`，`destroyedOldModules=8`，`rebuiltModules=8`，重取句柄 `distinctModules=10`、重建管线 `distinctPipelines=5`，重绘帧像素 0 差。
   - `stale_build`（`buildId="wire05-build-stale-00"` vs 运行时 `"wire05-build-v1"`）：`diskCacheCompatible=0, diskCacheResetRequired=1`，`invalidations=2`，`destroyedOldModules=8`，`rebuiltModules=8`，`distinctModules=10`、`distinctPipelines=5`，重绘帧像素 0 差。
2. **反例 B — 缺必需变体严格拒载与同会话补包重试（双端一致）**：
   - 挂载缺少必需启动变体 `sdf_text_fs_base` 的 7 变体 `.nvsh` 包：`WarmupFromManifest(Bootstrap)` 返回 `ErrorCode::NotFound (2)`（`failedEntries=1, fallbackUsed=0`，不静默降级），直接 `AcquireVariant` 同样拒载；启动门禁拒绝创建管线与绘制并执行 `ClearModuleCache()`，`modulesCreated=3 == modulesDestroyed=3`，`liveShadersAfterCleanup=0, livePipelinesAfterCleanup=0`（0 泄漏）。
   - 在**同一 `ShaderLibrary` 会话**补挂含缺失变体的 1 变体补丁 `.nvsh` 包（`mountedBundles=2`）后重试一次 `WarmupFromManifest(Optional)`：一次成功（`succeeded=8, failed=0, fallbackUsed=0, liveModules=8`），创建 5 条真实管线并重绘出 0 差像素帧。
3. **10 幅真实硬件回读像素全量一致性（256×256 RGBA8）**：
   - 全部 13 组两两比对（跨端 `vk_vs_gl_{cold,warm,rebuilt_driver,rebuilt_build,retry}` 及同端 `{vk,gl}_cold_vs_{warm,rebuilt_driver,rebuilt_build,retry}`）均为 **`maxChannel=0, pixels=0`**。
   - 7 项像素探针在全部 10 幅图像上 100% 精确一致：`bg=(16,24,36,255)`、`sprite_base=(80,48,64,255)`、`sdf_text_center=(32,224,192,255)`、`sdf_text_margin=(16,24,36,255)`、`rmlui=(200,60,20,255)`、`sprite_bright2=(128,160,80,255)`、`sprite_bright3=(192,240,120,255)`。
