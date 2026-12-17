# E02 · `daScript 0.6.6` 解释器与 Standalone AOT（Nano）双端真机 GPU 可见态等价验收

## 1. 身份与预登记

- **日期与运行号**：2026-12-15，`run-20261215`
- **执行者 / 复核人**：`e02-aot` / 待 `@verifier` 独立复核
- **追踪标识**：`PRD-004` · `E02` · 补齐同输入下 Standalone AOT 与解释器可见画面等价对照
- **基线与写入范围**：父仓库 `C:/AA/tools` 基线 `339b0396f23a4b65b6634369a35c7524168d9f9b`；仅新建 `tests/dascript_aot/`。
- **锁定第三方依赖**：`GaijinEntertainment/daScript` 0.6.6 提交 `886801f9d006a878deb83de86f73f02545459338`（只读干净树 `C:/AA/.temp/NovaEngine/deps/dascript-886801f9`，零本地补丁）。
- **预登记断言与判据**：
  - 同一份真实玩法脚本 [gameplay.das](gameplay.das)（19,734 B，SHA-256 `5933d410c98cdcadccb82b5b548eba156f44d1ce86ed39c68b5715cbb648bd91`）与同一组 80 步确定性输入（`seed=0x20261215E02A0701`，`worldKey=0x000000070000002A`，`playerEntity=0x0000000100000001`）同时运行于 4 路真机 GPU 目标：
    1. **Native RTX 2070 Vulkan 1.3 + daScript 解释器**（`dascript_aot_vk_interp.exe`，链接 `libnova_das_full.a`）
    2. **Native RTX 2070 Vulkan 1.3 + daScript Standalone AOT**（`dascript_aot_vk_aot.exe`，链接 `gameplay.das.cpp` + `libnova_das_nano.a`）
    3. **WASM Headless Chrome WebGL2 + daScript 解释器**（`dascript_aot_gl_interp.wasm`，链接 `libnova_das_full.a`）
    4. **WASM Headless Chrome WebGL2 + daScript Standalone AOT**（`dascript_aot_gl_aot.wasm`，链接 `gameplay.das.cpp` + `libnova_das_nano.a`）
  - 逐帧经引擎二维渲染管线 `nova::render::Graphics2D` → `nova::render::Batcher2D::Compile` → `Batcher2D::SubmitToDevice` 输出至真实 `256×256 RGBA8Unorm` GPU 离屏目标并回读；目标：**4 路之间 80 步状态轨迹指纹完全一致，5 组捕获帧（`tick01`/`tick24`/`tick48`/`tick80` 及受控负例 `perturbed48`）两两比对均为 0 通道差、0 差异像素**。
  - **受控负例**：第 12 步扰动输入生成 `perturbed48`，必须与基线 `tick48` 在状态哈希与 GPU 可见像素上均显著分歧；第 30 步注入脚本 `panic` 必须返回 `-20`、状态零污染且第 31 步起继续与基准一致；策略护栏（可变全局/`[init]`/`unsafe`）解释器返回 `-12`、无前端 AOT 返回 `-50`；缺失绑定（`worldKey=0`）返回 `-40`；非法步号（`tick=99`）返回 `-2`。
  - **资源与内存门禁**：Vulkan 验证层 `validation=1 errors=0 warnings=0 hazards=0 allocations=0 blocks=0`；WebGL2 `glErrors=0 lost=0`；RHI `live=0 pending=0`；Foundation `HeapAllocator` `activeCount=0 activeBytes=0 invalidFree=0`。

## 2. 构建、环境与工具链

