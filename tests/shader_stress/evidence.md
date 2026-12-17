# P0-4 · 着色器编译器边界与压力回归证据

> **当前范围**　压力矩阵保留 Canvas、UI、SDF、Compute、深层包含和跨前端对照，当前预期 36 个模块，其中 32 份 ES 300、16 个链接对。以下为范围调整前的历史批次。旧计数、摘要和签收仅对原批次有效，当前版本尚待完整复跑。

2026-12-15，关联 `P0-4`、`TASK-003-01`、`FR-003-01`、`TEST-003-01`、`E03`、`ADR-0008`。工作目录 `c:/AA/tools/GameEngine`，写入范围严格限定为新建目录 `tests/shader_stress/`（零修改 `tools/shader_compiler/`），所有临时产物位于 `C:/AA/.temp/NovaEngine/shader_stress/`。

- **执行者**：`@shader-stress`
- **独立复核人**：`@verifier-2`（待复核）
- **运行批次**：`run-6q8biflm`（报告：`C:/AA/.temp/NovaEngine/shader_stress/run-6q8biflm/report.json`，索引：`C:/AA/.temp/NovaEngine/shader_stress/latest.json`）
- **判定**：**通过（PASS）** — 44 模块（40 份 GLSL ES 300 + 4 份 Compute SPIR-V 1.3，20 对 Vertex+Fragment 实链校验）、2 次干净冷重建（规范序 vs 乱序+宏重排+异目录副本）129 个文件 SHA-256 逐字节一致、34 项边界/负例/防篡改精确拒载且零包污染、depth-10 叶头文件修改精准局部失效（2 misses / 42 hits）。

## 环境与锁定工具链

Windows 10 Pro x64（10.0.19045），Python 3.11.0，全程直连真实已安装工具链，无任何 Mock。

| 工具 / 动态库 | 版本 | SHA-256 |
| --- | --- | --- |
| `slangc.exe` | `2026.24` | `f15538b0a22bbbb7b71bab1309988addc71df1da16e927277115a1d99c06111f` |
| `slang-compiler.dll` | `2026.24` | `93cf39a39b7dd7003afd9c84e9402477d7c9aaab970543ddbbfe3acebbd891e7` |
| `spirv-val.exe` | `SPIRV-Tools v2026.4 v2026.4-0-gef96ed76` | `d1930e9772e19d0a7393a6c17cbbfc09959afa8ad87e37300391a4631e9aab68` |
| `spirv-cross.exe` | `vulkan-sdk-1.4.363.0` | `324a6ab6d8aa78fe976fa36a254a4523193d4b17cf8f6f8926b96a20ab6640dd` |
| `spirv-cross-c-shared.dll` | `vulkan-sdk-1.4.363.0` | `d4402b77ea4a8e7ec8d14c6789baa6836d4467e3dba14168c668fbd2c13f6f87` |
| `glslangValidator.exe` | `Glslang Version: 11:16.6.0` | `7ae115bb31f7e4ffb2862d40af05637dde9db2a770aebeb8366063c174c18430` |

## 复现命令

```powershell
$env:PYTHONDONTWRITEBYTECODE = '1'
python -B tests/shader_stress/verify.py --output C:/AA/.temp/NovaEngine/shader_stress
python -B -m unittest discover -s tools/shader_compiler -p "test_*.py"
python scripts/check_docs.py
python -B -m unittest discover -s scripts -p "test_*.py"
```

## 回归与边界覆盖总览

### 1. 历史矩阵中仍适用的条目

