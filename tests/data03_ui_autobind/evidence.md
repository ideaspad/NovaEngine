# SPEC-009 DATA-03 证据报告：UI 自动绑定局部脏刷新与坏绑定恢复

2026-12-16 · `DATA-03` · 对照 [SPEC-009 任务表](../../specs/009-industrial/work.md)、[SPEC-009 复核记录](../../specs/009-industrial/data-model.md)、[ADR-0012](../../docs/adr/0012-stl-boundary.md)、[C++ 编码规范](../../docs/engineering/CPP_STYLE.md)、[WIRE-07 证据](../wire07_generated_bindings/evidence.md) 与 [绑定生成器说明](../../tools/binding_generator/README.md)。

- **只写范围**：严格限定在新建目录 `tests/data03_ui_autobind/` 共 11 个文件（`CMakeLists.txt`、`shaders/ui_mesh.slang`、`data03_schema_def.hpp`、`data03_schema_tool.cpp`、`data03_autobind.hpp`、`data03_gpu_scene.hpp`、`data03_vulkan_main.cpp`、`data03_webgl2_main.cpp`、`harness.html`、`verify.py`、`evidence.md`）；对 `engine/`、`tools/`、根 `CMakeLists.txt`、`docs/`、`specs/` 零修改，未执行 `git` 命令。
- **隔离构建目录**：全部构建、生成绑定、离线着色器、独立 `EM_CACHE`、独立 Chrome profile、端口 `0` 临时 HTTP 服务、PNG 抓帧与 `data03_summary.json` 均输出至仓库外 `C:/AA/.temp/NovaEngine/spec009_data03/`（本次实测轮次 `C:/AA/.temp/NovaEngine/spec009_data03/run-uvlgz2na/`）。

## 1. 复现命令与实测环境

在 `c:/AA/tools/GameEngine` 下执行（退出码均为 `0`）：

```powershell
python -B tests/data03_ui_autobind/verify.py --output C:/AA/.temp/NovaEngine/spec009_data03
python -B scripts/check_docs.py
python -B -m unittest discover -s scripts -p "test_*.py"
```

| 组件 / 依赖 | 实测版本 / 锁定信息 |
| --- | --- |
| 工具链根目录 | `C:/AA/.temp/NovaEngine/TASK-008-03/toolchain`（`NOVA_TOOLCHAIN_ROOT`） |
| Native x64 编译器 | `g++.exe (GCC) 15.1.0`（静态链接 libgcc/libstdc++，`-fno-exceptions -fno-rtti`） |
| Emscripten wasm32 编译器 | `emcc 3.1.41-git` + 独立 `C:/AA/.temp/NovaEngine/spec009_data03/em_cache` |
| Native GPU 硬件 | `NVIDIA GeForce RTX 2070`（Vulkan 1.3 `driver=2605056000`、`dynamicRendering=1`、`synchronization2=1`、`timelineSemaphore=1`、`validation=1`） |
| Native 中文字形光栅器 | `Win32GlyphRasterizer`（`rasterizerBackend=3`，Microsoft YaHei GDI，`glyphs=23`） |
| Web GPU 硬件与浏览器 | `HeadlessChrome/158.0.0.0` · `WebGL 2.0 (OpenGL ES 3.0 Chromium)` · `ANGLE (NVIDIA, NVIDIA GeForce RTX 2070 (0x00001F02) Direct3D11 vs_5_0 ps_5_0, D3D11)` |
| Web 中文字形光栅器 | `WebCanvasGlyphRasterizer`（`rasterizerBackend=1`，Canvas 2D `hostGlyphCalls=23`，`glyphs=23`） |
| RmlUi 运行时 | 锁定 0 补丁 `RmlUi 6.1`（`deps/rmlui-58c75153`，`RMLUI_FONT_ENGINE=none`、`RMLUI_SVG_PLUGIN=OFF`、`RMLUI_LOTTIE_PLUGIN=OFF`、`RMLUI_THIRDPARTY_CONTAINERS=OFF`、`BUILD_SHARED_LIBS=OFF`） |
| 离线着色器工具链 | `slang-2026.24` + `vulkan-sdk-1.4.363.1`（`spirv-val --target-env vulkan1.3`、`spirv-cross --es --version 300 --fixup-clipspace`） |

