# E04 专项证据：二维同纹理合批（≤5 Draw）与真实 GPU 字体/精灵/粒子混排回读

> **2026-12-15 直接索引绘制复测状态**　下表及图像结果属于历史运行 `run-hp5y1r4q`。该批次将丝带拖尾的 24 个顶点按 66 个索引展开后调用非索引绘制。现已改为直接上传顶点与索引，新的二维混排路径待 Vulkan 和 WebGL2 硬件复测。下方旧像素成绩仅用于对照。

| 项目 | 记录 |
| --- | --- |
| 身份 | 2026-12-15；运行号 `run-hp5y1r4q`（验证器产出）；执行者 `e04-gpu`；复核人待 `@verifier` 独立复核；关联 `E04`、`DRAW-01..06`、`CAN-01..04`、`BATCH-01..09`、`FONT-01..05`、`FX-01..05`；前次记录：[engine/rendering/renderer_2d/evidence.md](../../engine/rendering/renderer_2d/evidence.md)、[tests/vfx2d/evidence.md](../vfx2d/evidence.md) |
| 预登记 | **专项 A**：同纹理 1K/10K/20K/50K 与 4 图集（`≤K=4`）合批须 ≤5 Draw calls，并精确归因 12 图集/4 槽位及全部断批原因；Native x64 与 Emscripten wasm32 计数与 `orderHash` 逐位一致，Foundation 0 泄漏。**专项 B**：在真实 RTX 2070 Vulkan 1.3（启用 `VK_LAYER_KHRONOS_validation` 与同步验证，0 错 0 警 0 同步风险 0 泄漏）与真实 Headless Chrome 158 WebGL2（0 GL 错、真实 `WEBGL_lose_context` 恢复）渲染 256×256 混排帧（2D 多纹理精灵 + `DynamicGlyphAtlas` `R8Unorm` 脏区上传中英文字形/缺字豆腐块 + `VfxSystem` 丝带拖尾与 SubUV 粒子 + 硬件 Scissor 裁剪内嵌粒子）及 1,000 同纹理单 Draw 精灵帧；首次捕获前锁定跨端判据 `maxChannel <= 0`、`pixels <= 0`（全图 65,536 像素无裁边），恢复前后逐字节 0 差。 |
| 构建 | 写入仅限新建目录 `tests/render2d_gpu/`；父仓库 `C:/AA/tools` 基线 `339b0396f23a4b65b6634369a35c7524168d9f9b`；隔离工具链 `C:/AA/.temp/NovaEngine/TASK-008-03/toolchain`（MinGW GCC `15.1.0`、Emscripten `3.1.41-git 71634e03`、CMake `3.27.0-rc4`、Ninja `1.13.2`、Slang `2026.24`、Vulkan SDK `1.4.363.1`、SPIRV-Tools `v2026.4-0-gef96ed76`、SPIRV-Cross `vulkan-sdk-1.4.363.0`、VMA `3.0.1` SHA-256 `087975b663fb5e5c0fd0ff9aac7f9fd5a0fada72f8d1f65b6bd8fcfd3a388359`、Python `3.11.0`、Pillow `10.4.0`）；编译选项 `-std=c++20 -O2 -Wall -Wextra -Werror -fno-exceptions -fno-rtti -ffp-contract=off`。 |
| 环境 | Windows x64；GPU：NVIDIA GeForce RTX 2070，驱动 `621.24`（Vulkan 驱动值 `2605056000`，请求 Vulkan 1.3 + dynamicRendering + synchronization2 + timelineSemaphore）；浏览器：Headless Chrome `158.0.8127.108`，WebGL 2.0（OpenGL ES 3.0 Chromium），`ANGLE (NVIDIA, NVIDIA GeForce RTX 2070 (0x00001F02) Direct3D11 vs_5_0 ps_5_0, D3D11)`；DPR 1；桌面离线本地实测（不含移动/微信真机）。 |
| 证据 | 归档目录 `C:/AA/.temp/NovaEngine/render2d_gpu/gpu-20261215/run-hp5y1r4q/`（含 `report.json`、`metrics.json`、`shaders.json`、`commands.json`、`chrome-command.json`、`browser.json`、`vulkan.log`、`vk-{mixed,same_tex_1k,restored}.png`、`gl-{mixed,same_tex_1k,restored}.png`、原始 `.rgba`）。 |
| 判定 | **通过（桌面 RTX 2070 Vulkan 1.3 + Chrome 158 WebGL2 本地闭环）**。专项 A 同纹理 1K–50K 实测 `1–2 Draw`（≤5）、12 图集/4 槽位断批 100% 归因于 `TextureSlotsFull`；专项 B 三幅 256×256 真实硬件回读双端 **0 像素差 / 0 通道差**；ADR-0012 自有零 STL、0 内存泄漏。移动 GPU 与微信真机仍按原有真机边界单独留缺口。 |
| 复核 | 复现命令见下节；待 `@verifier` 独立执行并核对产物、哈希与 0 泄漏。 |

