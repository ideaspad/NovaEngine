# TASK-005-08 二维特效内核、SoA 粒子模拟与画布输出验收

## 2026-12-15 · FX-05 能力判断修复

当前版本仅接受二维模拟、画布四边形和画布拖尾。前一轮二维化调整了输出表尺寸，使用方需重编。本次修复不改变结构布局。原 Tier 2 夹具用两个非空句柄触发计数，将计数成功当成 GPU 支持。该输入仍在 [FX-05 回归](test_vfx2d.cpp) 中，改验强制 GPU 在创建前明确失败、未创建实例、已存实例不变、画布适配器拒绝空实现。相同硬件特性下 Auto 应退到 CPU，推进三步后存活数大于零并与 Tier 0 同种子模拟指纹相同。迁移方式见 [特效规范 §4](../../docs/vfx.md)。

在 GameEngine 目录用仓外工具副本复测。构建并行上限为 2，输出保留在下列路径。

```powershell
$env:NOVA_TOOLCHAIN_ROOT = 'C:/AA/.temp/NovaEngine/TASK-008-03/toolchain'
$tc = $env:NOVA_TOOLCHAIN_ROOT
$env:EM_CONFIG = "$tc/emsdk/.emscripten"
$env:PATH = "$tc/w64devkit/bin;$tc/emsdk/install/emscripten;$tc/emsdk/install/bin;$tc;" + (($env:PATH.Split(';') | Where-Object { -not $_.StartsWith('F:') }) -join ';')
$env:CMAKE_BUILD_PARALLEL_LEVEL = '2'
$env:EMCC_CORES = '1'
$env:BINARYEN_CORES = '1'
$out = 'C:/AA/.temp/NovaEngine/TASK-005-08/auto-fallback-1215'
python -B tests/vfx2d/verify.py --output "$out/unit"
python -B tests/vfx_stress/verify.py --output "$out/stress"
```

Windows x64、MinGW GCC 15.1.0 的 5 组 398 项检查通过，泄漏 0，纯净探针通过。第 12 步存活 12、生成 24、丢弃 22，状态指纹 `b12f096be097517f`。画布输出仅到 NullDevice，Tier 2 使用合成能力表，本批无硬件 GPU、手机和实际呈现结论。

Emscripten 3.1.41 首次构建子进程超过 240 秒，验证脚本退出 1。原 Ninja 任务在 303.496 秒完成。为便于低并发复现，将后续构建等待上限单独调到 600 秒，运行测试仍限 240 秒，断言不变。直接执行 `node "$out/unit/wasm/nova_vfx2d_tests.js"` 和 `node "$out/unit/wasm/nova_vfx_purity_probe.js"`，Node 26.8.1 实测 5 组 398 项、失败及泄漏均为 0，纯净探针通过。两份输出用 `Compare-Object -SyncWindow 0` 分别对照原生逐行一致。两份 WASM 均只导入 emscripten_memcpy_big、fd_write、emscripten_resize_heap 和 __handle_stack_overflow。

对同一输出目录重跑上述完整验证脚本，复用 Ninja 增量构建，退出 0。四个公共头独立编译、直接依赖、链接映射、符号、导入表及双端一致性检查均通过。[独立压力测试](../vfx_stress/evidence.md) 双端通过。同期 `python scripts/check_docs.py` 检查 125 篇文档通过，`python -B -m unittest discover -s scripts -p "test_*.py"` 48 项通过。

## 二维化及能力修复前的历史结果

以下保留原始记录，旧 FX-05 中关于 Tier 2 能启动 GPU 模拟的结论已撤回。

2026-12-15，覆盖 `docs/vfx.md` 与 `specs/005-m4/work.md` 的 `FX-01` 至 `FX-05`。父仓库 `C:/AA/tools` 基线为 `339b0396f23a4b65b6634369a35c7524168d9f9b`。写入范围严格限定在 `engine/vfx/` 与 `tests/vfx2d/`，未改动顶层 `CMakeLists.txt` 或其他模块。

## 复现命令

在 `GameEngine` 根目录使用 PowerShell，PATH 需包含 CMake、Ninja、MinGW GCC 15.1.0、Emscripten 3.1.41、Node 26.8.1 与 Python 3.11+：

```powershell
$env:PYTHONDONTWRITEBYTECODE=1
python -B tests/vfx2d/verify.py --output C:/AA/.temp/NovaEngine/TASK-005-08/vfx2d-20261215
python scripts/check_docs.py
python -B -m unittest discover -s scripts -p "test_*.py"
```