## 2. 生成稳定字段表与着色器产物摘要

1. **单一真相源自动生成（Stage 1）**：
   - [data03_schema_def.hpp](data03_schema_def.hpp) 在 `ClassDB` 中注册 `HudBindState`（`TypeGUID = 0x4E56443033001001`、5 个属性：`score(2001)`、`gold(2002)`、`clicks(2003)`、`status_label(2004)`、`bonus_active(2005)`、1 个带副作用方法 `ClaimGold(amount: Int64 = 25) -> Int64`）。
   - Native x64 与 Emscripten wasm32 双端 `nova_data03_schema_tool --emit-schema` 经 [export_schema.py](../../tools/binding_generator/export_schema.py) 规范化后逐字节 100% 一致，经 [generate.py](../../tools/binding_generator/generate.py) 重复生成逐字节一致，并通过 [verify_generated.py](../../tools/binding_generator/verify_generated.py)（`gcc,emcc` C99 + `g++,em++` C++20 `-fno-exceptions -fno-rtti`）。
2. **离线着色器编译（Stage 2）**：
   - [shaders/ui_mesh.slang](shaders/ui_mesh.slang) 编译并验证为 SPIR-V 1.3 与 GLSL ES 300，驱动 `UiMeshGpuRenderer` 执行真实 `Graphics2D` / `Batcher2D` PremultipliedAlpha 网格（面板底色、按钮与动态字形图集纹理）。

| 制品 | SHA-256 |
| --- | --- |
| 规范化 `api_schema.json`（Native == WASM） | `d43c201065423412ed67ca68e9b07d6c02111bf6e89ce7dd5f6e737185eef217` |
| 生成 `engine_c_api.h` | `193f915979453c52bc1ebd85bfc747be47395dbbf23cb5f0d418bdeddf28a2b5` |
| 生成 `das_bindings.hpp` | `380f7e610ca98d123fcfa45ca675715165f10e9530ea41f0d7be8725cff75657` |
| 生成 `DAS_GAME_API.md` | `8ef0eb73ae5e8fb65809b0d55283b566e0c74d9407554834a3e1e460f95f978e` |
| `shaders/ui_mesh.slang` | `2151efb89b8e2d4b32c4dcb6f955dfd84802921925fada61795458f69cc84362` |
| `ui_mesh.vert` SPIR-V 1.3 / GLSL ES 300 | `4471497412ad973f04ed95078d63dd01e542954491ff037e2f743b8692578fc5` / `0de7da44ac6ee88f55271c939a33f9e06c67055243dd743cc6ea13fef166434d` |
| `ui_mesh.frag` SPIR-V 1.3 / GLSL ES 300 | `3744e6981d5597e515645e57d4d44c4e38c323677bc378ea39d7d30f566e812e` / `cb8b43ada9225efa868710a42db559089349cd26de5025fb65be03a872585241` |
| Native `data03_ui_autobind_gpu.exe`（`6,106,846 B`） | `0adb349127ed554fbfa1e25ba6ea011c500d7e13f368ca28b4f5e76fac43313e` |
| Web `data03_ui_autobind_gpu.wasm`（`1,369,527 B`） | `76f4c89a6818dc4b18cc2d393c7a242f123c57ebb9dda1e9f74a29840ba840e3` |

## 3. 双硬件后端实测数据（RTX 2070 Vulkan 1.3 vs Headless Chrome 158 WebGL2）