| 领域 / 套件 | 源码入口 | 模块数 | 实链对 / 目标 | 核心验证断言 |
| --- | --- | --- | --- | --- |
| 2D Canvas | `shaders/matrix/canvas2d.slang` | 10 | 5 对（含 `fbo` 表面） | `USE_ALPHA_CLIP` × `USE_PALETTE_TINT` × `USE_SECOND_SAMPLER` × `BLEND_MODE∈{0,1,2}`；5 份片元 SPIR-V 互异；`USE_PALETTE_TINT=1` 新增 Group 1 48B UBO；`USE_SECOND_SAMPLER=1` 产出 1 图 2 采样器（`[2,0]+[2,1]` unit 0 与 `[2,0]+[2,2]` unit 1）；`direct` vs `fbo` 顶点仅 `fbo` 执行一次 `gl_Position.y = -gl_Position.y;` |
| UI Panel | `shaders/matrix/ui_panel.slang` | 8 | 4 对 | `USE_ROUNDED_CORNERS` × `USE_NINE_SLICE` × `USE_CLIP_MASK` × `PREMULTIPLIED_ALPHA`；4 份片元 SPIR-V 互异；`USE_CLIP_MASK=1` 切换为 2 组采样器 |
| SDF / MSDF | `shaders/matrix/sdf_glyph.slang` | 8 | 4 对 | `SDF_OUTLINE∈{0,1}` × `SDF_SHADOW∈{0,1}` × `SDF_MULTICHANNEL∈{0,1}` 全 4 组排列；4 份片元 SPIR-V 互异 |
| Compute | `shaders/matrix/particle_sim.slang` | 4 | SPIR-V 1.3 Only | `WG_X∈{8,16,64}` × `USE_GRAVITY` × `USE_TURBULENCE` × `USE_READONLY_PARAMS`；反射 `workgroupSize==[WG_X,1,1]`、Group 0 `UniformBuffer`(32B, vis=4)、Group 3 `StorageBuffer`(vis=4)、`USE_READONLY_PARAMS=1` 新增 Group 2 `ReadOnlyStorageBuffer`(vis=4)；4 份 SPIR-V 互异 |
| 深层 Include | `shaders/deep/entry.slang` | 2 | 1 对 | 10 层传递 `#include`（跨 `sub1/sub2/sub3/sub3_alt/sub4` 与 `../` 回跳）+ `diamond_common.slang` 菱形 DAG + 行/块注释内诱饵 `#include` 屏蔽；`depDigests` 精确收录 13 个文件 SHA-256 |
| 跨前端对拍 | `shaders/parity/multi_group.{slang,vert,frag}` | 4 | 2 对 | 覆盖全部 4 组 BindGroup（0..3）+ 跨阶段共享 Group 0 `FrameUBO`(112B, vis=3) + 1 纹理 2 采样器；Slang 与 GLSL 450 顶点布局、4 组绑定字段及 ES 300 `pipeline_remap` 严格一致 |

另验证不同宏传入顺序与省略 `=1` 写法（`("BLEND_MODE=2","USE_ALPHA_CLIP",...)` vs `("USE_SECOND_SAMPLER=1",...,"USE_ALPHA_CLIP=1","BLEND_MODE=2")`）规范化后得到完全相同的 `Normalized` 请求与 `variantKey`。

### 2. Slang → SPIR-V → GLSL ES 300 跨端反射严格一致性

`verify.py` Phase 2 对全部 44 个产物独立执行核验（耗时 `8.12s`）：

- **SPIR-V 独立复验**：全部 44 份 `module.spv` 校验 SPIR-V 1.3 魔数与版本头（`0302230700030100`）、独立调用 `spirv-val --target-env vulkan1.1`、独立调用 `spirv-cross --reflect` 并逐项比对 `reflection.json` 的 `entry`、`stage`、`visibility`（vertex=1 / fragment=2 / compute=4）、`(group/set, binding)`、`type`、`count`、`blockSize`、`flattenedSlot`、compute `workgroupSize`、`layoutSha256` 与 `reflectionSha256`。
- **GLSL ES 300 与实链复验**：全部 40 份 `module.es` 校验 `#version 300 es` + `precision highp float/int`、零 `layout(... binding=...)`、零 `#extension`、顶点恰好 1 次 `gl_Position.z = 2.0 * gl_Position.z - gl_Position.w;`、`fbo` 顶点恰好 1 次 `gl_Position.y = -gl_Position.y;`、`backendBindingRemap` 与 SPIR-V 槽位 1 对 1 全覆盖且纹理单元 ≤ 16；对全部 **20 对 Vertex+Fragment** 独立运行 `glslangValidator -l -q`，解析活跃 `NovaBlock_{g}_{b}` 的 `size` 与活跃 `novaTex_{ig}_{ib}_{sg}_{sb}`，证实跨端 `set/binding/type/stage/size` 严格一致，跨阶段共享 `FrameUBO` 合并后 `visibility == 3`。
- **Slang vs GLSL 450 4 组绑定对拍**：`parity_slang` 与 `parity_glsl` 的 `vertexLayout`（location 0/1/2，offset 0/12/20，stride 36B）、Group 0..3（`FrameUBO` 112B、`PassUBO` 32B、`MaterialUBO` 32B、`ObjectUBO` 80B、`gMainTex`+双采样器）及 `pipeline_remap`（`NovaBlock_0_0..3_0` 与 `novaTex_2_1_2_2`/`novaTex_2_1_2_3`）完全一致（数组成员在 Slang 经 `reflection.py` 归一化为 `elementType="vec4"`，与 GLSL `type="vec4"` 一致）。

