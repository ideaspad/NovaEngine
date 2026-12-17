# P0-4 Shader 离线编译制品与预热清单运行时真实消费验收证据

日期：2026-12-15  
范围：`engine/rendering/shader/`（新增零 STL 运行时库 `nova_shader_runtime`）与 `tests/shader_runtime/`（独立双端验证套件），关联 [图形硬件抽象层规范 §5](../../docs/rhi.md)、[打包与 Shader 预热契约 §5](../../docs/packaging.md) 及 [ADR-0012](../../docs/adr/0012-stl-boundary.md)。

本工作包严格限定写入范围为 `engine/rendering/shader/` 与 `tests/shader_runtime/`，零修改 `engine/rendering/renderer_2d/`、`engine/rendering/rhi/`、根 `CMakeLists.txt` 或其他模块；全部离线编译产物、临时构建、隔离 `EM_CACHE` 与日志位于仓外 `C:/AA/.temp/NovaEngine/p0-shader-runtime/`。

## 1. 交付文件清单

### 1.1 运行时消费库（`engine/rendering/shader/`）

| 文件 | 用途 |
| --- | --- |
| [CMakeLists.txt](../../engine/rendering/shader/CMakeLists.txt) | 静态库 `nova_shader_runtime`，仅依赖 `nova_rhi` 与 `nova_foundation`，强制 C++20 `-Wall -Wextra -Werror -fno-rtti -fno-exceptions` |
| [shader_digest.hpp](../../engine/rendering/shader/shader_digest.hpp) / [shader_digest.cpp](../../engine/rendering/shader/shader_digest.cpp) | 自包含零堆分配 FIPS 180-4 流式 `Sha256Hasher`、`Digest32` 常时间比对及 64-hex 编解码 |
| [shader_artifact.hpp](../../engine/rendering/shader/shader_artifact.hpp) / [shader_artifact.cpp](../../engine/rendering/shader/shader_artifact.cpp) | 版本化小端二进制着色器制品容器 `NVSH` v1（88 B 头、176 B 变体表、WebGL2 UBO/组合采样器重映射表、4 字节对齐 SPIR-V 载荷区、整包及逐项 SHA-256、规范 `variantHash64`、`ValidatePayloadForTarget` 目标后端校验及原子加载 `ShaderArtifactBundle`） |
| [warmup_manifest.hpp](../../engine/rendering/shader/warmup_manifest.hpp) / [warmup_manifest.cpp](../../engine/rendering/shader/warmup_manifest.cpp) | 零 STL 有界 JSON 解析器，直接消费 `tools/project_builder/nova_builder/prewarm.py` 生成的 EXPORT-08 `pso_prewarm.json`（`schemaVersion == 1`、`diskCacheHeader` 硬件/驱动/构建身份匹配、`bootstrap/scene/optional` 三级分层与 64-hex `binaryHash` 校验） |
| [shader_runtime.hpp](../../engine/rendering/shader/shader_runtime.hpp) / [shader_runtime.cpp](../../engine/rendering/shader/shader_runtime.cpp) | `ShaderLibrary` 运行时管理：单/多后端包挂载与目标筛选、变体查找与 `rhi::IDevice::CreateShaderModule` 缓存命中去重、`WarmupFromManifest` 分级遍历预热与 `diskCacheHeader` 失效安全重建、`StrictFail` / `FallbackToVerified` 缺变体策略、设备丢失/代次失效处理与确定性 0 泄漏清理 |
| [shader.hpp](../../engine/rendering/shader/shader.hpp) | 公共聚合头（可独立编译） |

### 1.2 双端独立验证套件（`tests/shader_runtime/`）

