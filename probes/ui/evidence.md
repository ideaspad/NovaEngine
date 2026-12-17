# TEST-001-02 RmlUi 去 FreeType 双端探针实验记录（RML-01..05）

本记录遵循 [实验记录模板](../../docs/templates/EVIDENCE.md) 与 [验证标准 §2.3](../../docs/roadmap.md)，覆盖 `TASK-001-02`（FR-001-02 / TEST-001-02 / P0-2 / RML-01..05）。

## 1. 身份与基线

| 项目 | 记录值 |
| --- | --- |
| 日期 / 运行号 | 2026-12-15 / `run-20261215` |
| 执行者 / 复核人 | UI Owner (`NovaLead-UI`) / 待独立复核 |
| 关联追踪 | `TASK-001-02` · `FR-001-02` · `TEST-001-02` · `PRD-003` · `ADR-0006` · `ADR-0012` · `P0-2` |
| 覆盖子项 | `RML-01`、`RML-02`、`RML-03`、`RML-04`、`RML-05` |
| 设备行 | 本机 Windows 开发机（Windows x64 Native + Node wasm32）；未占用微信真机 |
| 前次记录 | 无（`TASK-001-02` 首轮正式运行） |
| 依赖交接基线 | `C:\AA\.temp\NovaEngine\TASK-001-00\review-20261215\first`（`manifest.json` SHA-256：`42ff478461e763f755e49596ae2143676fedef7608b30b78b23660acb82a2bfa`） |
| 锁定第三方源码 | `RmlUi` commit `58c751531f4c1a1eb2dc56f409b8e8a323a0c9ad`（MIT，0 本地补丁，`git status --short` 为空），本地路径 `C:\AA\.temp\NovaEngine\deps\rmlui-58c75153` |
| 产物目录 | `C:\AA\.temp\NovaEngine\TASK-001-02\run-20261215\`（`manifest.json` SHA-256：`31651c96318785ecfa7341338446cef7d1aa49a6a38b221d6514fb0e7a0995be`） |

## 2. 预登记输入与断言

- **输入日志**：通过 `probes/common/replay.py` 的 `replay.consume(baseline_dir, "RmlUi")` 消费经复核的 `TASK-001-00` 通用输入 `input.json`（SHA-256：`a6c86e3b76a6a27f26d3e0e8fe49177b5b470975b1f79280a17b316d14741aee`，6 局、70 步：`idle`、`single`、`restart`、`adjacent`、`gap`、`same_tick`）。
- **固定步长与初始快照**：60 Hz 逻辑步，起始 `tick=0, score=0, x=360, y=640, sequence=0, events=0`，无随机数、无墙钟输入（`NovaSystemInterface` 使用确定性步进时钟）。
- **界面源码**：[hud.rml](hud.rml)（SHA-256：`4d76e964645a5ecdba153e98e36dfb43e66dc0781cc1eb4cc4bfb0a401d6017c`）与 [hud.rcss](hud.rcss)（SHA-256：`19bb72fac2abb890d7afd01496ac2dacc4f8d26eba7a05cd99d6547362660654`），含中文按钮“加分”（`#btn_add_score`）、分数标签“得分 {{ score }}”（`#score_label`）、中英混排标签与 `overflow: hidden` 裁剪盒（`#clip_box`）。
- **压缩参数**：Brotli `quality=11, lgwin=22`（Node 26.8.1 内置 Brotli 1.2.0），逐发布文件单独压缩。
- **判据与允许误差**：
  1. `RML-01`：两端关闭 FreeType、SVG、Lottie；`CMakeCache.txt`、链接图（`.map`）与符号表均零命中 `FT_Init_FreeType` / `freetype` / `lunasvg` / `rlottie`；重开禁用项或注入禁用符号能被明确检出。
  2. `RML-02`：无 FreeType 自定义 `Rml::FontEngineInterface`，中英混排与数字按整数像素对齐（允许误差 0 px），1 px Padding 装箱；缺字返回占位并计数，补绘后递增 `GetVersion()` 并触发几何重建。
  3. `RML-03`：自定义 `Rml::RenderInterface` 逐字段转换为 20 B `NovaVertex2D`，校验索引边界，记录按钮盒、绘制命令与 `clip_box` 裁剪区；释放并复用同槽纹理后，旧代际句柄必须被拒绝且零命中新纹理页。
  4. `RML-04`：点击按钮内部触发 Host A（`score += 10, x += 16`）、HUD 变为 `"得分 10"` 且**每次点击仅触发 1 次重排**；点击按钮边缘外不改分且零得分事件；Windows x64 与 Node wasm32 的布局盒、绘制命令数及 70 步轨迹 100% 逐字段一致。
  5. `RML-05`：按同一经复核 `TASK-001-00` 空壳（`578 B` raw / `351 B` Brotli）核算原始与 Brotli 增量；传入不匹配基线指纹时拒绝作差。