---

## 1. 复现命令

在 `C:/AA/tools/GameEngine` 下使用 PowerShell 执行（构建与捕获日志全部写入 `C:/AA/.temp/NovaEngine/render2d_gpu/`）：

```powershell
$env:PATH = (($env:PATH -split ';' | Where-Object { $_ -notmatch '^F:' }) -join ';')
$env:NOVA_TOOLCHAIN_ROOT = 'C:/AA/.temp/NovaEngine/TASK-008-03/toolchain'
$env:PYTHONDONTWRITEBYTECODE = '1'
python -B tests/render2d_gpu/verify.py --output C:/AA/.temp/NovaEngine/render2d_gpu/gpu-20261215
python scripts/check_docs.py
python -B -m unittest discover -s scripts -p "test_*.py"
```

---

## 2. 专项 A：同纹理合批（≤5 Draw）与 12 图集/4 槽位断批归因

通过真实 `nova::render::Graphics2D` + `nova::render::Batcher2D` + `SelectTextureSlotVariant`（验证可用 6 槽下从 `{1,2,4,8}` 选中 `K=4`）+ `rhi::NullDevice` 在 **Native x64 (`g++ 15.1.0`)** 与 **Emscripten wasm32 (`em++ 3.1.41` / Chrome 158)** 双端执行 12 组用例。双端全部 12 组实测 Draw 数、断批直方图与 `LastOrderHash` 逐位完全一致，测试结束后 `HeapAllocator` 均为 `leaks=0 bytes=0 invalid=0`。

| 用例 | 精灵数 | 图集数 | 槽数 `K` | 上传环 | 实际 Draw | 批次 / 分块 | 精确断批归因 | `orderHash` (x64 = wasm32) | 判定 |
| --- | ---: | ---: | ---: | ---: | ---: | :---: | --- | --- | :---: |
| `same_tex_1k_4m` | 1,000 | 1 | 4 | 4 MiB | **1** | `1 / 1` | `FirstBatch=1`，其余全 0 | `d8f3c0fafbc9d7e3` | PASS (≤5) |
| `same_tex_10k_4m` | 10,000 | 1 | 4 | 4 MiB | **1** | `1 / 1` | `FirstBatch=1`，其余全 0 | `a218cec0dbe28f6c` | PASS (≤5) |
| `same_tex_20k_4m` | 20,000 | 1 | 4 | 4 MiB | **1** | `1 / 1` | `FirstBatch=1`，其余全 0 | `c452e3b6b2ed786d` | PASS (≤5) |
| `same_tex_50k_4m` | 50,000 | 1 | 4 | 4 MiB | **1** | `1 / 1` | `FirstBatch=1`，其余全 0 | `88ce06d2fcb2068b` | PASS (≤5) |
| `same_tex_50k_2m` | 50,000 | 1 | 4 | 2 MiB | **2** | `2 / 2` | `FirstBatch=1` + `UploadChunk=1`（`2.4 MB > 2 MiB`） | `88ce06d2fcb2068b` | PASS (≤5) |
| `atlas4_k4_20k_4m` | 20,000 | 4 | 4 | 4 MiB | **1** | `1 / 1` | 4 图集全部合入 4 槽位，`TextureSlotsFull=0` | `c452e3b6b2ed786d` | PASS (≤5) |
| `atlas4_k4_50k_4m` | 50,000 | 4 | 4 | 4 MiB | **1** | `1 / 1` | 4 图集全部合入 4 槽位，`TextureSlotsFull=0` | `88ce06d2fcb2068b` | PASS (≤5) |
| `atlas4_k4_50k_2m` | 50,000 | 4 | 4 | 2 MiB | **2** | `2 / 2` | `FirstBatch=1` + `UploadChunk=1`，`TextureSlotsFull=0` | `88ce06d2fcb2068b` | PASS (≤5) |
| `atlas12_k4_1k_bench` | 1,000 | 12 | 4 | 4 MiB | 148 | `148 / 1` | `FirstBatch=1` + `TextureSlotsFull=147`（保画序禁止跨纹理重排） | `60a8d568e2c98342` | 归因闭环 |
| `atlas12_k4_20k_bench` | 20,000 | 12 | 4 | 4 MiB | 1,024 | `1024 / 1` | `FirstBatch=1` + `TextureSlotsFull=1023`（1024 深度桶严格保序） | `438ed7906e1aaccd` | 归因闭环 |
| `atlas12_k4_50k_bench` | 50,000 | 12 | 4 | 4 MiB | 1,024 | `1024 / 1` | `FirstBatch=1` + `TextureSlotsFull=1023`（1024 深度桶严格保序） | `ef3b82e8d781dfbe` | 归因闭环 |
| `break_matrix_same_tex` | 14 | 5 | 4 | 4 MiB | 10 | `10 / 1` | 单因隔离：`FirstBatch/Pipeline/Material/Sampler/Blend/Clip/VertexLayout/GroupBoundary/TextureSlotsFull/CanvasOrViewport` 各恰好 `1` | `af5d25ca7ce151c2` | PASS |

