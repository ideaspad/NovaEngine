# M5 `CHECK-01` 专项证据：正式 `Batcher2D::SubmitToDevice` 双端硬件索引合批回读与反例拒载

| 项目 | 记录 |
| --- | --- |
| 身份 | 2026-12-15；运行号 `run-8jdvf72m`（验证器产出）；执行者 `m5-check01-batcher`；复核人待 `@verifier` 独立复核；关联 `CHECK-01`、`BATCH-01..07`、`DRAW-02..03`、`CAN-04`；前次基线：[tests/render2d_gpu/evidence.md](../render2d_gpu/evidence.md)、[engine/rendering/renderer_2d/evidence.md](../../engine/rendering/renderer_2d/evidence.md)、[tests/rhi/evidence.md](../rhi/evidence.md) |
| 预登记 | 在真实 RTX 2070 Vulkan 1.3（启用 `VK_LAYER_KHRONOS_validation` 与同步验证，0 错 0 警 0 同步风险 0 泄漏）与真实 Headless Chrome 158 WebGL2（`glError=0`、真实 `WEBGL_lose_context` 丢损/恢复）上，**严格经由正式 `Batcher2D::Compile` + `Batcher2D::SubmitToDevice`** 直接提交规范 48B `Instance2D`（`Uint8x4` + `Uint32` + `SV_VulkanVertexID`/`gl_VertexID`）与 20B `Vertex2D`（`Uint8x4`）流，执行双纹理（图集 A `96×96` + 透明字形/徽标图集 B `96×48`）索引混排、透明混合、硬件 Scissor 裁剪及设备重建前后 256×256 RGBA8 回读。冻结门禁：跨端与重建前后全部 `maxChannel <= 0`、`pixels <= 0`（65,536 像素无裁边）；单帧实测硬件 `DrawIndexed == 6`（4× Uint16 + 2× Uint32）+ `Draw == 2`（含 K=2 双纹理槽位混排）；10 项绑定/旧代次反例与主机侧绕过/展开门禁全部拒载且 `submits=0 ringUsed=0`。 |
| 构建 | 新建 [tests/check01_batcher_gpu/](CMakeLists.txt)；最小化修复 [engine/rendering/rhi/backends/webgl2/](../../engine/rendering/rhi/backends/webgl2/webgl2_commands.cpp)（反射 `GL_ACTIVE_ATTRIBUTES` 对整数着色器属性调用 `glVertexAttribIPointer`，保留浮点属性兼容）与 [engine/rendering/renderer_2d/batcher2d.{hpp,cpp}](../../engine/rendering/renderer_2d/batcher2d.cpp)（`SubmitToDevice` 写 `UploadRing` 前预检 `colorTarget`/`depthTarget` 及所需 GPU 缓冲句柄，并记录 `instancedDrawsEncoded`/`indexedDrawsEncoded`）；隔离工具链 `C:/AA/.temp/NovaEngine/TASK-008-03/toolchain`（MinGW GCC `15.1.0`、Emscripten `3.1.41-git 71634e03`、CMake `3.27.0-rc4`、Ninja `1.13.2`、Slang `2026.24`、Vulkan SDK `1.4.363.1`、SPIRV-Tools `v2026.4-0-gef96ed76`、SPIRV-Cross `vulkan-sdk-1.4.363.0`、VMA `3.0.1` SHA-256 `087975b663fb5e5c0fd0ff9aac7f9fd5a0fada72f8d1f65b6bd8fcfd3a388359`、Python `3.11.0`、Pillow `10.4.0`）；隔离 `EM_CACHE=C:/AA/.temp/NovaEngine/m5_check01/em_cache`；编译开关 `-std=c++20 -O2 -Wall -Wextra -Werror -fno-exceptions -fno-rtti -ffp-contract=off`。 |
| 环境 | Windows x64；GPU：NVIDIA GeForce RTX 2070，驱动 `621.24`（Vulkan 1.3 + dynamicRendering + synchronization2 + timelineSemaphore）；浏览器：Headless Chrome `158.0.8127.108`，WebGL 2.0（OpenGL ES 3.0 Chromium），`ANGLE (NVIDIA, NVIDIA GeForce RTX 2070 (0x00001F02) Direct3D11 vs_5_0 ps_5_0, D3D11)`；独立 `--user-data-dir` 与 `port 0` 本地 HTTP；桌面离线实测（不含移动/微信真机）。 |
| 证据 | 归档目录 `C:/AA/.temp/NovaEngine/m5_check01/run-8jdvf72m/`（含 `report.json`、`shaders.json`、`commands.json`、`chrome-command.json`、`browser.json`、`vulkan.log`、`vk-{initial,restored}.png`、`gl-{initial,restored}.png`、原始 `.rgba`）；零回归归档 `C:/AA/.temp/NovaEngine/m5_check01/reg_{renderer2d,render2d_gpu,rhi}/`。 |
| 判定 | **通过（桌面 RTX 2070 Vulkan 1.3 + Chrome 158 WebGL2 正式 `Batcher2D::SubmitToDevice` 闭环）**。双端严格走 `Batcher2D::SubmitToDevice`，每帧实测 `6` 次硬件 `DrawIndexed`（4× Uint16 + 2× Uint32）与 `2` 次实例 `Draw`，初始/重建/跨端 4 组比对全部 **0 通道差 / 0 像素差**；10 项硬件反例与 6 项门禁单测全部拒载；3 套关联回归验证全部 0 回归；ADR-0012 自有零 STL、0 Foundation 泄漏、0 RHI 泄漏。 |
| 复核 | 复现命令见 §1；待 `@verifier` 独立执行并核对 `report.json`、产物哈希与 0 泄漏。 |