## 3. 构建与环境

- **主机环境**：Windows 10 `10.0.19045-SP0` x64，Python `3.11.0`，CMake `3.27.0-rc4`，Ninja `1.13.1`，MinGW `g++ 15.1.0`（`F:\w64devkit\bin\g++.exe`），GNU `objdump 2.44` / `nm 2.44`，Emscripten `3.1.41`（`71634e036d20209a5d81c2b2171e145b44de1e12`），`emnm.BAT`，Node `v26.8.1`，Brotli `1.2.0`。
- **关键构建开关**：
  - `RmlUi`：`BUILD_SHARED_LIBS=OFF`、`RMLUI_FONT_ENGINE=none`、`RMLUI_SVG_PLUGIN=OFF`、`RMLUI_LOTTIE_PLUGIN=OFF`、`RMLUI_SAMPLES=OFF`、`RMLUI_LUA_BINDINGS=OFF`、`RMLUI_TRACY_PROFILING=OFF`、`RMLUI_PRECOMPILED_HEADERS=OFF`、`RMLUI_CUSTOM_RTTI=ON`、`RMLUI_THIRDPARTY_CONTAINERS=OFF`。
  - **GCC 15.1.0 实测兼容记录（零补丁）**：锁定提交的 `RmlUi 6.1` 在默认 `RMLUI_THIRDPARTY_CONTAINERS=ON` 下编译 `Include/RmlUi/Core/Containers/robin_hood.h` 时，因上游缺少 `#include <cstdint>` 触发 GCC 15.1.0 报错（`#error Unsupported bitness` / `'uint32_t' does not name a type`）。本探针采用上游官方选项 `-DRMLUI_THIRDPARTY_CONTAINERS=OFF` 绕过，**未对锁定 `RmlUi` 源码施加任何本地补丁**。
  - Nova 自有桥接目标 `nova_ui_probe`：C++20、`-O2 -Wall -Wextra -Werror -fno-exceptions -fno-rtti`；Windows x64 链接 `-static-libgcc -static-libstdc++ -Wl,--no-insert-timestamp -Wl,-Map,nova_ui_probe.map`；Emscripten wasm32 链接 `-O2 -sMODULARIZE=1 -sEXPORT_NAME=createNovaUiProbe -sENVIRONMENT=node,web -sALLOW_MEMORY_GROWTH=1 -sFILESYSTEM=0 -sASSERTIONS=0 -Wl,-Map,nova_ui_probe.map`（无 LTO）。
  - 缓存状态：从全新空目录 `C:\AA\.temp\NovaEngine\TASK-001-02\run-20261215` 干净构建，沿用本机 Emscripten 系统库缓存。

### 复现命令（在 `C:\AA\tools\GameEngine` 执行）

```powershell
python -B probes/ui/run.py --output C:\AA\.temp\NovaEngine\TASK-001-02\run-20261215
python -B -m unittest discover -s probes/ui -p "test_*.py" -v
python scripts/check_docs.py
python -B -m unittest discover -s scripts -p "test_*.py"
```

## 4. 逐项实测证据与判定