- **主机与 GPU**：Windows 10 x64，NVIDIA GeForce RTX 2070（驱动 `621.24`，Vulkan `driver=2605056000`，动态渲染 + synchronization2 + timelineSemaphore + `VK_LAYER_KHRONOS_validation`）；Headless Chrome `158.0.8127.108`（`WebGL 2.0 (OpenGL ES 3.0 Chromium)`，`ANGLE (NVIDIA, NVIDIA GeForce RTX 2070 (0x00001F02) Direct3D11 vs_5_0 ps_5_0, D3D11)`）。
- **工具版本**：MinGW `g++ 15.1.0` · Emscripten `3.1.41-git (71634e03)` · CMake `3.27.0-rc4` · Ninja `1.13.2` · `glslangValidator 11:16.6.0` · `spirv-val`（Vulkan SDK `1.4.363.1`）· Python `3.11.0` · Pillow `10.4.0`。
- **构建与证据目录**：`C:/AA/.temp/NovaEngine/dascript_aot/run-20261215/`（含 `summary.json`、`commands.json`、`standalone_gen/gameplay.das.{h,cpp}`、`frames/*.{rgba,png}` 与 `logs/*.log`）。
- **锁定 daScript 制品核验（复用并校验 SHA-256）**：
  - `nova_daslang_host.exe`：`15ed4241dd2033381556b09e4969fb4e081272677ca8eaafaa8e1e4856506f72`
  - Native：`libnova_das_full.a` (`9f58b0aa...`)、`libnova_das_nano.a` (`99257204...`)、`libnova_das_uriparser.a` (`09eb6bc5...`)
  - WASM：`libnova_das_full.a` (`ae0d42e0...`)、`libnova_das_nano.a` (`8fe8b66f...`)、`libnova_das_uriparser.a` (`79c8bd77...`)
- **Standalone AOT 代码生成**：由 `nova_daslang_host.exe utils/aot/main.das -- -ctx gameplay.das <gen>/ -cross_platform` 现场生成 `gameplay.das.h`（25,826 B，SHA-256 `338e9356...`）与 `gameplay.das.cpp`（118,008 B，SHA-256 `c869f6f5...`），无编译器前端参与目标运行。
- **着色器说明**：2D 实例化顶点布局复用引擎 48 B `Instance2D`（`offset 24/28` 以 `Uint8x4` 跨 Vulkan/WebGL2 兼容绑定）。Vulkan GLSL 450 经 `glslangValidator -V --target-env vulkan1.2`（避免 `vulkan1.3` 对 `discard` 生成未启用的 `DemoteToHelperInvocation` 能力）编译并经 `spirv-val --target-env vulkan1.3` 校验（`vert` `ce7a3448...`、`frag` `a70243e6...`）；WebGL2 使用同源 NDC Y-up 算法 GLSL ES 300（`vert` `a82e7131...`、`frag` `40f115fd...`）。

## 3. 复现命令

```powershell
# 在 C:/AA/tools/GameEngine 根目录执行
python -B tests/dascript_aot/verify.py --output C:/AA/.temp/NovaEngine/dascript_aot/run-20261215

# 复用已建二进制快速复验（仍执行代码生成/源码扫描/4路GPU实跑与像素比对）
python -B tests/dascript_aot/verify.py --skip-build --output C:/AA/.temp/NovaEngine/dascript_aot/run-20261215

# 仓库规范、ADR-0012 STL 扫描与脚本单测
python scripts/check_docs.py
python -B -m unittest discover -s scripts -p "test_*.py"
```

## 4. 实测结果

### 4.1 80 步确定性玩法轨迹与关键帧状态（4 路目标逐字段完全一致）

四路目标（`vk_interp`、`vk_aot`、`gl_interp`、`gl_aot`）均输出同一全轨迹指纹：
- `TRAJECTORY ticks=80 finalScore=165 finalHp=1 coins=2 hits=4 panicOk=1 trajectoryHash=2c19039042836046`
- 第 30 步注入 `trigger_panic`：`PANIC_RECOVERY tick=30 panicRc=-20 unchanged=1`（4 路一致）。
- 边界与负例：`BAD_TICK_RC=-2`、`missingBindingRc=-40`、`policyRc=-12`（解释器）/ `-50`（Standalone AOT）。