三条命令退出码均为 `0`。`check_docs.py` 通过（覆盖 142 份文档与全仓库 ADR-0012 源码扫描），`scripts` 单元测试 `43/43` 通过。全部构建产物、链接映射、符号表与运行日志均位于仓库外目录 `C:/AA/.temp/NovaEngine/TASK-005-08/vfx2d-20261215/`（详见 `native_nova_vfx2d_tests.log`、`wasm_nova_vfx2d_tests.log`、`native_nova_vfx_purity_probe.log`、`wasm_nova_vfx_purity_probe.log`）。

## 双端汇总

| 目标 | `nova_vfx2d_tests` | `nova_vfx_purity_probe` | 公开头独立编译 | 直接链接边界 (`nova_vfx`) |
| --- | --- | --- | --- | --- |
| Windows x64，MinGW GCC 15.1.0 | 5 组，382 项检查，0 失败，泄漏 0 | `NOVA_VFX_PURITY ok` | 4/4 | `nova_foundation;nova_rhi` |
| wasm32，Emscripten 3.1.41，Node 26.8.1 | 5 组，382 项检查，0 失败，泄漏 0 | `NOVA_VFX_PURITY ok` | 4/4 | `nova_foundation;nova_rhi` |

两端 `nova_vfx2d_tests` 与 `nova_vfx_purity_probe` 归一化输出逐行完全一致。测试与探针结束时 `HeapAllocator` 活动分配数、活动字节、非法释放和跨上下文释放均为 `0`。

## 分项结果（`FX-01`..`FX-05`）

| 编号 | 结果与验证方式 |
| --- | --- |
| FX-01 | 通过。`CompileEmitter` 与 `CompileEffectAsset` 编译包含 `SpawnRate`、`Burst`、`Lifetime`、`InitShape`（Point/Circle/Ring/Box）、`Gravity`、`Drag`、`SizeOverLife`、`ColorOverLife`、`SubUV`、`RibbonTrail` 与固定 `Pcg32` 种子的发射器描述；相同种子在独立 `VfxSystem` 实例上 10 步重放逐比特一致，更换种子产生不同指纹。非法生命周期（`0`、负数、`min > max`、`NaN`、`+Inf`、`-Inf`）、容量为 `0`、负速率/负阻力、非单调曲线、非法拖尾、空资产与缺失必要属性位均显式返回 `InvalidArgument`。 |
| FX-02 | 通过。`ParticleBufferSoA::Allocate` 严格按 `attributeMask` 仅分配启用列：最小掩码（`Position|Age|Lifetime`）下禁用列（`velocities`、`colorsRGBA`、`sizes`、`rotations`、`subUvFrames`、`custom0`）容量为 `0` 且指针为 `nullptr`，精确字节数等于启用列之和。全列分配下 `SwapRemove` 保持所有启用列 O(1) 同步换位并在预算内复用槽位（`StorageGeneration` 不变）。超过 `maxParticles=8` 预算时永不越界，显式累加 `droppedSpawns`（首轮溢出 7 次，回收 3 槽后再尝试 5 次共溢出 9 次）。 |
| FX-03 | 通过。CPU 确定性 `Spawn -> Initialize -> Update` 按固定模拟步 `StepFixed(simSteps, fixedDt)` 驱动，使用纯 IEEE-754 float32 确定性三角近似与 `-ffp-contract=off`，12 步轨迹在 Windows x64 与 Emscripten wasm32 上逐比特一致。首步前与第 6 步后各连续执行 5 次零步帧 `StepFixed(0, dt)`，零重复爆发、零年龄推进、指纹不变。同一状态按 3 个 Viewport 重复 `Extract` 不修改模拟步号、存活数、生成数与指纹。`ShiftOrigin` 同步平移世界空间粒子与拖尾并保持局部空间粒子不变。 |
| FX-04 | 通过。独立适配器 `nova_vfx_2d_adapter`（`CanvasQuadOutput2D` 与 `CanvasTrailOutput2D` 实现 `IEffectOutput`）将粒子输出至 `Graphics2D::DrawInstances`（48B `Instance2D`）并将丝带拖尾输出至 `Graphics2D::DrawMesh`（20B 索引 `Vertex2D` 网格）。同一发射器同时驱动粒子与拖尾；经 `Batcher2D::Compile` 验证 `WorldCanvas`（order=0）严格先于 `ScreenCanvas`（order=100），世界透明项严格按远到近（`0.80 -> 0.79 -> 0.50 -> 0.20`）排序；嵌套 `PushClipRect` 的交集裁剪准确传递到全部屏幕粒子与拖尾，空交集安全裁剪；完整批次经 `Batcher2D::SubmitToDevice` 成功提交至 `rhi::NullDevice`。`StopEffect` 与 `SetActiveWorld` 切换 `WorldKey`（销毁或保留模式）均立即清空全部拖尾，新世界提取产生 `0` 残留拖尾。 |
| FX-05 | 通过。`EvaluateSimCapability` 对照 `rhi::DeviceCaps` 显式核对 `Feature::Compute` 与 `Feature::StorageBuffer`。在 `rhi::NullDevice::NullCaps()` 及 WebGL2 Tier 0（无 Compute/StorageBuffer）设备上，`SimMode::CpuOnly` 与 `SimMode::Auto` 正常运行 CPU 路径（`Auto` 报告 `FallbackToCpu` 与缺失特性）；显式请求 `SimMode::ForceGpu` 在缺计算/存储能力（含仅缺其一的部分能力）时返回 `UnsupportedPlatform` 并给出 `CapabilityDiagnosticCode::UnsupportedCapability`，不静默回退、不创建实例、且 `NullDevice` 编码命令数与提交数均为 `0`。具备 `Compute|StorageBuffer` 的 Tier 2 设备可启用 `ForceGpu` 并正确派发 `IEffectOutput::RecordGPU`。 |

