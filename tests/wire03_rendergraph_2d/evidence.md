# SPEC-009 `WIRE-03` 专项证据：正式 3-Pass RenderGraph 多通道帧图（离屏采样、透明裁剪与中文 UI 合成 + 漏声明提交前拒载）

| 项目 | 记录 |
| --- | --- |
| 身份 | 2026-12-16；运行号 `run-pgg88nxa`；执行者 `spec009-wire03`；复核人待 `@verifier` 独立复核；关联 [specs/009-industrial/work.md](../../specs/009-industrial/work.md) `WIRE-03`、[docs/renderer-2d.md](../../docs/renderer-2d.md) §4–§6、[ADR-0012](../../docs/adr/0012-stl-boundary.md)；前次基线：[tests/check01_batcher_gpu/evidence.md](../check01_batcher_gpu/evidence.md) |
| 预登记 | 在真实 RTX 2070 Vulkan 1.3（启用 `VK_LAYER_KHRONOS_validation` 与同步验证，`errors=0 warnings=0 hazards=0 allocations=0 blocks=0 live=0 pending=0 leaks=0`）与真实 Headless Chrome 158 WebGL2（ANGLE D3D11 RTX 2070，`glErrors=0 live=0 pending=0 leaks=0`）上，通过正式 `nova::render::RenderPipeline`（`PassSlot` 排序、`IRenderPass::DescribeUses`、`ResourceStateTracker` 三轴屏障编译与 `UsageCoversRecord` 核验）调度 3 个真实 Pass：① `SceneOffscreenPass`（`World2DTransparent`，声明写 `scene_rt`，经 `Graphics2D` + `Batcher2D::SubmitToDevice` 绘制精灵与透明图元）；② `CompositeScissorPass`（`PostProcess`，声明采样读 `scene_rt`、写 `final_rt`，采样离屏目标并叠加硬件 `Scissor` 透明裁剪区域）；③ `UiOverlayPass`（`ScreenCanvasUI`，声明 `ColorAttachmentLoad` 读写 `final_rt`，通过真实 RmlUi 6.1 `UiSystem` 将中文 HUD 几何经 `Graphics2D` + `Batcher2D::SubmitToDevice` 合成至 `final_rt`）。冻结门禁：显式输出 `scene_rt`（`ColorAttachment->ShaderReadOnly`）与 `final_rt`（`ColorAttachment->ColorAttachment`）依赖边且 `barriers > 0`；4 组反例（漏报 `scene_rt` 写、漏报 `scene_rt` 读、漏报 `final_rt` 读写、读未初始化 `scene_rt`）在提交 GPU 前严格拒载（`submits=0 gpuCommands=0 writeBuffers=0 ringUsed=0 leaks=0`）；同会话补齐声明重试与对照帧 **0 像素差**，Vulkan 1.3 vs Chrome 158 WebGL2 全图 256×256 **0 通道差 / 0 像素差**。 |
| 构建 | 仅新建 [tests/wire03_rendergraph_2d/](CMakeLists.txt)（零修改 `engine/`、`tools/`、根 `CMakeLists.txt`、`docs/`、`specs/`）；隔离工具链 `C:/AA/.temp/NovaEngine/TASK-008-03/toolchain`（MinGW GCC `15.1.0`、Emscripten `3.1.41-git 71634e03`、CMake `3.27.0-rc4`、Ninja `1.13.2`、Slang `2026.24`、Vulkan SDK `1.4.363.1`、SPIRV-Tools `v2026.4-0-gef96ed76`、SPIRV-Cross `vulkan-sdk-1.4.363.0`、VMA `3.0.1` SHA-256 `087975b663fb5e5c0fd0ff9aac7f9fd5a0fada72f8d1f65b6bd8fcfd3a388359`、Python `3.11.0`、Pillow `10.4.0`）；锁定零补丁 RmlUi 6.1 `rmlui-58c75153`（`RMLUI_FONT_ENGINE=none`、`SVG=OFF`、`LOTTIE=OFF`、`THIRDPARTY_CONTAINERS=OFF`）；隔离 `EM_CACHE=C:/AA/.temp/NovaEngine/spec009_wire03/em_cache`；编译选项 `-std=c++20 -O2 -Wall -Wextra -Werror -fno-exceptions -fno-rtti -ffp-contract=off`。 |
| 环境 | Windows x64；GPU：NVIDIA GeForce RTX 2070，驱动 `621.24`（Vulkan 1.3 + `dynamicRendering=1` + `synchronization2=1` + `timelineSemaphore=1` + `validation=1`）；浏览器：Headless Chrome `158.0.8127.108`，`WebGL 2.0 (OpenGL ES 3.0 Chromium)`，`ANGLE (NVIDIA, NVIDIA GeForce RTX 2070 (0x00001F02) Direct3D11 vs_5_0 ps_5_0, D3D11)`；独立 `--user-data-dir` 与 `port 0` 本地 HTTP；桌面真机实测（不外推至移动/微信真机）。 |
| 证据 | 归档目录 `C:/AA/.temp/NovaEngine/spec009_wire03/run-pgg88nxa/`（含 `report.json`、`shaders.json`、`commands.json`、`chrome-command.json`、`browser.json`、`vulkan.log`、`vk-{reference,retry}.png`、`gl-{reference,retry}.png` 及原始 `.rgba`）。 |
| 判定 | **通过（RTX 2070 Vulkan 1.3 + Chrome 158 WebGL2 双硬件后端 `WIRE-03` 完整闭环）**。3-Pass RenderGraph 按 `World2DTransparent -> PostProcess -> ScreenCanvasUI` 顺序执行，显式输出 2 条核心依赖边与完整屏障（首帧 `barriers=16`：`8` 图像 + `8` 缓冲；重试帧 `barriers=4`：`4` 图像）；RmlUi 6.1 中文 HUD（`"中文帧图 · 得分 128"`）实绘 `1,036 px` 中文字形；全部 4 组漏声明/未初始化反例均在提交 GPU 前拒载（`submits=0 gpuCommands=0 writeBuffers=0 ringUsed=0`）；同会话补齐声明重试与对照帧及双端全图比对全部 **`maxChannel=0, pixels=0`**；ADR-0012 自有零 STL、`live=0 pending=0`、`leaks=0 bytes=0 invalid=0`。 |
| 复核 | 复现命令见 §1；待 `@verifier` 独立重跑并核对 `report.json`、产物哈希与 0 泄漏。 |

