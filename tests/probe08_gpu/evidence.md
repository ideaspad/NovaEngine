# PROBE-08 正式游戏真实 GPU 截帧互证实验记录

关联规范：[M4 实施任务 PROBE-08](../../specs/005-m4/work.md) · [本地 AI Probe 规范](../../docs/ai-probe.md) · [ADR-0012 零 STL 边界](../../docs/adr/0012-stl-boundary.md)

## 1. 身份与范围

| 项目 | 实测记录 |
| --- | --- |
| 日期 / 运行号 | `2026-12-15` · `run-67x8losg` |
| 工作项 / 专项 | `PROBE-08`（正式游戏真实 GPU 截帧互证，含 P0-4 `tools/qa_cli/qa_core/session.py` 真实硬件捕获源关联校验） |
| 写入范围 | `engine/ai_probe/`、`tools/qa_cli/`、`tests/probe08_gpu/`（零修改 `templates/`、`engine/rendering/`） |
| 仓外临时目录 | `C:/AA/.temp/NovaEngine/m4_probe08/`（汇总：`C:/AA/.temp/NovaEngine/m4_probe08/run-67x8losg/probe08_summary.json`） |
| 目标硬件与运行时 | **Windows x64**：NVIDIA GeForce RTX 2070（驱动 `621.24` / Vulkan `driver=2605056000`），Vulkan 1.3 + Validation Layers；**Web wasm32**：HeadlessChrome `158.0.0.0`，WebGL 2.0（`ANGLE (NVIDIA, NVIDIA GeForce RTX 2070 (0x00001F02) Direct3D11 vs_5_0 ps_5_0, D3D11)`），隔离 Chrome profile 与随机本地端口 `0` |
| 工具链与依赖锁 | `NOVA_TOOLCHAIN_ROOT=C:/AA/.temp/NovaEngine/TASK-008-03/toolchain`（MinGW GCC `15.1.0`、Emscripten `3.1.41` + 隔离 `EM_CACHE`、Ninja `1.13.2`、CMake `3.27.0-rc4`）、Node `v26.8.1`、RmlUi 6.1 锁定源码 `C:/AA/.temp/NovaEngine/deps/rmlui-58c75153`、Vulkan SDK `1.4.363.1`、Slang `2026.24` |

## 2. 架构扩展与零 STL / Shipping 边界

1. **`engine/ai_probe/`**（保持严格 2 头文件 + 3 实现单元、`links.txt == nova_scripting;nova_input`、零平台/图形头文件包含、零 STL）：
   - 新增 `CaptureSource`（明确区分 `None` / `SoftwareOffscreen` / `GpuVulkan` / `GpuWebGL2` / `GpuMetal` / `GpuD3D12` / `GpuGles3`）、`GpuCaptureRequest` 与硬件读回回调接口 `GpuCaptureSource`；
   - 扩展 `Pixels`、`Frame` 与 `Config::gpuCapture`（尾追默认成员，100% 保持既有 `tests/blind` 与 `tests/authoring` 兼容）；
   - `LocalProbe::CaptureFrameGpu` / `CompleteGpuFrame` 在提交瞬间冻结 `sessionId`、`worldEpoch`、`worldKey`、`bundleDigest`、`simTick`、`inputSeq`、`domVersion`、`deviceEpoch` 与单调递增 `submittedFrameId`，完成时严格核验硬件读回来源、设备代次与提交帧信封；
   - 保持 `NOVA_SHIPPING=1` 编译拒载 `nova::probe::LocalProbe`（Native/WASM 双端负例编译验证通过）且 `nova_shipping` 链接图零 `libnova_ai_probe.a` 残留。
2. **`tools/qa_cli/`**：
   - `qa_core/session.py` 新增 `HARDWARE_GPU_SOURCES`、`validate_gpu_capture_record()`、`verify_gpu_capture_session()`、`run_gpu_capture_verification()`，拒绝软件光栅来源/软件适配器（SwiftShader/llvmpipe/WARP）、旧设备代次、缺读回/损坏 PNG/SHA-256 不一致及跨会话/跨局拼接，同时保持无 GPU 后端的 `headless`/`offscreen` 路径与既有 CLI 拒载契约 0 回归；
   - `nova_qa.py` 新增 `verify-gpu-capture` 子命令；`qa_core/runner.py` 与 `qa_core/pipeline.py` 优先识别 `NOVA_TOOLCHAIN_ROOT`。