| 子项 | 状态 | 正例实测 | 反例与恢复实测 |
| --- | --- | --- | --- |
| **ADR-0012 边界** | **通过** | `scripts/check_docs.py` 退出 0（`probes/ui/` 零 STL 违规）；公共头 [nova_ui_probe.h](nova_ui_probe.h) 在无 RmlUi 包含路径且带 `-nostdinc++` 下由 `g++` 与 `em++` 单独编译均退出 0 | 私有桥（`rml_font_bridge.*`、`rml_render_bridge.*`、`nova_ui_probe.cpp`）仅使用 RmlUi 回调接口参数与 Nova 固定数组/结构体，未自行构造或引用任何 `std::` 容器 |
| **RML-01 裁剪第三方依赖** | **通过** | Windows x64（`CMakeCache.txt` + `nova_ui_probe.map` 2,345,415 B + `objdump -p` + `nm --defined-only librmlui.a` 11,695 符号行）与 wasm32（`CMakeCache.txt` + `nova_ui_probe.map` 1,638,187 B + `emnm.BAT --defined-only librmlui.a` 7,785 符号行）均零命中 `FT_Init_FreeType` / `freetype` / `FontEngineInterfaceDefault` / `lunasvg` / `rlottie` | 真实运行 `cmake -DRMLUI_FONT_ENGINE=freetype` 配置退出 1 拒载；审计函数对 `RMLUI_SVG_PLUGIN=ON`、`RMLUI_LOTTIE_PLUGIN=ON` 及合成 `FT_Init_FreeType` / `lunasvg` / `rlottie` 符号 100% 检出 |
| **RML-02 接入字体回调** | **通过** | 自定义 `NovaRmlFontEngine`（256×256 单页、1 px Padding、27 字形入集、0 UTF-8 解码错误）；20 px 实测宽度：`"加分"`=40 px、`"得分 10"`=70 px、`"Score 10"`=82 px、`"得分 10 / Score 10"`=182 px，`pixelAligned=1` | 拦截 U+5206（`'分'`）后触发占位（`missingBefore=3`, `placeholderBefore=2`, `"得分 0"` 宽度退为 50 px，`versionBefore=2`）；解除拦截并补绘后 `versionAfter=3`、`refilledAfter=1`、宽度恢复 60 px，RmlUi 通过 `GetVersion()` 检测到版本变更并重建几何（`geometryRegenerated=1`） |
| **RML-03 收集绘制命令** | **通过** | `NovaRmlRenderInterface`（20 B `NovaVertex2D`、`invalidIndexRejections=0`）：初始/终态每帧 7 条 Draw（92→100 顶点、138→150 索引）；按钮盒 `(56,164,200,68)`、得分盒 `(56,56,360,28)`、裁剪盒 `(56,124,140,28)`；`clip_box` 实测触发 `EnableScissorRegion`/`SetScissorRegion`，捕获裁剪区 `(56,124,140,28)` 与布局盒逐像素一致 | 释放纹理句柄 `4098`（槽 1 代 1）并复用同槽分配 `8194`（槽 1 代 2，`reusedSameSlot=1`）；提交过期句柄 `4098` 被明确拒绝（`staleRejected=1`, `staleRejectionCountAfter=1`）且新纹理命中次数保持 0；随后提交 `8194` 正常命中（`newAccepted=1`, `newTextureDrawHits=1`） |
| **RML-04 绑定点击与改分** | **通过** | `DataModel` `"nova_hud"` 绑定 `score` / `sprite_x` 与 `add_score()`：点击按钮中心 `(156, 198)` 产生 `scoreEventDelta=1`、**`relayoutDelta=1`**、`score=10`、`x=376`，HUD 文本由 `"得分 0"` 更新为 `"得分 10"`；`input.json` 全部 6 局 70 步回放通过，Windows x64 与 Node wasm32 全部布局盒、绘制命令与逐步轨迹 100% 一致 | 点击按钮左/右/下边缘外 1 px（`(55,198)`、`(257,198)`、`(156,233)`）均触发 `scoreEventDelta=0`，`score=0`、`x=360`，HUD 保持 `"得分 0"` |
| **RML-05 对照打包成本** | **通过** | 见下表：相对经复核 `TASK-001-00` 空壳准确核算原始与 Brotli 增量，单测与驱动均通过 | 传入篡改基线指纹（`0000...` 与 `ffff...`）均抛出 `ValueError` 拒绝作差 |

## 5. 打包体积与增量对照（RML-05）