界面画布 `512×256` RGBA8，包含两个空间完全分离的真实 RmlUi 6.1 中文面板（间距 `32 px`）：
- **左面板 `#left_panel`** `[16, 16, 224, 224]`：经 [data03_autobind.hpp](data03_autobind.hpp) 从生成表自动绑定稳定字段 `score(2001)`（`得分：{{ score }}`）。
- **右面板 `#right_panel`** `[272, 16, 224, 224]`：自动绑定稳定字段 `gold(2002)`（`金币：{{ gold }}`）、`clicks(2003)`（`点击：{{ clicks }}`）及按钮 `#claim_btn` `[288, 168, 182, 58]`（`领取金币`，绑定生成方法 `ClaimGold(25)`）。

### 3.1 正常路径：改单字段 `score`（`1789 -> 5907`）精确局部脏刷新

| 核对指标 | RTX 2070 Vulkan 1.3 (`--validation`) | Headless Chrome 158 WebGL2 | 判定 |
| --- | ---: | ---: | --- |
| 空闲态 `UpdateContext` 布局增量（左 / 右） | `0` / `0` | `0` / `0` | 通过 |
| 左面板 DOM `#left_score` | `得分：1789` → `得分：5907` | `得分：1789` → `得分：5907` | 通过 |
| 右面板 DOM `#right_gold` / `#right_clicks` | 保持 `金币：50` / `点击：0` | 保持 `金币：50` / `点击：0` | 通过 |
| 受影响左面板脏刷新计数（Update / Layout / Ver） | `+1` / `+1` / `+1` | `+1` / `+1` / `+1` | 通过 |
| 未受影响右面板脏刷新计数（Update / Layout / Ver） | `0` / `0` / `0` | `0` / `0` / `0` | 通过 |
| `GenerateString` 增量（仅左面板 3 个文本节点） | `+3`（右面板 4 节点未触发） | `+3`（右面板 4 节点未触发） | 通过 |
| GPU 回读左面板像素变化 `leftDiffPixels`（C++ == PIL） | `442 px`（`maxCh=231`，`#left_score=442 px`） | `442 px`（`maxCh=231`，`#left_score=442 px`） | 通过 |
| GPU 回读右面板像素变化 `rightDiffPixels`（C++ == PIL） | **`0 px`**（`maxCh=0`） | **`0 px`**（`maxCh=0`） | 通过 |
| 左面板外全画布像素变化 `outsideLeftDiffPixels` | **`0 px`** | **`0 px`** | 通过 |

### 3.2 反例路径：坏绑定结构化报错、零污染与恢复后首击单次执行

1. **11 项坏绑定拒绝（双端结果一致）**：
   - `GeneratedUiAutoBinder` 拒绝 7 项：不存在字段 `nonexistent_mana(9999)` → `NotFound(2)`；稳定字段 ID 冲突 `score(9998)` → `VersionMismatch(9)`；类型冲突 `score:Bool` → `InvalidArgument(1)`；类型冲突 `bonus_active:Int32` → `InvalidArgument(1)`；不存在动作 `GhostClick` → `NotFound(2)`；按 ID 写类型冲突 → `InvalidArgument(1)`；按未知 ID 写 → `NotFound(2)`。
   - `UiSystem` 运行期直连拒绝 4 项：写缺失字段 → `NotFound(2)`；写类型冲突字段 → `InvalidArgument(1)`；重复注册已有字段 → `AlreadyExists(3)`；载入损坏 RML/RCSS 文档 → `CompileFailed(10)`。
2. **零污染核对（Frame 2 vs Frame 1）**：双端 DOM 文本、布局计数、事件队列（`pending=0`）与全画布 `512×256` GPU 回读像素均 **0 变化**（`postBadBindFullDiffPixels = 0`，RGBA8 SHA-256 逐位一致）。
3. **恢复合法绑定 + 首击单次执行（Frame 3 vs Frame 2）**：校验合法绑定表（`ClaimGold` 注册次数 `1`）、在右面板上下文重载洁净合法文档并注入一次 `#claim_btn` 中心点击：