**归因结论**：同纹理 1K–50K 及 `≤K` 多图集（4 图集/4 槽位）均稳定收敛至 **1–2 Draw calls（≤5）**，50K 仅在默认 2 MiB 上传环上限触发 1 次 `UploadChunk` 分块；而 `12 图集 / 4 槽位` 基准在开启严格 `TransparentDepthBackToFront` 保序时，每批最多容纳 4 张图集，遇到第 5 张图集必然触发 `TextureSlotsFull` 封批（全部额外 Draw 100% 归因于 `TextureSlotsFull`，其余断批原因为 0），并非合批器缺陷。同时，专项 B 的 `same_tex_1k` 场景在真实 RTX 2070 Vulkan 1.3 与 Chrome 158 WebGL2 硬件上实测 **1,000 同纹理精灵 = 1 次真实硬件 `Draw(6, 1000, 0, 0)`**，像素回读双端 0 差。

---

## 3. 专项 B：真实 GPU 离屏精灵/字体/粒子混排双端回读

同一帧场景经真实引擎模块 `CanvasComposer`（`WorldCanvas` order=0 + `ScreenCanvas` order=100）、`Graphics2D`、`Batcher2D`、`DynamicGlyphAtlas`（`DesktopGlyphRasterizer`，`128×128 Format::R8Unorm` 经 `FlushDirtyUploads` 脏矩形上传真实 GPU 纹理）、`VfxSystem`（`CanvasQuadOutput2D` + `CanvasTrailOutput2D`，12 固定步确定性推进，双端一致指纹 `c7aa523e0680500f`）组织与合批，按 `Batcher2D::Batches()` 1:1 提交至真实 RTX 2070 Vulkan 1.3 与 Headless Chrome 158 WebGL2 执行离屏渲染并同步回读 256×256 RGBA8 帧缓冲。

### 3.1 跨后端像素比对与语义探针（左上角坐标，全图 65,536 像素）

| 捕获图像 | 分辨率 | 硬件 Draw 与资产摘要 | 双端共同观测探针 / 覆盖像素 | 最大通道差 | 不同像素数 |
| --- | :---: | --- | --- | ---: | ---: |
| `mixed` | 256×256 | `items=52`, `batches=6`, `gpuDraws=6` (`5 instanced + 1 trail mesh`), `instances=51`, `verts=24`, `indices=66`, `glyphDirty=1`, `glyphCount=11`, `vfxFp=c7aa523e0680500f`, `orderHash=859c434ee6a12e3d` | 背景 `(4,4)=(20,28,41,255)`；图集 A 棋盘 `(20,20)=(220,48,56,255)` / `(32,20)=(248,200,48,255)`；同批槽位 1 图集 B 边框 `(82,20)=(255,176,32,255)` / 十字 `(104,40)=(240,64,208,255)`；半透交叠 `(56,56)=(109,109,119,255)`；旋转精灵 `(196,44)=(48,104,240,255)`；VFX2D 丝带拖尾 `908 px`；VFX2D 世界粒子 `1,401 px`；HUD 面板 `(14,236)=(18,30,51,255)`；`DynamicGlyphAtlas` ASCII `"Nova2D"` `566 px`、CJK `"字体"` `511 px`、缺字豆腐块 `76 px`、叠世界文字 `"字A"` `200 px`；硬件 Scissor 裁剪内 `(160,114)=(192,48,144,255)` + 内嵌屏幕粒子 `440 px`、裁剪外 `(148,120)`/`(238,120)` 保持精确背景 `(20,28,41,255)` | **0** | **0** |
| `same_tex_1k` | 256×256 | `items=1000`, `batches=1`, `gpuDraws=1`（单次 `Draw(6, 1000)` 渲染 40×25 精灵阵列）, `orderHash=8fcc039db071117d` | 40×25 同纹理精灵前景精确覆盖 `40,000 px`，与背景间隙清晰无误 | **0** | **0** |
| `restored` | 256×256 | Vulkan 关闭设备并重建重绘 `mixed`；WebGL2 触发真实 `WEBGL_lose_context` + `restoreContext()` 后重绘 `mixed` | Vulkan 与 WebGL2 各自恢复前后均 **0 像素差**，双端恢复图互比 **0 像素差** | **0** | **0** |