## 双端 12 步确定性模拟记录（`FX-03`）

固定步长 `dt = 1/60s`，`maxParticles = 12`，`spawnRate = 180/s`，`Burst(t=0, count=5, cycles=2, interval=0.05s)`，种子 `0x55AA1234FEDCBA98`。第 6 步后插入 5 次连续零步帧 `StepFixed(0, dt)`，状态与指纹无任何变化。

| 步 | 存活 | 累计生成 | 预算丢弃 | 拖尾点数 | 双端一致指纹 (x64 = wasm32) |
| ---: | ---: | ---: | ---: | ---: | --- |
| 1 | 8 | 8 | 0 | 1 | `8ac693139626ea73` |
| 2 | 11 | 11 | 0 | 2 | `61848ea756bad386` |
| 3 | 12 | 12 | 7 | 3 | `5978cb146ca6d5f9` |
| 4 | 12 | 12 | 10 | 4 | `ae40b69a466258ba` |
| 5 | 12 | 12 | 13 | 5 | `446ca73bf634f99a` |
| 6 | 12 | 13 | 15 | 6 | `4af9e3b66ab7408d` |
| 7 | 12 | 14 | 17 | 7 | `786aab7ae248838e` |
| 8 | 12 | 16 | 18 | 8 | `cf353d864294fcd4` |
| 9 | 9 | 19 | 18 | 9 | `a6925ef96c2c3bce` |
| 10 | 10 | 22 | 18 | 10 | `da09e28cca467cc7` |
| 11 | 12 | 24 | 19 | 11 | `a2c06aac029edbb3` |
| 12 | 12 | 24 | 22 | 12 | `b12f096be097517f` |

## 架构边界、ADR-0012 与范围说明

- **依赖方向**：`nova_vfx`（`engine/vfx/`）直接链接仅 `nova_foundation` 与 `nova_rhi`（`links.txt` 精确校验 `nova_foundation;nova_rhi`），`engine/vfx/*.hpp` 4 个公开头在仅提供 `engine/vfx`、`engine/foundation`、`engine/rendering/rhi` 包含路径下于 `g++` 与 `em++` 独立编译通过，且 `-H` 追踪无 `renderer_2d`、`render_core`、`scene`、`camera`、`platform`、`ui`、`scripting` 或 OS/GPU 头。`nova_vfx_purity_probe` 链接映射确认零反向依赖。2D 画布适配层显式隔离为 `nova_vfx_2d_adapter`（`tests/vfx2d/canvas_output_2d.hpp/.cpp`）。
- **ADR-0012 纯净度**：6 个自有翻译单元均经 `compile_commands.json` 核对 `-std=c++20 -O2 -Wall -Wextra -Werror -fno-exceptions -fno-rtti -ffp-contract=off`；源码正则、`check_docs.py` 与 `nm -C libnova_vfx.a` 均确认零 STL 容器/算法；两个原生可执行文件导入表均仅含 `KERNEL32.dll` 与 `msvcrt.dll`；两个 wasm 模块导入表均在允许的最小 WASI/Emscripten 运行时集合内。
- **已知边界**：本次覆盖 M4 `TASK-005-08` 2D VFX Core、动态 SoA CPU 模拟、2D 画布粒子与拖尾适配及 RHI 能力核对；未修改顶层 `CMakeLists.txt`，未实现真实 GPU Compute 着色器管线、子发射器级联事件或真机性能基准。