---

## 1. 复现命令

在 `C:/AA/tools/GameEngine` 下使用 PowerShell 执行（全部临时构建、隔离 `EM_CACHE`、Chrome profile 与产物均位于 `C:/AA/.temp/NovaEngine/m5_check01/`）：

```powershell
$env:PATH = (($env:PATH -split ';' | Where-Object { $_ -notmatch '^F:' }) -join ';')
$env:NOVA_TOOLCHAIN_ROOT = 'C:/AA/.temp/NovaEngine/TASK-008-03/toolchain'
$env:PYTHONDONTWRITEBYTECODE = '1'
python -B -m unittest discover -s tests/check01_batcher_gpu -p "test_*.py" -v
python -B tests/check01_batcher_gpu/verify.py --output C:/AA/.temp/NovaEngine/m5_check01
python -B scripts/check_docs.py
python -B -m unittest discover -s scripts -p "test_*.py"
```

---

## 2. 实测发现并最小化修复的两个真实引擎缺陷

1. **WebGL2 整数顶点属性绑定缺陷（`engine/rendering/rhi/backends/webgl2/`）**：
   - 规范 `MakeInstance2DVertexLayout`（48B `Instance2D`：`Uint8x4` colorRGBA @ loc 2 + `Uint32` packedFlags @ loc 3）与 `MakeVertex2DVertexLayout`（20B `Vertex2D`：`Uint8x4` colorRGBA @ loc 1）在 Vulkan 1.3 下映射为 `VK_FORMAT_R8G8B8A8_UINT` / `VK_FORMAT_R32_UINT`，对应同源 Slang→SPIR-V 1.3→GLSL ES 300 的整数输入 `uvec4` / `uint`。
   - 原 `webgl2_commands.cpp` 对全部属性一律调用 `glVertexAttribPointer`，无法绑定 WebGL2 整数顶点属性（且 `tests/render2d_gpu` 此前被迫在 CPU 侧拆转为 64B/32B 浮点流绕过）。
   - 修复：在 `webgl2_device.cpp::ReflectProgram` 中反射 `GL_ACTIVE_ATTRIBUTES` 记录 `GlPipelineEntry::integerAttribMask`；`webgl2_commands.cpp::ExecuteWebGL2Draw` 对整数着色器属性校验整数 `VertexFormat` 并调用 `glVertexAttribIPointer`，对浮点属性保持 `glVertexAttribPointer` 零破坏兼容。