| 文件 | 用途 |
| --- | --- |
| [CMakeLists.txt](CMakeLists.txt) | 独立双端 CMake 工程，链接 `nova_shader_runtime` + `nova_rhi` + `nova_foundation`，支持 Native MinGW x64 与 Emscripten wasm32（Release / ASan+LSan / UBSan），开启 `-sNODERAWFS=1` 使 WASM 直接从磁盘消费真实离线产物 |
| [test_shader_runtime.cpp](test_shader_runtime.cpp) | 零 STL C++20 验证驱动（`SHADER-S1..S5`，共 579 项断言），真实消费离线编译的 Vulkan SPIR-V 1.3、WebGL2 GLSL ES 3.00、多后端混包与 `pso_prewarm.json` 清单 |
| [purity_probe.cpp](purity_probe.cpp) | 公共头 `shader/shader.hpp` 独立编译与纯净链接探针 |
| [sanitizer_probe.cpp](sanitizer_probe.cpp) | 消毒器活性自检探针（覆盖 ASan 堆越界、UBSan 有符号溢出、LSan 128 B 刻意泄漏与干净对照） |
| [verify.py](verify.py) | 一键验证器：ADR-0012 静态源码扫描（12 文件 + 合成负例自检）、真实调用 `tools/shader_compiler`（Slang 2026.24 + `spirv-val` + `spirv-cross` + `glslangValidator`）与 `tools/project_builder/nova_builder/prewarm.py`、打包 `NVSH` v1、消毒器活性自检、4 档构建与链接图/PE 导入/`nm -C` 审计、4 档逐字节一致实跑及仓级文档/脚本门禁 |
| [evidence.md](evidence.md) | 本验收证据报告 |

## 2. 环境与复现命令

- 操作系统：Windows x64
- 工具链根目录：`NOVA_TOOLCHAIN_ROOT=C:/AA/.temp/NovaEngine/TASK-008-03/toolchain`
- 隔离缓存：`EM_CACHE=C:/AA/.temp/NovaEngine/p0-shader-runtime/em_cache`
- 离线着色器工具链：`slangc 2026.24`、`spirv-val SPIRV-Tools v2026.4`、`spirv-cross vulkan-sdk-1.4.363.0`、`glslangValidator 11:16.6.0`
- C++ 工具链：`g++.EXE (GCC) 15.1.0`、`em++ 3.1.41-git (71634e036d20209a5d81c2b2171e145b44de1e12)`、`cmake 3.27.0-rc4`、`ninja 1.13.2`、`Node.js v26.8.1`、`Python 3.11.0`

```powershell
$env:NOVA_TOOLCHAIN_ROOT = 'C:/AA/.temp/NovaEngine/TASK-008-03/toolchain'
python -B tests/shader_runtime/verify.py --output C:/AA/.temp/NovaEngine/p0-shader-runtime
```

汇总 JSON：`C:/AA/.temp/NovaEngine/p0-shader-runtime/summary.json`

## 3. 实测结果

### 3.1 真实离线编译与打包制品

调用 `tools/shader_compiler` 真实编译 9 个 Slang 变体（`sprite` VS/FS direct、`sprite` VS `fbo`、`sprite` FS `BRIGHT=2`、`sdf_text` VS/FS、`rmlui` VS/FS 及 Vulkan-only `compute.slang`），并经 `tools/project_builder/nova_builder/prewarm.py::build_pso_prewarm_table` 验证缺失必选变体拦截门禁后，生成以下真实产物：

| 制品 | 变体数 | 字节数 | SHA-256 |
| --- | --- | --- | --- |
| `shaders_vulkan.nvsh` | `8`（SPIR-V 1.3） | `11,332 B` | `ff4ce3210d1ede4a39fc3611db66c2125173cb2a6292616c29d7172565de61b4` |
| `shaders_webgl2.nvsh` | `8`（GLSL ES 3.00 + Remap） | `6,581 B` | `2241b34464a8d80adae18f8e00cc7482b6d945b59f57c0eb641f88cc0047491a` |
| `shaders_multi.nvsh` | `17`（9 Vulkan 含 Compute + 8 WebGL2） | `18,688 B` | `af6626648d0981dd9655d65e01ce3356f6e0a7d2cddae4381e8139f7836cae54` |
| `pso_prewarm_vulkan.json` | `8`（4 bootstrap / 3 scene / 1 optional） | JSON | `315179e1c0f3b554de1ced7da78ac6808b4ca4f318d870ff3d4f6ac6537cd0dd` |
| `pso_prewarm_webgl2.json` | `8`（4 bootstrap / 3 scene / 1 optional） | JSON | `593c06d9a1353c6c2ef8946a53acac471a093e051049a276e5d5a6046760b5b5` |