| 捕获帧 | Tick | 精灵数 | `Batcher2D` 批次 / Draw | 上传字节 | `orderHash` | `batchHash` | `stateHash` | 玩法状态（分/血/体力/币/命中/位置） |
| --- | ---: | ---: | ---: | ---: | --- | --- | --- | --- |
| `tick01` | 1 | 40 | 33 / 33 | 1,920 B | `bda619397d45d1fe` | `7588727a18d37104` | `fda80a60a90ee1b8` | score=0 hp=5 stam=100 coins=0 hits=0 (68,132) |
| `tick24` | 24 | 46 | 39 / 39 | 2,208 B | `5feb7241ca44e9c3` | `ff97c8d793555032` | `8c25dd687ce4936c` | score=20 hp=5 stam=64 coins=1 hits=0 (172,134) |
| `tick48` | 48 | 45 | 38 / 38 | 2,160 B | `289e6cb8091af13a` | `b9d1b04540016f16` | `829190164b884468` | score=35 hp=4 stam=76 coins=1 hits=1 (102,176) |
| `tick80` | 80 | 40 | 33 / 33 | 1,920 B | `b0812048e0c3c7ef` | `5d17316d289b399d` | `ae529a8299d1e6de` | score=165 hp=1 stam=100 coins=2 hits=4 (180,138) |
| `perturbed48` | 48 | 45 | 38 / 38 | 2,160 B | `9ca978edf41c1139` | `4f31f97b0e01c418` | `3757bd39d1fb25f5` | 第 12 步输入扰动对照（与 `tick48` 状态与画面均分歧） |

### 4.2 真实 GPU 帧缓冲像素等价比对（256×256 RGBA8，4 路 × 5 帧 = 20 幅 PNG）

| 捕获帧 | 可见颜色数 | GPU 帧缓冲 FNV-1a64 (`pixelHash`) | RGBA8 原始字节 SHA-256（4 路完全相同） | `vk_interp vs vk_aot` | `gl_interp vs gl_aot` | `vk_interp vs gl_interp` | `vk_aot vs gl_aot` |
| --- | ---: | --- | --- | :---: | :---: | :---: | :---: |
| `tick01` | 16 | `65542ee65affc80f` | `f3792dc4fa088a2a76bb8a92b99e9c7a273dcbb80050b6fd1b42027c37a319a1` | **0 / 0 px** | **0 / 0 px** | **0 / 0 px** | **0 / 0 px** |
| `tick24` | 23 | `9fe5bfda39a60578` | `1705f9b3b51dd54251e1db127d16aaf15b162437df2deffdedf987c4ab18066e` | **0 / 0 px** | **0 / 0 px** | **0 / 0 px** | **0 / 0 px** |
| `tick48` | 22 | `3a0337ffd77a08d6` | `bbf60d868de39d06199bd7b66d9a173106d0308133c2b645629e26f4090dff4a` | **0 / 0 px** | **0 / 0 px** | **0 / 0 px** | **0 / 0 px** |
| `tick80` | 24 | `84381e72489f2586` | `495968836e835a73558c5fce62cbdcb531bca7eca48ff108eacb22267dbfb3dd` | **0 / 0 px** | **0 / 0 px** | **0 / 0 px** | **0 / 0 px** |
| `perturbed48` | 23 | `da12eb48f73f5db7` | `eee968c115a20628d71f360c6ddc37a7c773971ae456a6cbfd0f7bd6664a0eea` | **0 / 0 px** | **0 / 0 px** | **0 / 0 px** | **0 / 0 px** |

- **受控负例实测差值**：`tick48` vs `perturbed48` 实测 `maxChannelDiff = 223`、`diffPixels = 1,820`（证明渲染像素真实响应脚本执行与输入变化，非静态画布）。
- **真机 GPU 与内存门禁**：
  - Native Vulkan 1.3（解释器与 AOT 两进程）：`validation=1 errors=0 warnings=0 hazards=0 allocations=0 blocks=0 pipelines=2 barriers=10`，`RHI_CLEAN live=0 pending=0`，`ALLOC activeCount=0 activeBytes=0 invalidFree=0`。
  - Chrome 158 WebGL2（解释器与 AOT 两进程）：`glErrors=0 isWebGL2=1 lost=0`，`RHI_CLEAN live=0 pending=0`，`ALLOC activeCount=0 activeBytes=0 invalidFree=0`。