---

## 1. 复现命令

在 `C:/AA/tools/GameEngine` 下使用 PowerShell 执行（全部临时构建、隔离 `EM_CACHE`、Chrome profile 与产出均位于 `C:/AA/.temp/NovaEngine/spec009_wire03/`）：

```powershell
$env:NOVA_TOOLCHAIN_ROOT = 'C:/AA/.temp/NovaEngine/TASK-008-03/toolchain'
$env:PYTHONDONTWRITEBYTECODE = '1'
python -B tests/wire03_rendergraph_2d/verify.py --output C:/AA/.temp/NovaEngine/spec009_wire03
python -B scripts/check_docs.py
python -B -m unittest discover -s scripts -p "test_*.py"
```

---

## 2. 编译产物、着色器与 ADR-0012 纯度审计

- Native `wire03_rendergraph_2d.exe`：`4,566,450 B`，SHA-256 `ac60295b6517c6e9e527539dad0ecde1b494b87191c312430344c7958db7306a`（链接图确认真实链接 `libnova_render_core.a`、`libnova_renderer_2d.a`、`libnova_ui.a`、`librmlui.a`、`libnova_rhi_vulkan.a`）。
- Web `wire03_rendergraph_2d.wasm`：`1,364,903 B`，SHA-256 `f34ef8070bd61d643434327aa7c6c35d8fc318cb3f743c475c337b77b858da44`（链接图确认真实链接 `libnova_render_core.a`、`libnova_renderer_2d.a`、`libnova_ui.a`、`librmlui.a`、`libnova_rhi_webgl2.a`）。
- 着色器（[quad2d.slang](shaders/quad2d.slang) SHA-256 `4f303c292ed9e44a...`、[mesh2d.slang](shaders/mesh2d.slang) SHA-256 `7d4b5556623b5063...`）：离线 Slang -> SPIR-V 1.3 经 `spirv-val --target-env vulkan1.3` 与 `spirv-cross --reflect` 核验；WebGL2 路径启用 `-DFLIP_UV=1` + `--fixup-clipspace` 转译 GLSL ES 300。
- ADR-0012 审计：自有源码（[wire03_scene.hpp](wire03_scene.hpp)、[wire03_vulkan_main.cpp](wire03_vulkan_main.cpp)、[wire03_webgl2_main.cpp](wire03_webgl2_main.cpp)、生成 `gpu_shaders.hpp`）0 `std::` / 0 `Rml::`；双端 `wire03_scene.hpp` `-H -fsyntax-only` 头文件追踪 0 后端 SDK / 0 RmlUi / 0 STL 容器头泄漏；`nm -C` 与 `llvm-nm -C` 目标文件 0 STL 容器符号。