### 3.2 后端生命周期、验证层、实时反射与纯净度

- **RTX 2070 Vulkan 1.3**：初始与重建两次会话均启用 `VK_LAYER_KHRONOS_validation` 与同步验证（`dynamicRendering=1 synchronization2=1 timelineSemaphore=1 validation=1`），分别创建 4 / 2 条管线、记录 40 / 29 次图像屏障；两次销毁后 `errors=0 warnings=0 hazards=0 allocations=0 blocks=0`，每次捕获后 `live=0 pending=0`，Foundation `leaks=0 bytes=0 invalid=0`。
- **Headless Chrome 158 WebGL2**：真实 `ANGLE NVIDIA GeForce RTX 2070 Direct3D11`，实收事件 `["webglcontextlost", "webglcontextrestored"]`，`epoch` 与 `contextGeneration` 递进，旧句柄返回 `CrossContext`，两阶段 `glErrors=0`，最终 `glError=0`、`lost=false`、`live=0 pending=0`（×3）、`leaks=0 bytes=0 invalid=0`。`harness.html` 现场反射全部 13 次硬件绘制（11 次 `quad2d`：5 个 `GL_FLOAT_VEC4` 属性 + 4 个 `GL_SAMPLER_2D` 单元 `0..3`，含 1 次 `instances=1000` 单 Draw；2 次 `mesh2d`：2 个 `GL_FLOAT_VEC4` 属性 + 1 个 `GL_SAMPLER_2D` 单元 `0`），与离线 SPIR-V 反射 100% 匹配。
- **ADR-0012 边界**：
  - 4 个自有 C++ 源/头与 2 份生成着色器头全部通过零 STL 静态扫描；
  - `batch_audit.hpp`、`render2d_gpu_scene.hpp` 在剔除后端头路径后于 `g++` 与 `em++` 独立 `-H -fsyntax-only` 编译通过，无 Vulkan/GL/Win32 泄漏；
  - `nm -C` 扫描对象与本地静态库确认 0 STL 容器符号；链接图确认链接 `libnova_renderer_2d.a`、`libnova_vfx.a`、`libnova_render2d_gpu_glyph.a` 及对应 `libnova_rhi_{vulkan,webgl2}.a`；
  - 产物摘要：原生 `render2d_gpu.exe` `3,909,727 B`（SHA-256 `c806ebe11f5c84f31cb73c9b90922b3d43bf7e4ed631af6e5d3e677228807a69`），WASM `render2d_gpu.wasm` `427,150 B`（SHA-256 `b761a5776c36b0220e2244ebc6becfc7776d252d28487e1269246b14df7f5dc7`）；

### 3.3 着色器 SHA-256（Slang 2026.24 → SPIR-V 1.3 → GLSL ES 300）

| 文件或阶段 | Slang 源或 SPIR-V 1.3 | GLSL ES 300 |
| --- | --- | --- |
| `quad2d.slang` | `aedf3cf75d05780b5db7092811e194285697b2739ea87cbe9b7232b4e07623e9` | — |
| `quad2d.vert` | `b4a2983108b6a6ce3fb503885db6401a7b5d0f94b3ea5fa5f52708054daaea3f` | `2da9fe3cfb7d806eac3fd844777e37f376173694f9c030cae0dc04d5bbba54fe` |
| `quad2d.frag` | `4225f19ae36198761605483ee4f8236bd630bfd528214e1dedaa85175215bece` | `24de1ed99b322ab1fd1951eb75050396752654a97ce6c69eb054d2b315582d84` |
| `mesh2d.slang` | `62926ba2ca0733aa2ce183511783986367695be8ba95298081508c394f8c9b31` | — |
| `mesh2d.vert` | `578d6fba773f551465597f3540fe2df2276ad2153731de91a652994a77292d1e` | `532076d0dff545154d7d6261b862ed6adcf4332811406a295418e78f9251fe02` |
| `mesh2d.frag` | `3744e6981d5597e515645e57d4d44c4e38c323677bc378ea39d7d30f566e812e` | `cb8b43ada9225efa868710a42db559089349cd26de5025fb65be03a872585241` |