### 3.2 四档构建、消毒器活性与双端确定性一致性

- **消毒器活性自检**：Emscripten wasm32 `undefined`（`defect_exit=1, clean_exit=0`）、`address`（`defect_exit=1, clean_exit=0`）与 `leak`（LSan 128 B 刻意泄漏 `defect_exit=1`）全部 **LIVE**；MinGW w64devkit 15.1.0 缺 `-lasan`/`-lubsan` 库，如实记录 `UNAVAILABLE`。
- **ADR-0012 与链接边界**：12 份自有 C++ 源码静态扫描 0 违规；`shader_runtime_purity_probe` 4 档编译链接并退出 0；4 档 `.map` 均真实链接 `libnova_shader_runtime.a`、`libnova_rhi.a`、`libnova_foundation.a` 且 0 图形/OS/脚本/UI/打包库污染；Native PE 仅导入 `kernel32.dll` + `msvcrt.dll`；`nm -C` 核查 3 份静态库 0 禁用 STL 符号。

| 配置 | 平台/选项 | 断言/失败 | 泄漏 | 确定性摘要 (`digest`) | 规范 stdout SHA-256 | 耗时 |
| --- | --- | --- | --- | --- | --- | --- |
| `native` | MinGW GCC 15.1.0 x64 Release | `579 / 0` | `0` | `27d35ff07fca7e4c` | `f98d8bf3a4ab5171438b2fa4604f9450a18e02daa3d5aaa968f70ad408b65876` | `0.454s` |
| `wasm` | Emscripten 3.1.41 wasm32 Release | `579 / 0` | `0` | `27d35ff07fca7e4c` | `f98d8bf3a4ab5171438b2fa4604f9450a18e02daa3d5aaa968f70ad408b65876` | `1.281s` |
| `wasm_address` | Emscripten 3.1.41 wasm32 ASan + LSan | `579 / 0` | `0` | `27d35ff07fca7e4c` | `f98d8bf3a4ab5171438b2fa4604f9450a18e02daa3d5aaa968f70ad408b65876` | `2.469s` |
| `wasm_undefined` | Emscripten 3.1.41 wasm32 UBSan | `579 / 0` | `0` | `27d35ff07fca7e4c` | `f98d8bf3a4ab5171438b2fa4604f9450a18e02daa3d5aaa968f70ad408b65876` | `1.313s` |

四档规范输出逐字节完全一致：

```text
SHADER-S1 PASS backend=Vulkan variants=8 tiers=4/3/1 created=8 cache_hits=12 live_after=0 leaks=0
SHADER-S2 PASS multi=17 gl_acc=8 gl_filt=9 vk_acc=9 vk_filt=8 remap_ubos=4 remap_samplers=4 fbo=1 cache_inval=1 leaks=0
SHADER-S3 PASS integrity_negatives=15 leaks=0
SHADER-S4 PASS cross_backend_rejected=8 missing_strict=1 fallback_recovered=2 leaks=0
SHADER-S5 PASS dup_rejected=2 dup_hits=19 cycles=25 created=400 destroyed=400 leaks=0
SHADER_SUMMARY status=PASS checks=579 failures=0 leaks=0 digest=27d35ff07fca7e4c
```

### 3.3 场景覆盖摘要