| 核对指标 | RTX 2070 Vulkan 1.3 (`--validation`) | Headless Chrome 158 WebGL2 | 判定 |
| --- | ---: | ---: | --- |
| 坏绑定拒绝后全帧像素差异 `postBadBindFullDiffPixels` | **`0 px`** | **`0 px`** | 通过 |
| 首击出队事件数 `drainedOnFirstClick` / `clicks` | **`1`** / **`1`** | **`1`** / **`1`** | 通过 |
| 状态同步（`score` / `gold` / `clicks`） | `5907` / `75` / `1` | `5907` / `75` / `1` | 通过 |
| 右面板点击后 DOM `#right_gold` / `#right_clicks` | `金币：75` / `点击：1` | `金币：75` / `点击：1` | 通过 |
| 点击后布局刷新增量（左面板 / 右面板） | **`0`** / **`+1`** | **`0`** / **`+1`** | 通过 |
| GPU 回读右面板像素变化 `rightClickDiffPixels`（C++ == PIL） | `324 px`（金 `209` + 点 `115`） | `349 px`（金 `217` + 点 `132`） | 通过 |
| GPU 回读左面板像素变化 `leftClickDiffPixels`（C++ == PIL） | **`0 px`** | **`0 px`** | 通过 |

### 3.3 硬件零错误、零泄漏与帧摘要

| 后端 | 断言数 / 失败 | GPU 错误 / 校验 | 显存 / RHI 残留 | Foundation 堆泄漏 | Frame 0 / 1 / 2 / 3 PNG SHA-256（前 12 位） |
| --- | --- | --- | --- | --- | --- |
| RTX 2070 Vulkan 1.3 | `88 / 0` | `validation=1 errors=0 warnings=0 hazards=0`（`pipelines=2 barriers=34`） | `allocations=0 blocks=0 live=0 pending=0` | `leaks=0 bytes=0 invalid=0` | `80435f98fd6d` / `6833afd105a3` / `6833afd105a3` / `0d3233fda4e1` |
| Headless Chrome 158 WebGL2 | `88 / 0` | `glError=0 lost=false` | `live=0 pending=0` | `leaks=0 bytes=0 invalid=0` | `4408676a26aa` / `570c1ac65637` / `570c1ac65637` / `a328466cb225` |

> 说明：Native 端使用 Win32 GDI `Microsoft YaHei` 抗锯齿光栅化，Chrome WebGL2 端使用浏览器 Canvas 2D `Microsoft YaHei` 光栅化，两端同字号抗锯齿边缘覆盖略有差异（如点击后右面板变化分别为 `324 px` 与 `349 px`），各自端内均满足 C++ 与 PIL 100% 精确一致、未受影响面板 0 像素变化及坏绑定前后 0 像素污染。

## 4. ADR-0012 零 STL、依赖纯度与仓级门禁

- **源码静态审计**：`tests/data03_ui_autobind/` 全部 6 个自有 C++/H 文件通过 `scripts/check_docs.py::cpp_violations`（0 违规），0 处 STL 头文件或容器。
- **编译与符号隔离**：`compile_commands.json` 核验 Native/Web 自有测试翻译单元均携带 `-fno-exceptions -fno-rtti` 且零 `RmlUi` 供应商头泄漏；`nm -C` / `llvm-nm -C` 核验自有目标零 `Rml::` 及 STL 容器符号；双端链接图均确证链接真实 `libnova_ui.a`、`librmlui` 与对应硬件 RHI 后端，零 FreeType / LunaSVG / rlottie 符号；RmlUi `CMakeCache.txt` 裁剪项全部核验通过。
- **仓级门禁**：`python -B scripts/check_docs.py` 与 `python -B -m unittest discover -s scripts -p "test_*.py"`（54/54 OK）全部退出 `0`。