3. **ADR-0012 与符号审计**：
   - 静态扫描 8 个自有 C++ 文件（`engine/ai_probe/*.{hpp,cpp}` 与 `tests/probe08_gpu/*.{hpp,cpp}`）0 违规；
   - `nm -C` 审计 Native 与 WASM 目标文件及 `libnova_ai_probe.a`，0 禁用 STL 容器符号。

## 3. 离线着色器与双端硬件实测结果

- 离线着色器：`tests/probe08_gpu/shaders/probe_quad.slang`（SHA-256 `a3de07bff03d3a51fa17c30d061cda2072d4233883399d477322c9689da4113b`）经 `slangc -> spirv_1_3 -> spirv-val --target-env vulkan1.3 -> spirv-cross --es --version 300` 编译验证：
  - `probe_quad.vert`：SPIR-V `c1736a4363568b1ee3ec8e6f9d46208f49bc915c487fd55e95f3b32a8ae57316` · GLSL ES 300 `556b75ded73854a7400072ec81a7c28fd834828de4714fd928370d8086883d12`
  - `probe_quad.frag`：SPIR-V `7e763efb9ecc1791c17e0cbd5a890f3320a4b9286296caf1ea0f24562f3908a8` · GLSL ES 300 `959f84e6cc74f4df9827206c23b9fac78a45cc0b70f601677cde7e4c1faa42ab`
- **RTX 2070 Vulkan 1.3**（`captureSource="gpu_vulkan"`、`gpuReadback=true`、`sessionId=90801`、`worldEpoch=1`、`deviceEpoch=1`）：
  - `VK-01 NVIDIA GeForce RTX 2070 driver=2605056000 graphics+present=0 dynamicRendering=1 synchronization2=1 timelineSemaphore=1 validation=1`
  - `validation=1 errors=0 warnings=0 hazards=0 allocations=0 blocks=0 pipelines=1 barriers=24`
  - `live=0 pending=0`、`leaks=0 bytes=0 invalid=0`、`PASS PROBE08_VULKAN`
- **Chrome 158 WebGL2**（`captureSource="gpu_webgl2"`、`gpuReadback=true`、`sessionId=90801`、`worldEpoch=1`、`deviceEpoch=1`）：
  - `renderer`: `ANGLE (NVIDIA, NVIDIA GeForce RTX 2070 (0x00001F02) Direct3D11 vs_5_0 ps_5_0, D3D11)`
  - `glErrors=0 epoch=1 generation=1`、`lost=false`、`live=0 pending=0`、`leaks=0 bytes=0 invalid=0`、`PASS PROBE08_WEBGL2`

### 3.1 同一会话三帧全链路互证表（Vulkan 1.3 与 Chrome WebGL2 逐像素 0 差异）

| 帧序 | `gpuFrameId` | `simTick` | `inputSeq` | RmlUi `domVersion` | 权威得分 | RmlUi `#score` 布局框 | RmlUi `#hit` 命中盒 | 实测像素互证（背景 / 得分条内 / 得分条外 / 按钮中心 / 角色） | RGBA8 PNG SHA-256（Vulkan == WebGL2，`maxChannel=0, diffPixels=0`） |
| --- | ---: | ---: | ---: | ---: | ---: | --- | --- | --- | --- |
| Frame 1（初始） | `1` | `0` | `0` | `1` | `0` | `[16, 16, 40, 28]` | `[24, 184, 120, 44]` | `(20,28,41)` / `(245,190,45)` / `(20,28,41)` / `(32,130,235)` / `(48,200,235)` | `e189c6e7a6655fd3b2042d129a6bc777c3e944478d1776b1c8de5817f6dd6ad4` |
| Frame 2（点击 `#hit` +10，提交后先步进至 tick=2 再完成读回） | `2` | `1` | `4` | `3` | `10` | `[16, 16, 80, 28]` | `[24, 184, 120, 44]` | `(20,28,41)` / `(245,190,45)` / `(20,28,41)` / `(220,240,255)` / `(48,200,235)` | `262a8dd048e02c7f09b624052f59e72d69924848430e6dd783a118ee9455b9a0` |
| Frame 3（热更 `+20` 规则再点 `#hit`） | `3` | `3` | `6` | `5` | `30` | `[16, 16, 160, 28]` | `[24, 184, 120, 44]` | `(20,28,41)` / `(245,190,45)` / `(20,28,41)` / `(220,240,255)` / `(64,224,128)` | `675bec000561520060cb7ff12dd4bfc092830fe6b3c2590279640bcde88dd9ec` |