### 4.3 ADR-0012 零 STL 边界、链接图审计与产物体积

| 目标 | 产物 | 二进制大小 | SHA-256 | 链接图编译器符号（`das_yyparse`/`das2_yyparse`/`compileDaScript`/`Module_BuiltIn`/`simulateProgram`） |
| --- | --- | ---: | --- | --- |
| Native Vulkan | `dascript_aot_vk_interp.exe` | 179,148,517 B | `0df26d52dba5a711ef65e2dcc1929845eb521699cc5629d4044adfbc98b49b87` | 5 / 5 命中（完整解释器） |
| Native Vulkan | `dascript_aot_vk_aot.exe` | 2,880,056 B | `b6f3546dda35167eccea471f7b4153e9067233ba48a9e4bca336b31da6121458` | **0 / 5 命中**（纯 Standalone AOT + Nano） |
| WASM WebGL2 | `dascript_aot_gl_interp.wasm` | 26,734,253 B | `f241e613736564fc46da4c3bad747f0003d95fc8c9e4e360a32de4ef5da97d31` | 5 / 5 命中（完整解释器） |
| WASM WebGL2 | `dascript_aot_gl_aot.wasm` | 374,868 B | `ec59075102b927f2c8fc8c2d1d0f6e7929ab21de140c55af8e5c139f17dad136` | **0 / 5 命中**（纯 Standalone AOT + Nano） |

- **公共头隔离**：`aot_bridge.hpp` 在 Native 与 WASM 上均以 `-std=c++20 -O2 -Wall -Wextra -Werror -fno-exceptions -fno-rtti -H -fsyntax-only` 独立编译通过，传递头仅含 `stddef.h`/`stdint.h`，零 `daScript` 与零 STL 泄漏。
- **自有逻辑隔离**：`aot_vulkan_main.cpp` 与 `aot_webgl2_main.cpp`（共享 `aot_gpu_runner.hpp`）经 `compile_commands.json` 与 `nm -C`/`llvm-nm -C` 核验：`-fno-exceptions -fno-rtti`，零 `daScript` 头、零 `das::` 符号、零 STL 容器符号。仅隔离私有桥 `bridge_interp.cpp` 与 `bridge_aot.cpp` 包含供应商头，且源码零 `std::`。
- **Nano 头文件遮蔽**：`bridge_aot.cpp` 经 `static_assert(DAS_ENABLE_EXCEPTIONS == 0)` 与 `ninja -t deps` 核验双端均选中 `nano/include/daScript/{das_config.h,simulate/simulate.h}`，并经 `static_assert` 锁定全部 7 个共享结构的大小、对齐与字段偏移。
- **仓库检查**：`python scripts/check_docs.py` 与 `python -B -m unittest discover -s scripts -p "test_*.py"` 均退出 0。

## 5. 适用边界与未覆盖范围

- **本批已实证**：在桌面 Windows 10 x64（RTX 2070 Vulkan 1.3）与 Headless Chrome 158（ANGLE D3D11 RTX 2070 WebGL2）上，同一份真实 `.das` 玩法脚本在 `daScript 0.6.6` 解释器模式与 Standalone AOT（Nano，无编译器前端）模式下，经引擎 `Graphics2D` + `Batcher2D` 真机 GPU 渲染，80 步轨迹与 4 路 × 5 帧共 20 幅可见帧缓冲达到逐字节 0 像素差，且零验证错误、零 GL 错误、零 Foundation/RHI 泄漏。
- **未覆盖范围**：移动真机 GPU（Android/iOS/微信小游戏物理真机）、20K/50K 大批量精灵下的 AOT vs 解释器吞吐对比、以及含纹理采样的图集材质管线（本批 2D 管线聚焦 48 B `Instance2D` 实色/透明混合/SDF 圆角四边片零绑定直出）。上述范围不从本批结果外推。