固定 Brotli 参数 `quality=11, lgwin=22`（Brotli 1.2.0），基线为经复核 `TASK-001-00` 空壳（`manifest.json` SHA-256：`42ff478461e763f755e49596ae2143676fedef7608b30b78b23660acb82a2bfa`）：

| 发布文件 / 口径 | TASK-001-00 基线 (Raw / Brotli) | RmlUi UI 探针 (Raw / Brotli) | 净增量 Delta (Raw / Brotli) | 产物 SHA-256（探针） |
| --- | ---: | ---: | ---: | --- |
| `.wasm` 主体 | `578 B` / `351 B` | `1,006,573 B` / `283,267 B` | `+1,005,995 B` / `+282,916 B` | raw: `2d6f69b2...98b6` · br: `7641a704...bc55` |
| `.js` 胶水（Emscripten） | `0 B` / `0 B` | `19,596 B` / `5,001 B` | `+19,596 B` / `+5,001 B` | raw: `a3dc2c97...bcc1` · br: `68e117bc...3b8a` |
| **合计（WASM + JS 胶水）** | **`578 B` / `351 B`** | **`1,026,169 B` / `288,268 B`** | **`+1,025,591 B` / `+287,917 B`** | 见 `run-20261215/manifest.json` |

> **说明**：`nova_ui_probe.wasm` 压缩后 `283,267 B`（约 283 KB），约占 1,200,000 B 同壳参考红线的 23.6%。本探针尚未链接 `daScript` 与真实图形后端，上述数值仅作单模块对照证据，不代表最终同壳组合总量或 1.2 MB 最终判定。

## 6. 明确未覆盖范围与后续条件

以下范围在本任务（`TASK-001-02` / 本机无 GPU 与无真机）**未覆盖**，不得由本结果外推：
1. **真实宿主字形光栅化**：当前 `NovaRmlFontEngine` 使用确定性位图与度量桩验证 RmlUi 接口契约、1 px Padding 装箱、UTF-8 解码与缺字回填流程；**未覆盖**微信小游戏宿主 `Canvas 2D` 中文字形光栅化、实际中文字体回退耗时、真实抗锯齿与多页图集 LRU 淘汰压力（留待 `TASK-001-03` / `E04`）。
2. **真实 GPU 渲染与视觉回读**：`NovaRmlRenderInterface` 验证了几何编译、20 B 顶点转换、裁剪区替换与代际纹理拦截；**未覆盖** Vulkan 1.3 / WebGL2 实际绘制、预乘 Alpha 混合像素回读与旋转裁剪模板（留待 `TASK-001-04` / `E03` / `E04`）。
3. **微信真机与同壳组合**：**未覆盖**微信真机基础库加载、`daScript` + `RmlUi` 同壳组合体积/内存/冷启动预算（留待 `TASK-001-03` / `TASK-001-05` / `TASK-001-07`）。

## 7. 结论与复核交接

- **单项结论**：`RML-01`、`RML-02`、`RML-03`、`RML-04`、`RML-05` 在本机双端（Windows x64 MinGW GCC 15.1.0 + Node Emscripten wasm32 3.1.41）全部**通过**，满足 `TASK-001-02` 送审条件，建议推进至独立复核（`Review`）。
- **独立复核入口**：在干净目录运行第 3 节全部四条命令，核对 `manifest.json` 中的 `rml01Audit`、`standalonePublicHeaderCheck`、`crossTargetParity=true`、`packaging` 增量与 `probes/ui/test_ui_probe.py` 全量单测。

## 8. 2026-12-15 独立复核签收（PASS）

由集成负责人（独立于实现子智能体 `NovaLead-UI`）核验 [nova_ui_probe.h](nova_ui_probe.h) 独立包含编译（`g++` / `em++` 带 `-nostdinc++` 且不含 RmlUi 路径均退出 0）、`probes/ui/test_ui_probe.py`（5/5 通过）、`scripts/check_docs.py`（零 ADR-0012 违规）及 `run-20261215/manifest.json`（锁定 RmlUi 提交 `dirty=false`，双端 6 局 70 步一致，WASM Brotli `283,267 B`），准予签收 `TASK-001-02`（`RML-01..05`）为 **Done**。真实微信 Canvas 2D 光栅化与真实 GPU 渲染按第 6 节保留未覆盖声明。