注：Frame 2 在 `CaptureFrameGpu` 提交后刻意执行了一次 `StepHeadless(1)`（世界推进到 `tick=2`），随后调用 `CompleteGpuFrame` 仍严格关联并校验提交时刻冻结的 `simTick=1`、`inputSeq=4`、`domVersion=3` 与对应像素，证实不会误用读回完成时的最新状态配图。

## 4. 四大反例拒收实测（C++ 进程内 12 项 + `tools/qa_cli` 6 项）

| 反例类别 | C++ `LocalProbe` 进程内实测（Vulkan & WebGL2 一致） | `tools/qa_cli verify-gpu-capture` 实测 | 判定 |
| --- | --- | --- | --- |
| 1. 软件帧拒收 | 仅接软件 `Readback*` 调 `CaptureFrameGpu` → `UnsupportedPlatform (12)`；源报 `SoftwareOffscreen` → `UnsupportedPlatform (12)`；Poll 伪造软件帧 → `UnsupportedPlatform (12)` | `neg_software_frame`（`software_offscreen` / `gpuReadback=false` / SwiftShader）→ `rc=2`, `UnsupportedPlatform`, `software_frame_rejected` | 通过 |
| 2. 旧设备代次拒收 | 截帧在途期间设备代次递增 → `DeviceLost (13)` 且自动取消在途任务；Poll 返回旧代次 → `DeviceLost (13)` | `neg_stale_device_epoch` → `rc=2`, `DeviceLost`, `stale_device_epoch_rejected` | 通过 |
| 3. 缺读回拒收 | `SupportsReadback()==false` → `UnsupportedPlatform (12)`；Poll 返回空 RGBA → `InvalidArgument (1)` | `neg_missing_readback`（`pixels=null`）→ `rc=2`, `UnsupportedPlatform`, `missing_gpu_readback_rejected` | 通过 |
| 4. 跨局/跨会话拼接与错配拒收 | 截帧后 `ResetWithSeed` 旧票据 → `InvalidHandle (7)` 且自动取消；篡改 `sessionId` / `worldEpoch` → `CrossContext (22)`；篡改 `domVersion` / `simTick` → `VersionMismatch (9)` | `neg_cross_session_splice` & `neg_cross_match_epoch` → `rc=2`, `CrossContext`, `cross_session_splice_rejected`；`neg_dom_snapshot_mismatch` → `rc=2`, `VersionMismatch`, `scene_snapshot_correlation_mismatch` | 通过 |

## 5. 回归复跑与门禁结果

| 回归项 | 实跑命令 | 结果 |
| --- | --- | --- |
| PROBE-08 真实 GPU 互证 | `python -B tests/probe08_gpu/verify.py --output C:/AA/.temp/NovaEngine/m4_probe08` | **PASS**（exit 0；Vulkan 1.3 + Chrome WebGL2 双端 0 像素差，0 验证错，0 泄漏） |
| `tools/qa_cli` 单测 | `python -B -m unittest tools/qa_cli/test_qa_cli.py -v` | **14/14 OK**（exit 0；含新增 PROBE-08 正反例） |
| `tests/blind` 双端 + VM 回归 | `python -B tests/blind/verify.py --output C:/AA/.temp/NovaEngine/m4_probe08/regress_blind` | **PASS**（exit 0；`PROBE-01..07`、`BLIND-01..03`、`Shipping disabled`、`headers=2 x targets=2`、0 回归） |
| `tests/authoring` QA-01..03 双端回归 | `$env:NOVA_TOOLCHAIN_ROOT="C:/AA/.temp/NovaEngine/TASK-008-03/toolchain"; $env:EM_CACHE="C:/AA/.temp/NovaEngine/m4_probe08/em_cache_authoring"; python -B tests/authoring/verify.py --output C:/AA/.temp/NovaEngine/m4_probe08/regress_authoring` | **PASS**（exit 0；`checks=43/43 failures=0`，0 回归） |

## 6. 边界与缺口说明

- 本记录证明桌面 Windows RTX 2070 Vulkan 1.3（`source="gpu_vulkan"`）与桌面 Chrome 158 WebGL2（`source="gpu_webgl2"`）的真实 GPU 截帧互证与四类反例拒收闭环。
- 移动真机（Android GLES3 / Vulkan、iOS Metal、微信/抖音小游戏客户端）上的 GPU 读回未在本批次执行，不外推至移动/小游戏真机结论；实际屏幕呈现时间戳（present timing）按 `docs/ai-probe.md` 边界由独立呈现时序测试测量。