### 3. 乱序编译、两次干净冷重建确定性与深层依赖局部失效

- **Cold Build A**（`cold_a/`，规范顺序，根目录 `c:/AA/tools/GameEngine`，`88.19s`）：44 模块全冷编（0 cache hit），产出 129 个文件。
- **Cold Build B**（`cold_b/`，将全部源码复制到全新目录 `alt_checkout/`，使用固定种子 `SHUFFLE_SEED=20261215` 打乱请求顺序并随机重排每条请求的宏定义顺序，`90.94s`）：44 模块全冷编（0 cache hit）。
- **逐字节确定性核验**：`cold_a` 与 `cold_b` 全部 129 个文件相对路径及逐文件 SHA-256 **100% 一致**；全树无任何绝对路径泄漏（`ROOT` / `run` / `alt_checkout` 均 0 命中）；以逆序请求复跑 `cold_a` 达成 **44/44 热缓存全命中** 且树哈希不变。
- **深层 10 级叶头文件增量失效**（`10.79s`）：仅在 `alt_checkout` 修改第 10 层叶头文件 `shaders/deep/sub1/sub2/sub3_alt/sub4/lvl10_leaf.slang`（`kLeafScale = 1.0` → `2.0`），`load_variant(..., root=alt_checkout)` 立即以 `[stale]` 拒载并定位至该叶文件；全量重建仅触发 `stress_deep` 顶点+片元 **2 次 miss**，其余 **42 个无关变体 100% 命中缓存且记录逐字节不变**；`bind_variant` 拒绝旧 `reflectionSha256` 并接受新摘要。

### 4. 负例与边界拒载矩阵（共 34 项，全部 0 包污染、0 `.stage-*` 残留）

| 类别 | 数量 | 代表用例与实测诊断 |
| --- | --- | --- |
| 循环与非法 `#include` / 易变宏 | 9 | `cycle-self`（`cycle_self.slang:2:10 [cycle]`）、`cycle-mutual-2`（`cycle_b.slang:3:10 [cycle]`）、`cycle-deep-5`（`deep_c4.slang:3:10 [cycle]` 精准报出 `c0 -> c1 -> c2 -> c3 -> c4 -> c1`）、`include-missing`（`:2:10 [include]`）、`include-escape`（`[path] source escapes repository`）、`include-angle`（`:2:10 [include]`）、`include-import`（`:2:1 [include]`）、`volatile-deep-header`（`volatile_deep_leaf.slang:4:29 [volatile]`）、`volatile-define`（`[volatile]`） |
| 绑定槽冲突与上限越界 | 9 | `conflict-slang-intra`（`[collision] set=1 binding=2`）、`conflict-glsl-intra`（`[collision] set=0 binding=1`）、`conflict-cross-stage-batch` / `conflict-cross-stage-type` / `conflict-cross-stage-incremental`（保留对端增量检查）/ `conflict-same-stage-visibility`（均报 `[collision] set=0 binding=0 pipeline conflict`）、`limit-set4`（`[binding] set=4 binding=0 exceeds Nova limits`）、`limit-bind16`（`[binding] set=0 binding=16 exceeds Nova limits`）、`desc-array-webgl2`（`spirv13` 正例通过且 `count=2`，请求 `glsl_es300` 报 `[webgl2] ... descriptor arrays`） |
| PushConstant 对齐 / 重叠 / 双块 / ES 拒载 | 8 | `pc-align-vec4`（`pc_align_vec4.frag:4: ... layout offset = 4 \| member alignment = 16`）、`pc-align-float`（`:4: ... layout offset = 2 \| member alignment = 4`）、`pc-align-mat4`（`:4: ... layout offset = 8 \| member alignment = 16`）、`pc-overlap-glsl` 与 `pc-overlap-slang`（均由 `spirv-val` 以 `[validation]` 拒载 `overlaps previous member ... PushConstant`）、`pc-double-glsl`（`[compile] Only one push_constant block is allowed per stage`）、`pc-double-slang`（`pc_double_slang.slang:8:8 [compile] error[E39033]`）、`pc-valid-slang-webgl2-reject`（`spirv13` 正例反射 `offset=16, size=24, members=[tint@16/16B, exposure@32/4B, flags@36/4B]` 通过，请求 `glsl_es300` 报 `[webgl2] push constants`） |
| Compute 请求 ES 300 | 1 | `compute-webgl2-reject`（`[webgl2] compute and storage resources require a different target`） |
| 依赖过期与产物篡改防线 | 7 | `deep-leaf-stale-load`、`deep-leaf-old-digest-bind`、`tamper-module.spv`、`tamper-module.es`、`tamper-reflection.json`、`tamper-index-digest`（均为 `[stale]`）、`tamper-index-corrupt`（`[index]`） |