- **`SHADER-S1`（Vulkan 真实 SPIR-V 1.3 消费与分级预热）**：加载 `shaders_vulkan.nvsh` 与 `pso_prewarm_vulkan.json`，校验 8/8 载荷 4 字节对齐、SPIR-V 1.3 头、逐项 SHA-256 与规范 `variantHash64` 一致；先预热 `bootstrap`（4 项新建）再预热至 `optional`（4 项命中缓存 + 4 项新建），全量 `AcquireVariant` 8/8 命中缓存（总 `cache_hits=12`、`created=8`），`Shutdown` + `CollectGarbage` 后 `live_after=0, leaks=0`。
- **`SHADER-S2`（WebGL2 GLSL ES 3.00、重映射、多后端筛选与磁盘缓存头失效）**：挂载 17 项多后端 `shaders_multi.nvsh` 至 WebGL2 库精确收 `8` 过滤 `9`，挂载至 Vulkan 库精确收 `9` 过滤 `8`；保留 WebGL2 `BackendBindingRemap`（`4` UBO + `4` 组合采样器 + `fbo` 变体 `fixupClipspace=true, flipVertY=true`）；模拟驱动升级导致 `diskCacheHeader` 不匹配时安全触发 `diskCacheResetRequired=true`（`cache_inval=1`），销毁旧缓存并清洁重建，0 泄漏。
- **`SHADER-S3`（15 项损坏、截断与未编译拦截反例）**：覆盖坏魔数（`NVSH -> NVSX`）、不支持版本（`99`）、篡改整包 SHA-256、篡改载荷字节（重算包校验后仍被逐项 `payloadSha256` 拦截）、篡改 `variantHash64`、截断头/截断尾、非 4 字节对齐短 SPIR-V、未编译标志（加载期及 `AcquireVariant` 期双重拦截）、4 类畸形/错误版本/空 `binaryHash`/非法 hex JSON 清单，以及篡改清单 `binaryHash` 与已挂载包不匹配拦截，全部返回预期 `ErrorCode` 且 0 泄漏。
- **`SHADER-S4`（8 项跨后端误喂 + 缺变体严格拒绝/安全回退）**：覆盖 Vulkan 包/清单误喂 WebGL2、WebGL2 包/清单误喂 Vulkan、SPIR-V 伪装为 GLSL ES 3.00、GLSL ES 3.00 伪装为 SPIR-V、WebGL2 喂入 `Compute` 阶段（Tier 0 红线）及混合后端清单全拒收；验证 `StrictFail` 下缺失变体返回 `NotFound`，`FallbackToVerified` 下缺失变体安全回退至已校验变体并准确计数 `variantMisses`/`fallbackHits`。
- **`SHADER-S5`（重复加载去重、设备丢失与 25 轮全生命周期压测）**：重复挂载同包返回 `AlreadyExists`、跨包冲突 `variantKey` 返回 `DuplicateKey`；20 次重复 `AcquireVariant` 仅创建 1 次句柄、19 次缓存命中返回同句柄；25 轮 Vulkan/WebGL2 交替挂载→预热→二次缓存命中→清空重建→彻底释放（`created=400, destroyed=400`）及 `SimulateDeviceLost` 拒载后退出，`liveResources=0`、`HeapAllocator::ActiveCount()=0`、LSan 0 泄漏。

### 3.4 根工程受影响测试、离线工具单测与仓级门禁

- 根工程 Native 受影响测试（隔离构建目录 `C:/AA/.temp/NovaEngine/p0-shader-runtime/root_native`）：`ctest -R "(rhi|render|foundation)"` **7/7 Passed**（`nova_foundation_tests`、`nova_rhi_tests`、`nova_rhi_purity_probe`、`nova_render_core_tests`、`nova_render_core_purity_probe`、`nova_renderer_2d_tests`、`nova_renderer_2d_purity_probe`）。
- 离线工具单测：`tools/shader_compiler` **13/13 OK**；`tools/project_builder` **19/19 OK**。
- 仓级门禁：`python -B scripts/check_docs.py`（`OK 125 documents, 7 PRDs, 15 ADRs, 6 specs, 36 requirements, 36 scenarios, 36 tasks, 12 experiments, 410 execution units`）与 `python -B -m unittest discover -s scripts -p "test_*.py"`（**48/48 OK**）均退出 0。