2. **`Batcher2D::SubmitToDevice` 旧设备缓冲句柄写前泄漏 `UploadRing`（`engine/rendering/renderer_2d/batcher2d.{hpp,cpp}`）**：
   - 实测 `run-gnfamf8f` 在 Chrome WebGL2 恢复后运行 `neg_old_epoch_index_buffer` 时捕获真实缺陷：`SubmitToDevice` 在写完 `instanceGpuBuffer`（192 B）与 `meshVertexGpuBuffer`（560 B）后才遇到旧代次 `meshIndex16GpuBuffer` 报 `CrossContext(22)`，导致 `UploadRing` 残留 `752 B`（`ringUsed=752`）。
   - 修复：在 `Batcher2D::SubmitToDevice` 触碰 `UploadRing` 前统一预检 `colorTarget`、`depthTarget`（若有效）及批次实际所需的全部顶点/索引/实例/外部 GPU 缓冲句柄；并在 `BatchSubmitResult` 增量暴露 `instancedDrawsEncoded` 与 `indexedDrawsEncoded`。修复后 `run-8jdvf72m` 全部 10 项反例均为 `submits=0 ringUsed=0`。

---

## 3. 正式 `Batcher2D::SubmitToDevice` 双端硬件实测结果（`run-8jdvf72m`）

同一 256×256 场景严格经由 `Graphics2D` → `Batcher2D::Compile` → `Batcher2D::SubmitToDevice` 提交（由 `SubmitAuditDevice` 透传审计真实 `CommandBuffer`，并由 `verify.py` 静态确认 `check01_scene.hpp` 无手工 `Draw`/`DrawIndexed`/`BeginRenderPass` 绕过）。

| 批次 | 通道 / 索引格式 | 纹理与状态 | 几何规模 | 硬件调用 |
| :---: | --- | --- | --- | --- |
| 0 | `IndexedMesh20B` / `Uint16` | Atlas A（2 个独立网格合并并做基顶点索引重定位） | 8 verts / 12 indices | `DrawIndexed(12, 1)` |
| 1 | `IndexedMesh20B` / `Uint16` | Atlas B 透明徽标（含 `alpha=0` 镂空、`alpha=128/160` 半透叠批 0） | 4 verts / 6 indices | `DrawIndexed(6, 1)` |
| 2 | `InstancedQuad48B` / `K=2` | Atlas A（槽 0）+ Atlas B `"M5"` 字形（槽 1）A/B/A 同批混排 + 半透 | 3 instances（`SV_VulkanVertexID`） | `Draw(6, 3)` |
| 3 | `IndexedMesh20B` / `Uint16` | Atlas A 超界网格，硬件 Scissor `[24..108, 148..220)` | 4 verts / 6 indices | `DrawIndexed(6, 1)` |
| 4 | `IndexedMesh20B` / `Uint16` | Atlas B 透明徽标，同硬件 Scissor 裁剪叠批 3 | 4 verts / 6 indices | `DrawIndexed(6, 1)` |
| 5 | `InstancedQuad48B` | Atlas B 青色字形，同硬件 Scissor 裁剪右/下边界 | 1 instance | `Draw(6, 1)` |
| 6 | `IndexedMesh20B` / `Uint32` | `PopClipRect` 恢复全屏 Scissor 后 Atlas A 网格 | 4 verts / 6 uint32 indices | `DrawIndexed(6, 1)` |
| 7 | `IndexedMesh20B` / `Uint32` | Atlas B 亮绿字形透明叠批 6 | 4 verts / 6 uint32 indices | `DrawIndexed(6, 1)` |

### 3.1 跨端像素比对、硬件命令审计与关键语义探针