---

## 4. 实测发现的既有 RHI 硬件边界

1. **RHI 整数顶点属性跨端差异**：当前`VulkanDevice` 将 `VertexFormat::Uint8x4`/`Uint32` 映射为 `VK_FORMAT_R8G8B8A8_UINT`/`VK_FORMAT_R32_UINT`（着色器须为整数输入），而`WebGL2Device` 对全部顶点格式调用 `glVertexAttribPointer`（非 `glVertexAttribIPointer`）。本套件在 CPU 与 `Batcher2D` 阶段完整使用规范 48B `Instance2D` 与 20B `Vertex2D`，在硬件上传桥接层转换为双端一致的 `Float32x4` 流（保留 `texSlot`、`shapeType`、`colorRGBA` 与 UV 语义）。
2. **WebGL2 索引缓冲历史反例。** 旧版缓冲首次绑定 `GL_ARRAY_BUFFER` 后，`run-6_hcrkcz` 的 `glDrawElementsInstanced` 返回 `GL_INVALID_OPERATION 0x0502`。后续 `run-hp5y1r4q` 展开顶点绕过此问题，其 `browser.json` 两次拖尾均记录 `kind=instanced`。独立的 [RHI 记录](../rhi/evidence.md) 覆盖修复后的索引缓冲与上下文恢复。
3. **非 1:1 缩放下最近邻采样半整数边界差异**：早期 `run-78yp09vr` 使用 48×48 精灵最近邻采样 64×64 图集与 5×8 精灵采样 32×32 块时，像素中心恰好落在整数纹素边界（如 `64 * 4.5 / 48 = 6.0`），Vulkan `floor(t)` 与 WebGL2 翻转后 `N - 1 - floor(N - t)` 产生 1 纹素平局取舍差异（`mixed` 105 像素、`same_tex_1k` 1,148 像素）。调整图集瓦片尺寸与绘制尺寸为 1:1 像素对齐（96×96 四瓦片 / 48×48 图集 B / 5×8 纹素采样窗）后，`run-hp5y1r4q` 全图双端精确归零（0 通道差、0 不同像素）。
4. **验证范围边界**：本套证据覆盖 Windows RTX 2070 Vulkan 1.3 与 Headless Chrome 158 WebGL2 桌面硬件；字体栅格化使用引擎内置确定性 `DesktopGlyphRasterizer` + `DynamicGlyphAtlas`（未接入 RmlUi 完整 DOM 引擎或微信真机系统字体 Canvas 2D），移动 GPU 与微信真机像素验收仍待物理真机补测。

### 跟进验证范围

- [混排场景](render2d_gpu_scene.hpp) 直接消费 `Batcher2D::MergedVertices()` 和 `MergedIndices16()`。顶点转换为测试着色器所需的浮点布局，每个顶点转换一次。拖尾批次采用相对索引，按 `firstVertex` 和 `firstElement` 设置字节偏移。仅支持该场景的内部 Uint16 网格，遇到外部缓冲或其他索引格式明确失败。夹具自行配置绑定组和编码命令，尚未覆盖 `Batcher2D::SubmitToDevice` 的整套上传环。
- [验证器](verify.py) 要求两端的混排帧和恢复帧各含 24 个上传顶点、66 个索引、一次封存的 `DrawIndexed`。WebGL2 现场采集绑定状态、类型、偏移和恢复阶段。原有 1K 单次实例绘制、图像比较、着色器反射、设备恢复及释放检查保留。
- 本轮只做轻量复核。MinGW 和 Emscripten 使用原批次的生成着色器头与包含路径，两个入口均通过 `-fsyntax-only`。日志见 `C:/AA/.temp/NovaEngine/fix1215/rhi/indexed_2d/run-3w7vq9x9/`。Node 语法检查及自有源码扫描通过。旧批次实际数组绘制记录被拒绝，合成索引记录通过，七种单字段错误均被拒绝。可用 `python -B -m unittest discover -s tests/render2d_gpu -p "test_indexed.py" -v` 重跑判定逻辑。硬件复测按 §1 执行。