---

## 3. 真实 3-Pass RenderGraph 调度、依赖边与硬件诊断

3 个 `IRenderPass` 故意按乱序（`Pass3 -> Pass1 -> Pass2`）注册至 `nova::render::RenderPipeline`，由调度器按 `PassSlot` 稳定排序为 `World2DTransparent -> PostProcess -> ScreenCanvasUI` 执行：

| 阶段 / 后端 | `executedPasses` | 显式资源依赖边 | RenderGraph 编译屏障（总/图/缓冲） | GPU 提交 / 命令 / Pass / Draw / Scissor | 硬件诊断与泄漏 |
| --- | ---: | --- | --- | --- | --- |
| Vulkan `reference` | `3` | `SceneOffscreenPass->CompositeScissorPass (scene_rt: ColorAttachment->ShaderReadOnly)`；`CompositeScissorPass->UiOverlayPass (final_rt: ColorAttachment->ColorAttachment)` | `16`（`8` / `8`） | `1` / `48` / `3` / `8` / `4`（批次 `3+3+2`） | `vk_diag errors=0 warnings=0 hazards=0 allocations=0 blocks=0 pipelines=3 imageBarriers=46 bufferBarriers=40`；`live=0 pending=0`；`leaks=0 bytes=0 invalid=0` |
| Vulkan `retry` | `3` | 同上（2 条显式边全部命中） | `4`（`4` / `0`） | `1` / `48` / `3` / `8` / `4`（批次 `3+3+2`） | 同会话复测，同上 0 错误 / 0 危害 / 0 泄漏 |
| WebGL2 `reference` | `3` | 同上（2 条显式边全部命中） | `16`（`8` / `8`） | `1` / `48` / `3` / `8` / `4`（批次 `3+3+2`） | `glErrors=0 lost=False`；`drawSummary: total=16 (indexed=10, instanced=6, scissored=4 @ [28,32,80,80], arrays=0)`；`live=0 pending=0`；`leaks=0 bytes=0 invalid=0` |
| WebGL2 `retry` | `3` | 同上（2 条显式边全部命中） | `4`（`4` / `0`） | `1` / `48` / `3` / `8` / `4`（批次 `3+3+2`） | 同会话复测，同上 0 错误 / 0 泄漏 |

- **Pass 3 真实中文 RmlUi 6.1 HUD**（`"中文帧图 · 得分 128"`，双端一致）：`draws=2`, `g2dSubmissions=2`, `verts=44`, `indices=66`, `glyphsRasterized=10`, `uiBatches=2`（HUD 面板背景纹理 + 动态中文 RmlUi 字形纹理，通过 `PremultipliedAlpha` + `LoadOp::Load` 合成到 `final_rt`）。

---

## 4. 反例：漏声明提交前严格拒载与同会话补齐重试

在同一 GPU 会话中构造 4 组缺失资源声明/未初始化读取图，均在调用任何 GPU `Submit` 或 `WriteBuffer` 之前由 `RenderPipeline` 拦截并调用 `tracker.AbortSubmission()` + `encoder.Abort()` 回滚：

| 反例名称 | 注入缺陷 | 拒载状态与错误码 | 定位失败通道 `failedPass` | `aborted` | `submits` / `gpuCommands` / `writeBuffers` / `ringUsed` | 备注 |
| --- | --- | --- | --- | ---: | --- | --- |
| `neg_omit_scene_rt_write` | Pass 1 省略 `ColorAttachmentClear(scene_rt)` | `rejected=1`, `InvalidState(8)` | `SceneOffscreenPass` | `1` | `0 / 0 / 0 / 0` | Vulkan & WebGL2 一致 |
| `neg_omit_scene_rt_read` | Pass 2 省略 `SampledTextureRead(scene_rt)` | `rejected=1`, `InvalidState(8)` | `CompositeScissorPass` | `1` | `0 / 0 / 0 / 0` | Vulkan & WebGL2 一致 |
| `neg_omit_final_rt_rw` | Pass 3 省略 `ColorAttachmentLoad(final_rt)` | `rejected=1`, `InvalidState(8)` | `UiOverlayPass` | `1` | `0 / 0 / 0 / 0` | Vulkan & WebGL2 一致 |
| `neg_uninit_scene_rt_read` | Pass 2 读未写入的 `uninitSceneRtTex` | `rejected=1`, `InvalidState(8)` | `CompositeScissorPass` | `1` | `0 / 0 / 0 / 0` | `p2ExecDelta=0`（编译同步阶段 `EndScope` 直接拒载，未进入 `Execute`） |