## 实测 SHA-256 摘要（`run-6q8biflm`）

| 对象 | SHA-256 |
| --- | --- |
| Cold Build A（规范序）`variant_index.json` | `3c866ee5f77d6e1c7bd6d07cd22eb54951d7a8da4b00072761e52594b9dbab5f` |
| Cold Build B（乱序 `seed=20261215` + 宏重排 + `alt_checkout`）`variant_index.json` | `3c866ee5f77d6e1c7bd6d07cd22eb54951d7a8da4b00072761e52594b9dbab5f` |
| Cold Build A 全产物树（129 文件规范 JSON） | `1aee65af56a222565eb76f8128e5210b6de7ed1cb42aa43fecdb3b5cd9d2b59b` |
| Cold Build B 全产物树（129 文件规范 JSON） | `1aee65af56a222565eb76f8128e5210b6de7ed1cb42aa43fecdb3b5cd9d2b59b` |
| 修改 depth-10 叶文件后的 `variant_index.json` | `c664ddfe982f3d67fcf9a4e8e2b3e097b45d50ac8dd536debfff9d27dbcbfe5c` |
| `stress_deep` 片元变更前 SPIR-V | `017b5f4b6f4b7d655e9326dbfbbfe5d6cbb0460e489ae3e8b5068f3784869a7e` |
| `stress_deep` 片元变更前 ES 300 | `6d2aa790e5c5548ae54b9083b4fbc2f47343e14b21e70f903535f2eae44d0143` |
| `stress_deep` 片元变更后 SPIR-V | `dbfab5a38bc07c0fc7bf528584c3cd6a7e2ef07a19a680d7e0b99f496fc20fd0` |
| `stress_deep` 片元变更后 ES 300 | `2bf1fce23ade6f4b5ba8efad90c8b010f5fb32718f07207fcc9f12de2f30d8f6` |

## 实测边界发现与范围说明

1. **工具链诊断分类观察（未改 `tools/shader_compiler/`，按范围约束如实记录）**：当 `glslangValidator` 拒绝 GLSL 450 的 PushConstant 对齐错误（`pc_align_vec4.frag` / `pc_align_float.frag` / `pc_align_mat4.frag`）时，其 stderr 在输出精确第 4 行对齐报错后会追加一条 `"ERROR: Linking fragment stage: Missing entry point: Each stage requires one entry point"`；`tools/shader_compiler/nova_shader/toolchain.py:50` 的 `elif "Missing entry point" in message` 分支优先命中该尾行，导致异常 `code` 被归类为 `"entry"` 且坐标重置为 `1:1`，但 `ShaderError` 消息体完整保留了原始第 4 行精确对齐报错文本（`must be a multiple of the member's alignment`）。后续维护 `tools/shader_compiler` 时可将 `"Missing entry point"` 降权至无前置编译错误时才生效。
2. **Slang `[[vk::offset(N)]]` 与 GLSL `layout(offset=N)` 语义差异**：实测确认 Slang 2026.24 对 `[[vk::offset(4)]] float4` 采用向上对齐到自然对齐（16B）策略而不报错，但对重叠偏移（两个 `float4` 同设 `[[vk::offset(16)]]`）会产出被 `spirv-val` 以 `[validation]` 精准拒载的 SPIR-V；GLSL 450 `layout(offset=N)` 则在前端直接拒绝任何非成员对齐倍数的偏移。
3. **范围边界**：本套件覆盖离线编译、反射提取、ES 300 转译、跨阶段 `glslangValidator -l -q` 链接、包索引完整性与确定性，不覆盖运行时 GPU 管线提交或真机像素回读（后者由 `tests/render2d_gpu` 等专项覆盖）。