| 维度 | RTX 2070 Vulkan 1.3 (`--validation`) | Chrome 158 WebGL2 (`ANGLE RTX 2070 D3D11`) | 判定 |
| --- | --- | --- | :---: |
| `SubmitToDevice` 审计（初始 / 重建） | `epoch=1 -> 2`, `chunks=1`, `submitCalls=1`, `batches=8`, `drawCalls=8`, `instDraws=2`, `indexedDraws=6`, `proxyDrawIndexed=6`, `proxySetIdx=6`, `idx16Draws=4`, `idx32Draws=2`, `scissorSets=3`, `verts=28`, `indices=42`, `uploadBytes=860`, `orderHash=88531c77138bdcf1` | 完全一致：`epoch=1 -> 2`（`generation=1 -> 2`），`proxyDrawIndexed=6`, `idx16Draws=4`, `idx32Draws=2`, `uploadBytes=860`, `orderHash=88531c77138bdcf1`；现场拦截 `16` 次 GL 绘制（`12` 次 `drawElementsInstanced` `indexBound=true` 含 `0x1403`×8 与 `0x1405`×4 + `4` 次 `drawArraysInstanced`，`0` 次 `drawArrays`），属性反射精确匹配 `vec4/vec2/uvec4(0x8DC8)/uint(0x1405)/vec4` 与 `vec2/uvec4(0x8DC8)/vec2` 及硬件 Scissor `[24,36,84,72]` | PASS |
| 跨端 & 重建像素差（65,536 像素全图） | `vk-initial` vs `vk-restored`: **`maxChannel=0, pixels=0`** | `gl-initial` vs `gl-restored`: **`maxChannel=0, pixels=0`**；`vk-initial` vs `gl-initial`: **`0 / 0`**；`vk-restored` vs `gl-restored`: **`0 / 0`** | PASS |
| 关键像素探针（四图逐像素完全一致） | 背景 `(4,4)=(20,28,41,255)`；批 0 合并重定位 `(20,20)=(220,48,56,255)` / `(40,96)=(120,248,96,255)`；批 1 金边 `(42,34)=(255,176,32,255)` / `alpha=0` 镂空保底 `(52,44)=(248,200,48,255)` / 透明混合 `(62,56)=(233,58,151,255)` & `(74,44)=(58,34,101,255)`；批 2 K=2 槽 0 `(124,20)=(48,104,240,255)` / 槽 1 字形 `(150,40)=(255,240,96,255)` / 半透 `(196,20)=(145,41,50,255)`；裁剪内 `(30,206)=(112,232,255,255)` / `(50,174)=(233,58,151,255)` / `(78,196)=(96,248,255,255)`；裁剪四边外 `(20,180)`/`(110,180)`/`(60,144)`/`(60,224)` 全精确保持 `(20,28,41,255)`；批 6/7 `PopClipRect` 后 Uint32 `(156,160)=(48,104,240,255)` / `(174,180)=(120,248,96,255)` | 同左（四图探针 JSON 逐项全等） | PASS |
| 验证层 / GL 错误 / 泄漏 | 两次会话均 `errors=0 warnings=0 hazards=0 allocations=0 blocks=0 pipelines=2 barriers=14`，`live=0 pending=0`（×2），`leaks=0 bytes=0 invalid=0` | `events=["webglcontextlost","webglcontextrestored"]`，`glError=0`，`glErrors=0`（×2），`lost=false`，`live=0 pending=0`（×2），`leaks=0 bytes=0 invalid=0` | PASS |

### 3.2 10 项硬件反例与 6 项门禁单测（全部拒载且 `submits=0 ringUsed=0`）

| 反例名称 | 故障注入 | Vulkan 1.3 实测 | Chrome WebGL2 实测 |
| --- | --- | --- | --- |
| `neg_empty_bindings` | 空 `BatchBindings2D` | `rejected=1 code=1 (InvalidArgument) submits=0 ringUsed=0` | `rejected=1 code=1 submits=0 ringUsed=0` |
| `neg_wrong_binding_count` | 绑定条数少于批次数 | `rejected=1 code=1 submits=0 ringUsed=0` | `rejected=1 code=1 submits=0 ringUsed=0` |
| `neg_missing_texture_slot` | 1 纹理布局绑定至 K=2 批次 | `rejected=1 code=1 submits=0 ringUsed=0` | `rejected=1 code=1 submits=0 ringUsed=0` |
| `neg_wrong_binding_type` | UBO 绑定组绑定至纹理批次 | `rejected=1 code=1 submits=0 ringUsed=0` | `rejected=1 code=1 submits=0 ringUsed=0` |
| `neg_swapped_texture_slots` | `[AtlasB, AtlasA]` 错序槽位 | `rejected=1 code=1 submits=0 ringUsed=0` | `rejected=1 code=1 submits=0 ringUsed=0` |
| `neg_wrong_sampler` | `linearSampler` 错配 `nearestSampler` | `rejected=1 code=1 submits=0 ringUsed=0` | `rejected=1 code=1 submits=0 ringUsed=0` |
| `neg_old_epoch_color_target` | 旧设备代次 `colorTarget` | `rejected=1 code=22 (CrossContext) submits=0 ringUsed=0` | `rejected=1 code=22 submits=0 ringUsed=0` |
| `neg_old_epoch_bind_group` | 旧设备代次 `BindGroupHandle` | `rejected=1 code=22 submits=0 ringUsed=0` | `rejected=1 code=22 submits=0 ringUsed=0` |
| `neg_old_epoch_index_buffer` | 旧设备代次 `meshIndex16GpuBuffer` | `rejected=1 code=22 submits=0 ringUsed=0` | `rejected=1 code=22 submits=0 ringUsed=0` |
| `neg_old_epoch_compiled_frame` | 重建前整帧 `Graphics2D` + `Batcher2D` + 句柄 | `rejected=1 code=22 submits=0 ringUsed=0` | `rejected=1 code=22 submits=0 ringUsed=0` |