随后在同一会话中恢复完整声明重建提交 `retry` 帧，回读像素与 `reference` 对照帧逐字节一致（`memcmp == 0`）。

---

## 5. 双端与重试回读像素比对及探针

### 5.1 全图 256×256 RGBA8 像素比对

| 比对组 | `maxChannel` | `pixels` | 结论 |
| --- | ---: | ---: | --- |
| `reference_vk_vs_gl`（Vulkan 1.3 vs Chrome 158 WebGL2 对照帧） | `0` | `0` | PASS |
| `retry_vk_vs_gl`（Vulkan 1.3 vs Chrome 158 WebGL2 补齐重试帧） | `0` | `0` | PASS |
| `vk_reference_vs_retry`（Vulkan 1.3 对照帧 vs 同会话补齐重试帧） | `0` | `0` | PASS |
| `gl_reference_vs_retry`（Chrome 158 WebGL2 对照帧 vs 同会话补齐重试帧） | `0` | `0` | PASS |

### 5.2 三通道像素探针（4 幅回读图像探针值完全一致）

| 通道验证项 | 探针坐标 / 范围 | 实测 RGBA / 计数 | 语义验证 |
| --- | --- | --- | --- |
| Pass 1 离屏清屏经 Pass 2 1:1 采样 | `(4, 4)` | `(18, 26, 44, 255)` | 离屏 `scene_rt` 写入并完整传递至 `final_rt` |
| Pass 1 透明徽章镂空与混合 | `(52, 40)` / `(64, 52)` / `(170, 44)` | `(248, 200, 48, 255)` / `(157, 50, 147, 255)` / `(163, 109, 135, 255)` | `alpha=0` 镂空保底、`alpha=160` 十字与珊瑚红半透明混合 |
| Pass 2 离屏裁切画中画采样 | `(156, 148)` | `(220, 48, 56, 255)` | 非全屏 UV 裁切采样 `scene_rt` 准确还原深红棋盘格 |
| Pass 2 硬件 Scissor `[28..108)×[144..224)` 四边外侧 | `(24,180)` / `(112,180)` / `(68,140)` / `(68,228)` | 全部 `(24, 156, 168, 255)` | 透明叠加与青色字形严格裁剪，四边外侧 0 溢出 |
| Pass 2 硬件 Scissor 内部叠加 | `(38, 168)` / `(50, 176)` | `(136, 122, 105, 255)` / `(108, 227, 238, 255)` | 裁剪区内透明混合 + `scene_rt` 回显 + 青色字形可见 |
| Pass 3 中文 RmlUi 6.1 HUD 合成 | `(16, 92)` 及 `[18..238)×[92..124)` | 面板 `(17, 26, 51, 255)`；金色中文字形 `1,036 px` | `LoadOp::Load` + `PremultipliedAlpha` 真实中文 HUD 合成清晰无损 |

---

## 6. 缺口与边界说明

- 本套件面向桌面双硬件后端（RTX 2070 Vulkan 1.3 + Headless Chrome 158 WebGL2 ANGLE D3D11），使用确定性 `DesktopGlyphRasterizer` 验证跨后端 0 像素差；不外推至 Android OpenGL ES 3.0 / 微信小游戏真机与系统字体栅格器差异。
- `Batcher2D::SubmitToDevice` 内部自建临时 `CommandEncoder`；本套件通过 `GraphEncoderDevice` 在 `IRenderPass::Execute` 中将其已编码指令无损重放至 `RenderPipeline` 的共享 `CommandEncoder` 并暂存缓冲写入，直至全图资源声明与屏障校验全部通过后方执行唯一一次真实 GPU 提交，不修改 `engine/` 源码。