另经 `python -B -m unittest discover -s tests/check01_batcher_gpu -p "test_*.py" -v`（6/6 OK）验证：`verify.py` 门禁精确拒载无 `SubmitToDevice` 手工绕过、CPU 索引展开（`kind="instanced"`/`proxyDrawIndexed=0`）、重建未换代、反例未拒载或 `ringUsed>0` 及错误 Scissor 盒。

---

## 4. 纯净度、产物摘要与零回归验证

- **ADR-0012 零 STL 与头纯净度**：自有源码与生成着色器头 0 STL 违规；`check01_scene.hpp` 剔除后端路径后在 `g++ 15.1.0` 与 `em++ 3.1.41` 独立 `-H -fsyntax-only` 通过（0 Vulkan/GL/Win32 泄漏）；`nm -C` 确认 0 STL 容器符号；链接图真实链接 `libnova_renderer_2d.a` 与 `libnova_rhi_{vulkan,webgl2}.a`。
- **制品与着色器 SHA-256**：
  - Native `check01_batcher_gpu.exe`：`3,493,683 B`，SHA-256 `e78c8f96048d0fdddea9a1dec9d1c4529550686f16cdfba7600133b733f25707`
  - WASM `check01_batcher_gpu.wasm`：`337,720 B`，SHA-256 `1cf67bb565ac51a880efd8ef3ebd005e78b68078081d0b0445c25f0bd4aae576`
  - `quad2d.slang`：`0843f45cd22b6dcda3ecee959a672101fd45034dfc47cca84bdca005d1fe457a`（`vert` SPV `1d0c44a6...` / GLSL `b42fd1ab...`；`frag` SPV `8519f8dc...` / GLSL `5819748e...`）
  - `mesh2d.slang`：`c30adb12ec97e5a343967ec74f2fe8537da9b76f3582cf1a4aea880dd97cc56c`（`vert` SPV `79ce5436...` / GLSL `aba3bf71...`；`frag` SPV `3744e698...` / GLSL `cb8b43ad...`）
- **关联回归复跑（全部 0 回归，均退出 0）**：
  - `python -B engine/rendering/renderer_2d/verify.py --output C:/AA/.temp/NovaEngine/m5_check01/reg_renderer2d`：`RESULT PASS`（Native x64 & Emscripten wasm32 双端 `cases=19, checks=394,847, failures=0`，输出逐位一致，6/6 独立头编译通过）；
  - `python -B tests/render2d_gpu/verify.py --output C:/AA/.temp/NovaEngine/m5_check01/reg_render2d_gpu`：`PASS`（`mixed/same_tex_1k/restored` 双端均 `maxChannel=0, pixels=0`，直接索引丝带 `indexedDraws=1` 硬件复测闭环）；
  - `python -B tests/rhi/verify.py --output C:/AA/.temp/NovaEngine/m5_check01/reg_rhi`：`RESULT PASS`（Null + Vulkan 1.3 + Chrome 158 WebGL2 `CONF-01..05` 全过，含 Uint16/Uint32 索引绘制、上下文丢失恢复与验证层负例门禁）。
- **边界说明**：本报告覆盖 Windows x64 桌面 RTX 2070 Vulkan 1.3 与 Headless Chrome 158 WebGL2（ANGLE D3D11）；移动 GPU 与微信真机像素验收仍按原真机边界单独留证。
