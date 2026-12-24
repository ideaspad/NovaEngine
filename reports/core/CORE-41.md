# CORE-41 任务证据记录：字形缓存、回退、彩色 Emoji 与分配/上传失败恢复实测验证

按 [核心验收矩阵 CORE-41](../../docs/engineering/CORE_ACCEPTANCE.md#core-41)、[证据模板](../../docs/templates/EVIDENCE.md) 与 [研发交付与验收标准](../../docs/engineering/DEFINITION_OF_DONE.md) 归集本轮实测、反例、故障注入与零 STL C++20 探针证据。本任务写集严格限定为 `reports/core/CORE-41.md`（零修改 `engine/ui/glyph_atlas.cpp`、`engine/ui/rmlui_font_bridge.cpp`、`tests/font_runs/` 及任何其他源码，完整保留 2026-12-21 `high20-lead` `C13-1220-audio` Review 锁）。

> **结论摘要**：**CONDITIONAL PASS / PARTIAL（字形缓存、中英混排、缺字回退、DirectWrite COLR RGBA8 彩色 Emoji、强制扩容与 LRU 回收、字体选择/测量与实际字形位置逐像素对齐、R8 分配与上传/提交/OOM 失败保旧重试全部实测通过；另暴露 1 项位于受锁源码 `engine/ui/glyph_atlas.cpp` 的精确彩色预算扩容失败重试缺口 G-01，复杂文本诚实保持 `certified = false`）。**
> - **已实测通过**：`tests/font_runs/` MSVC x64 CTest **5/5 PASS**（`font_runs`、`locale` `77,758` 断言、`dwrite_bridge`、`table_capacity`、`ui_directwrite` `live=0`）；`shells/windows_dx12` `win32_glyph`（`nova_win32_glyph_tests.exe`）**PASS**；MSVC x64 `nova_ui_tests.exe` **18/18 单元 + G11/C15 全通过**；`tests/ui/verify.py` Emscripten WASM32 **18/18 单元 + C15 四专项 + 4/4 公共头零 STL/RmlUi 纯度 + 零 FreeType/SVG/Lottie 审计全通过**；Headless Chrome `159.0.8154.113` Canvas2D 探针 **PASS**（`NOVA_CANVAS_PASS rtl=197 cluster=23 emoji=55`）；仓外零 STL C++20 专项探针 `probe_core41.cpp` **222/222 断言通过、0 泄漏、0 悬挂引用**。
> - **诚实保留缺口（受 `high20-lead` Review 锁，未改源码）**：**G-01（P1）**——在精确两页彩色预算（`colorMaxPages=2, colorMemoryBudgetBytes=2*colorPageBytes=32,768 B`）下，`DynamicGlyphAtlas::ResolveColorImpl`（[glyph_atlas.cpp](../../engine/ui/glyph_atlas.cpp#L1243-L1275)）在 `CreateColorPageTexture` 失败后未回滚 `m_stats.colorMemoryBytesAllocated` 且未释放 `newPage.pixelsRgba8`，导致旧彩色页 0 虽保持完好且退出零泄漏，但清除故障后重试扩容页 1 被 `withinBudget` 永久阻塞（宽松预算下重试正常）。
> - **复杂文本诚实状态**：`UiTextParagraphLayout::certifiedShaping == false`、`UiWebCanvasTextCapabilities::certifiedShaping == false`、`i18n::ComplexTextCapabilities::certified == false`、`i18n::ParagraphLayoutResult::certified == false` 全部实测保持 **`false`**；Chrome 159 `TextMetrics` 扩展 API（`getIndexFromOffset`/`getSelectionRects`/`getTextClusters`/`getActualBoundingBox`）实测全为 `absent`。领域 13/15 维持 `L3`（不自行晋级 `L4`）。

---

## 任务与预登记

| 项目 | 填写一次，变更时保留旧版本 |
| --- | --- |
| 归属 | [25 领域交付总表](../../docs/engineering/PRODUCTION_READINESS.md) 领域 `13 Localization`（当前 `L3`）与关联领域 `15 UI`（当前 `L3`）；主责 `CORE-41` / `C13-01`（`TASK-009-08`）；关联 `FONT-01..06`、`C15-01`、`DATA-02`、`DATA-03`；需求 `PRD-003`、`PRD-005`（[PRD](../../docs/product/PRD.md)）；台账 [core-work.md](../../specs/core-work.md)、[009-industrial/work.md](../../specs/009-industrial/work.md)；基线修订 `f82b667d938374c34b20fa7f81fda259df2e9ffa`（`f82b667`）；Claim owner `7ec40b9c-a2ca-406b-9d93-fde2418fe34c`；前次记录 [tests/ui/evidence.md](../../tests/ui/evidence.md) |
| 验收范围 | 交付物：`reports/core/CORE-41.md`（纯验收实测与证据报告，零仓内源码修改）及仓外零 STL C++20 专项探针 `%TEMP%\nova-core-41\probe_core41.cpp`。正式消费者：`UiSystem` / `NovaRmlFontEngine`（[rmlui_font_bridge.cpp](../../engine/ui/rmlui_font_bridge.cpp)）、`DynamicGlyphAtlas`（[glyph_atlas.cpp](../../engine/ui/glyph_atlas.cpp)）、`Win32GlyphRasterizer`（[win32_glyph.cpp](../../engine/ui/win32_glyph.cpp)）、`WebCanvasGlyphRasterizer`（`engine/ui/web_canvas_glyph.cpp`）及 `Runtime2DApp` / Windows DX12 宿主（`shells/windows_dx12/`）。适用目标：Windows x64 MSVC 19.44（DirectWrite + RmlUi 6.1 + `NullDevice` / `FaultInjectingDevice`）、Emscripten wasm32（Node `v26.13.0` + `NullDevice`）、Headless Chrome `159.0.8154.113` Canvas2D。排除/未测范围：Android（GLES3/Vulkan 及 `StaticLayout` JNI 真机）、iOS（CoreText/Metal 真机）、移动真机浏览器与真实物理 GPU 渲染帧像素回读 |
| 预期 | 1. **混排与彩色 Emoji**：中英混排（`Hi中文41`）、缺字/未分配码点（`U+0378`、`U+10FFFF`、`0x110005`）回退至页 0 保留占位符且计数准确递增；真实 DirectWrite COLR Emoji（`U+1F600`、`U+1F680`、ZWJ `👨‍💻`）进入 RGBA8 彩色页含真实彩色像素（`R!=G \|\| G!=B`）与 1px 透明防渗边，单色拉丁/中文回退至 R8 页；复杂文本诚实保持 `certified == false`。<br>2. **字体选择、测量与实际位置一致**：不同系统字体（`Segoe UI`、`Consolas`、`Microsoft YaHei`、`Calibri`）返回不同 `actualFontId` 与布局宽度；混排文本 `UiSystem::MeasureText`、`GetElementRect`、逐字 `advancePx` 求和与 `Graphics2D::MeshVertices()` 实际输出四边形坐标（`x0/y0/x1/y1`，误差 `<0.01 px`）及图集 UV 采样 R8 覆盖哈希逐字节一致；RmlUi 彩色 Emoji 四边形 UV 精确映射至 RGBA8 彩色页彩色像素。<br>3. **强制扩容与回收**：紧容量 64×64 双页 R8 与 RGBA8 图集满页后扩容至页 1；在途 GPU 上传或读者 Pin 期间严格阻塞驱逐（返回占位符、页代次不变）；解除保护后按 LRU 回收闲置页、递增 `pageGeneration`、拒绝陈旧代次 `PinPage`/`NotifyPageSubmitted`，并在下帧自动重建 RmlUi 网格 UV（零陈旧采样）。<br>4. **分配/上传失败恢复与零泄漏**：注入 R8 扩页 `CreateTexture` 失败、脏矩形 `WriteBuffer`/`Submit` 失败、彩色页 `CreateTexture` 失败、RmlUi 回调上传失败与 `HeapAllocator` OOM，旧页保持完好且可继续正常绘制；清除故障后重试成功，退出后 RHI 活跃纹理/缓冲均为 `0`，`HeapAllocator` `ActiveCount == 0`、`ActiveBytes == 0`、`InvalidDeallocationCount == 0` |
| 输入 | 冻结源码修订 `f82b667d938374c34b20fa7f81fda259df2e9ffa`，工作区干净（`0` 本地源码补丁）。锁定无补丁 RmlUi 6.1 提交 `58c751531f4c1a1eb2dc56f409b8e8a323a0c9ad`。全部构建、缓存与探针输出隔离于 `%TEMP%\nova-core-41\`：<br>- `tests/font_runs/`：DirectWrite 布局、阿拉伯/希伯来/组合音标/ZWJ Emoji/7 语种 UI 标签/字距/条带折叠/4096 行 CSV 表容量与 RmlUi 全链路输入。<br>- `shells/windows_dx12/tests/test_glyph.cpp`：`Microsoft YaHei` `U+661F` 64px@2x、`nonexistent-font` 110 CJK 码点回退、空格/ZWSP/代理项/非法参数负例。<br>- `tests/ui/test_ui.cpp`（WASM + MSVC）：UI-01..03、GEOM-01..03、FONT-01..06、MODEL-01..04、HUD-01..02、G11-CORE/HUD、C15-ATLAS/LOCALE/SERVER/COST。<br>- `%TEMP%\nova-core-41\probe_core41.cpp`（SHA-256 `094D72978D8AB401...`）：确定性无随机种子 4 组综合用例（222 项检查） |

---

## 运行与复测

### 轮次 1 — `tests/font_runs/` MSVC x64 全量 CTest（含 `NOVA_FONT_RUNS_UI=ON`）

| 项目 | 实测记录 |
| --- | --- |
| 身份 | 日期：`2026-12-24`；运行号：`CORE41-20261224-FONTRUNS-MSVC-01`；执行者：`core-41`（`7ec40b9c-a2ca-406b-9d93-fde2418fe34c`）；主机：Windows 10 `10.0.19045` x64，Intel Core i9-13900K |
| 构建 | 基线 `f82b667`（0 补丁）；MSVC `19.44.35229.0`（VS 2022 `v17.14.44` x64，`D:\UnityBuildTools2022`）、CMake `4.5.1`、Ninja `1.13.2`、RmlUi `58c75153`（零补丁，FreeType/SVG/Lottie 关闭）；目录 `%TEMP%\nova-core-41\font_runs_msvc`；开关 `-G Ninja -DCMAKE_BUILD_TYPE=Release -DNOVA_FONT_RUNS_UI=ON -DRMLUI_SOURCE_DIR=C:/Users/admin/.nova_toolchains/deps/rmlui-58c75153`。<br>制品 SHA-256：<br>- `font_runs.exe` (`94,208 B`): `85AD55929CB9A2E62543A503EC535412F9B9F686A85104A15890C37BC4AACB4E`<br>- `dwrite_bridge_tests.exe` (`330,240 B`): `1E84D7B9917B1A5C66EA43D5FFE0F36BC6D73273CB09DEF331F83092F809E0F5`<br>- `font_tables.exe` (`95,744 B`): `645D213F166D52642A77460F884BEED8738B9F1ABE05B79DF629390C04D9E803`<br>- `font_runs_ui.exe` (`1,813,504 B`): `4535A35A59163DDAC67667ACCEDBD40263BBD210F92015B6B2C52224AF6FE3EE` |
| 环境 | Windows 10 `10.0.19045` x64；真实 Windows DirectWrite 系统字体集合（`Segoe UI`、`Microsoft YaHei`、`Segoe UI Emoji` 等）+ `NullDevice` + `Graphics2D`；本地离线执行 |
| 执行 | 命令：`cmd.exe /c "\"D:\UnityBuildTools2022\VC\Auxiliary\Build\vcvars64.bat\" && cmake -S tests/font_runs -B \"%TEMP%\nova-core-41\font_runs_msvc\" -G Ninja -DCMAKE_BUILD_TYPE=Release -DNOVA_FONT_RUNS_UI=ON -DRMLUI_SOURCE_DIR=\"C:/Users/admin/.nova_toolchains/deps/rmlui-58c75153\" && cmake --build \"%TEMP%\nova-core-41\font_runs_msvc\" --parallel 8 && ctest --test-dir \"%TEMP%\nova-core-41\font_runs_msvc\" --output-on-failure --verbose"` → **退出码 0**（**5/5 PASS**，3.35 s）：<br>1. `font_runs`（1.02 s）：`NOVA_DIRECTWRITE_LAYOUT_PASS`，257 次等长替换 0 分配、增长重试 4097 B、字距缓存与负例拒绝、`DirectWrite mixed RTL width=167, ink=165x35, cluster=18`。<br>2. `locale`（0.66 s）：`NOVA_LOCALIZATION_TESTS groups=12 checks=77758 failures=0`（含 `C13-complex-text ok`）。<br>3. `dwrite_bridge`（0.37 s）：`NOVA_DWRITE_BRIDGE_TESTS_PASS`（组合/代理/Emoji 彩色检测、4 组混合 BiDi 命中往返、多行自动换行、`ERROR_INSUFFICIENT_BUFFER` 保旧重试、真实 DirectWrite COLR RGBA8 打包与上传 `chromaticPx=953`、彩色页预算/围栏/LRU 代次驱逐、0 泄漏）。<br>4. `table_capacity`（0.54 s）：`NOVA_TABLES_PASS live=0`（4096 行上限、溢出拒载保旧）。<br>5. `ui_directwrite`（0.70 s）：`NOVA_FONT_UI_PASS live=0`（6 组方向探测、DirectWrite + COLR RGBA8 Emoji `colorGlyphs=2 chromaticPx=1881`、彩色满池 R8 降级、长条带折叠与失败重试、3 次坏语种回滚保旧重绘、13 语种测量对照、7 语种界面标签、跨页换行重排与回调失败重试） |
| 原始材料 | `%TEMP%\nova-core-41\font_runs_msvc.log` |

### 轮次 2 — `shells/windows_dx12` `win32_glyph` 与 MSVC x64 `nova_ui_tests`

| 项目 | 实测记录 |
| --- | --- |
| 身份 | 日期：`2026-12-24`；运行号：`CORE41-20261224-WIN32-UI-MSVC-01`；执行者：`core-41` |
| 构建 | 基线 `f82b667`；MSVC `19.44.35229.0` x64、CMake `4.5.1`、Ninja `1.13.2`、RmlUi `58c75153`；目录 `%TEMP%\nova-core-41\win32_dx12_msvc`；开关 `-DNOVA_TARGET=windows -DNOVA_BACKEND=D3D12 -DNOVA_BUILD_RHI_BACKENDS=ON -DNOVA_BUILD_UI=ON -DNOVA_BUILD_UI_TESTS=ON -DNOVA_BUILD_SHELLS=ON -DBUILD_TESTING=ON`。<br>制品 SHA-256：<br>- `nova_win32_glyph_tests.exe` (`30,720 B`): `E97D298943B904ED47477ADAD6A918C73CA2DE5D65948662BE4194D9CBCCDDAE`<br>- `nova_ui_tests.exe` (`2,060,800 B`): `DA010A58BDC6B6956C6872B5DAF10228887952F53FCD3E1C6303CB38E3DAF633` |
| 环境 | Windows 10 `10.0.19045` x64；`win32_glyph` 直连真实 DirectWrite；`nova_ui_tests` 使用 `NullDevice` + `Graphics2D` |
| 执行 | 1. `ctest --test-dir "%TEMP%\nova-core-41\win32_dx12_msvc" -R "^(win32_glyph)$" --output-on-failure --verbose` → **退出码 0**（1/1 PASS，1.05 s）：`DirectWrite CJK width=124 height=113 advance=128 opaque=5804 edge=1360 blank=6848`、`PASS Windows DirectWrite`（覆盖未打开拒载、短缓冲拒载保哨兵字节、`Microsoft YaHei` 64px@2x、`nonexistent-font` 110 CJK 回退、空格/ZWSP/孤立代理项/零缩放/内嵌 NUL 负例）。<br>2. `%TEMP%\nova-core-41\win32_dx12_msvc\engine\ui\nova_ui_tests.exe` → **退出码 0**：`PASS G11-CORE`、`PASS G11-HUD pairs=20 hits=2`、`PASS C15-ATLAS`（`delayed_eviction=1 stale_generation_rejected=1 regenerated=1 uv_coverage_matches=3`）、`PASS C15-LOCALE`、`PASS C15-COST cells=500 frames_per_case=20`、`NOVA_UI_TESTS passed_units=18/18 failures=0`（含 `FONT-01..06`） |
| 原始材料 | `%TEMP%\nova-core-41\win32_dx12_msvc.log`、`%TEMP%\nova-core-41\ui_msvc.log` |

### 轮次 3 — `tests/ui/verify.py` Emscripten WASM32（含纯度与第三方裁剪审计）

| 项目 | 实测记录 |
| --- | --- |
| 身份 | 日期：`2026-12-24`；运行号：`CORE41-20261224-UI-WASM-01`；执行者：`core-41` |
| 构建 | 基线 `f82b667`；Emscripten `3.1.56 (57b21b8fdcbe)`、CMake `4.5.1`、Ninja `1.13.2`、Node `v26.13.0`、锁定无补丁 RmlUi `58c751531f4c1a1eb2dc56f409b8e8a323a0c9ad`（`rmluiDirty=false`）；独立 `EM_CACHE` 位于 `%TEMP%\nova-core-41\ui_wasm\em_cache`；默认 64 KiB 栈 + `-sSTACK_OVERFLOW_CHECK=2`。<br>制品 SHA-256：<br>- `nova_ui_tests.js` (`71,877 B`): `162101D6183FD179E1A19A507F5AB0674DFFF6CB6B0B54758920D6AEF173226B`<br>- `nova_ui_tests.wasm` (`2,356,409 B`): `E2FE72CE4F47DA7140B90FBB227F09FDE28BBFD253AFF76406B4BFD7CD482883` |
| 环境 | Windows 10 x64 + Node `v26.13.0`（wasm32 无头运行时）；离线本地执行 |
| 执行 | 命令：`python -B tests/ui/verify.py --output "%TEMP%\nova-core-41\ui_wasm"` → **退出码 0**（3m 04s）：<br>- 4/4 公共头（`glyph_atlas.hpp`、`ui.hpp`、`ui_dom.hpp`、`ui_system.hpp`）无 RmlUi 包含路径独立 `-fsyntax-only -H` 编译通过，零 RmlUi/STL/Win32 泄漏；<br>- `CMakeCache.txt`、`nova_ui_tests.map`（`15,377,320 B`）与 `librmlui.a` `emnm` 审计通过，零 FreeType / LunaSVG / rlottie 符号；<br>- 运行输出：`C15_STACK bytes=65536`、`PASS G11-CORE full_rebuilds=1 dirty_uploads=3 dirty_bytes=82480 wait_idle=0`、`PASS G11-HUD pairs=20 hits=2`、`PASS C15-ATLAS clip_rejected=1 cached=1 submitted_chunks=2 failed_chunk=3 upload=2 last_sample=5 delayed_eviction=1 stale_generation_rejected=1 regenerated=1 uv_coverage_matches=3`、`PASS C15-LOCALE`、`PASS C15-SERVER rollback=321`、`PASS C15-COST`、`PASS FONT-01..06`（`FONT-04 dirty_bytes=2695 full_page=16384 inflight_blocked=1`，`FONT-05 evicted=3 font_ver=4 return_missing=0`）、`NOVA_UI_TESTS passed_units=18/18 failures=0` |
| 原始材料 | `%TEMP%\nova-core-41\ui_wasm.log`、`%TEMP%\nova-core-41\ui_wasm\{verify_report.json,costs.json,costs.txt,wasm_run_tests.log}` |

### 轮次 4 — Headless Chrome 159 Canvas2D 宿主探针与 TextMetrics 能力实测

| 项目 | 实测记录 |
| --- | --- |
| 身份 | 日期：`2026-12-24`；运行号：`CORE41-20261224-CHROME-CANVAS-01`；执行者：`core-41` |
| 构建 | 基线 `f82b667`；Emscripten `3.1.56`（`-std=c++20 -O2 -fno-rtti -fno-exceptions -Wall -Wextra -Werror -DNOVA_SHIPPING=1`），编译 `tests/font_runs/web.cpp` + `engine/ui/glyph_atlas.cpp` + `engine/ui/web_canvas_glyph.cpp`；制品 `run.js`（`42,259 B`，SHA-256 `E2C9C0F50E36EF92B9A1F8ACE76B6D898A5AD33BD29DCCCAA9BCD2239FD93191`） |
| 环境 | Windows 10 x64；Headless Chrome `159.0.8154.113`（`--headless --disable-gpu`，隔离 `--user-data-dir`，本地 `file://` 离线） |
| 执行 | 1. `python -B tests/font_runs/browser.py --out "%TEMP%\nova-core-41\chrome_canvas_probe" --chrome "C:\Program Files\Google\Chrome\Application\chrome.exe"` → **退出码 0**：`NOVA_CANVAS_PASS rtl=197 cluster=23 emoji=55`（含字距 `0/5/-2` 确认与 `±4096/±4097/INT32_MIN/INT32_MAX` 越界拒载）。<br>2. `python -B tests/font_runs/browser.py --out "%TEMP%\nova-core-41\chrome_canvas_caps" --chrome "C:\Program Files\Google\Chrome\Application\chrome.exe" --capabilities` → **退出码 0**：全部 8 组 Canvas2D 样本 `getIndexFromOffset`/`getSelectionRects`/`getTextClusters`/`getActualBoundingBox` 均为 `"absent"`，24 组 DOM 对照 `invalidHits=[]`（`capabilities.json` `53,791 B`，SHA-256 `14DA0E235B417080...`） |
| 原始材料 | `%TEMP%\nova-core-41\chrome_canvas_probe.log`、`%TEMP%\nova-core-41\chrome_canvas_caps\capabilities.json` |

### 轮次 5 — 仓外零 STL C++20 专项探针 `probe_core41.cpp`（四组场景 222 项检查）

| 项目 | 实测记录 |
| --- | --- |
| 身份 | 日期：`2026-12-24`；运行号：`CORE41-20261224-PROBE-01`；执行者：`core-41` |
| 构建 | 基线 `f82b667`；MSVC `19.44.35229.0` x64；编译选项 `/nologo /MD /std:c++20 /O2 /W4 /WX /EHs-c- /GR- /utf-8 /DNOVA_RHI_ENABLE_TEST_HOOKS=1`（严格零 STL：仅包含 Foundation 容器与 `<math.h>`/`<stdint.h>`/`<stdio.h>`/`<string.h>`），链接轮次 1 已建 `nova_ui.lib`/`nova_localization.lib`/`nova_renderer_2d.lib`/`nova_rhi.lib`/`nova_foundation.lib`/`rmlui.lib`/`win32_glyph.cpp.obj`/`dwrite.lib`/`user32.lib`。<br>制品 SHA-256：<br>- `probe_core41.cpp` (`58,490 B`): `094D72978D8AB401AE8A0736F6AAE9B720870BF9AA98DE9911AA96BEE901F88D`<br>- `probe_core41.exe` (`1,814,528 B`): `7CD5C85DB7082DB15EF3547FCCC86FE2F5D6EDDC21E0DA4B7188F61EB6B8BD1B` |
| 环境 | Windows 10 `10.0.19045` x64；真实 DirectWrite + `UiSystem` (RmlUi 6.1) + `Graphics2D` + `NullDevice` + 自定义零 STL `FaultInjectingDevice`（继承 `rhi::DeviceBase`）与 `FaultAllocator`（包装 `HeapAllocator`） |
| 执行 | 运行 `%TEMP%\nova-core-41\probe_core41.exe` → **退出码 0**（**222/222 检查通过，0 失败**）：<br>- `CASE1_PASS mono=6 missing=3 colorGlyphs=3 chrom1=953 chrom2=382 certifiedShaping=0 c13Certified=0`<br>- `CASE2_FONT_SEL calibriW=28 consolasW=72 fmSegoe=0x2f640 fmConsolas=0x7640 fmYaHei=0x1e640`<br>- `CASE2_PASS segoeW=28 consolasW=72 mixedBoxW=116 measuredW=116 sumAdv=116 emojiBoxW=44 emojiChrom=758`<br>- `CASE3_PASS r8Pages=2(p0=6,p1=9) r8Evicted=1 colorPages=2 colorEvicted=1 liveColor=5`<br>- `CASE4_COLOR_RML_RETRY ok=1 items=1 verts=4`<br>- `CASE4_OBSERVED_GAP tight_color_budget_retry_blocked=1 activeColorPages=1 colorMemoryBytesAllocated=32768 budget=32768`<br>- `CASE4_PASS texFails=4 writeFails=1 submitFails=1 submitsOk=7 liveTex=0 liveBuf=0 tightBug=1`<br>- `PROBE_CORE41_SUMMARY checks=222 failures=0 tight_color_budget_gap=1 ok=1` |
| 原始材料 | `%TEMP%\nova-core-41\probe_core41.cpp`、`%TEMP%\nova-core-41\probe_core41.log` |

---

## 核心验收项实测明细

| 验收维度 | 输入与测试入口 | 实测观测 | 判定 |
| --- | --- | --- | --- |
| 1. 混排中英 + 缺字回退 + 彩色 Emoji (RGBA8) | `probe_core41` Case 1 + `dwrite_bridge` + `ui_directwrite` + `win32_glyph` | 混排 `Hi中文41`（6 码点）经 `ResolveColorGlyph` 准确回退至 R8 页 0 且覆盖非零；缺失/未分配码点 `U+0378`、`U+10FFFF`、`0x110005` 全部回退至页 0 `14×14` 占位符（`missingCodepointCount +3`, `placeholderFallbackCount +3`）；DirectWrite COLR Emoji `😀`/`🚀`/`👨‍💻` 惰性激活 RGBA8 彩色页（`chromaticPx=953/382`，1px 透明防渗边，双页上传返回 `2`）；复杂文本 `certifiedShaping=0`、`c13Certified=0` | 通过 |
| 2. 强制图集扩容与 LRU 回收 | `probe_core41` Case 3 + `dwrite_bridge` + `nova_ui_tests` (`FONT-04/05`, `C15-ATLAS`) | 64×64 双页 R8：页 0 满载（6 瓦片+占位符）→ 扩容至页 1（9 瓦片，`activePageCount=2`）；上传在途期间强制溢出被阻塞（`inFlightEvictionBlockedCount>=1`，页代次不变）；完成提交并 Pin 页 0 后，下帧精确驱逐闲置 LRU 页 1（`pagesEvicted=1, pageGenerationBumps=1`），拒绝旧代次 `PinPage`/`NotifyPageSubmitted`，页 0 缓存字形 `0x4E00` 零重栅格命中；64×64 双页 RGBA8：4+4 满载扩容至 2 页（`32,768 B`），触碰页 1 后下帧精确回收页 0（`colorPagesEvicted=1, liveColorGlyphCount=5`，拒绝旧代次 Pin）；`C15-ATLAS` 验证 RmlUi 驱逐后下帧自动重建网格且 3/3 UV 覆盖哈希一致 | 通过 |
| 3. 字体选择、测量与实际字形位置一致 | `probe_core41` Case 2 + `font_runs` + `ui_directwrite` | DirectWrite `QueryFaceMetrics`：`Segoe UI`(`0x2f640`)、`Consolas`(`0x7640`)、`Microsoft YaHei`(`0x1e640`) 身份互异且缺失族回退有效；RCSS `Calibri` vs `Consolas` 对 `"iiii"` 实测盒宽 `28 px` vs `72 px`（4 四边形）；混排 `"Hi中A文"`：`MeasureText == 116 px`、`GetElementRect == 116 px`、独立 DirectWrite 逐字 `advancePx` 求和 `== 116 px`，5 个 `Graphics2D::MeshVertices()` 四边形屏幕坐标（`originX + penX + bearingX`、`baselineY - bearingY`、宽/高）误差 `<0.01 px` 且 UV 采样 R8 覆盖哈希与独立 DirectWrite 光栅化结果逐字节一致；RmlUi `"😀"` 输出 RGBA8 彩色四边形（`boxW=44`, 尺寸与 UV 匹配，`emojiChrom=758`） | 通过 |
| 4. 分配/上传失败保旧可画与重试零悬挂/零泄漏 | `probe_core41` Case 4 + `C15-ATLAS` + `ui_directwrite` | (A) R8 扩页 1 `CreateTexture` 失败 → `activePageCount` 保持 `1`，页 0 句柄/代次不变且 `UiSystem::RenderContext` 仍完整绘制旧文档（8 顶点/1 DrawItem）；清故障重试后页 1 分配成功。<br>(B) `FlushDirtyUploads` 注入 `WriteBuffer` 与 `Submit` 失败 → `page.dirty` 保持 `true`、`dirtyUploadCount` 不变、旧页 0 仍可画；重试上传成功并清脏。<br>(C) RmlUi 彩色页回调上传失败 → 当帧 0 半成品输出、旧页 0 仍可画；下帧重试成功（`items=1 verts=4`）。<br>(D) 宽松预算（`4×pageBytes`）下彩色页 1 `CreateTexture` 失败保旧且重试成功；`FaultAllocator` OOM 注入失败保旧且重试成功；退出后 `LiveTextures == 0`、`LiveBuffers == 0`、`ActiveCount == 0`、`ActiveBytes == 0`、`InvalidDeallocationCount == 0`。<br>(E) **精确彩色预算（`2×pageBytes`）下发现受锁源码缺口 G-01**（详见下节） | 部分通过（R8 与宽松预算通过；精确彩色预算存在 G-01） |

---

## 本轮发现的工程缺口（源码核查 + 最小可复现证据）

因 `engine/ui/glyph_atlas.cpp`、`engine/ui/rmlui_font_bridge.cpp` 与 `tests/font_runs/` 处于 2026-12-21 `high20-lead`（`C13-1220-audio`）`Review` 锁，本任务严格遵守独占写集未修改任何源码，将实测复现的缺口如实留档待解冻后修复：

1. **G-01（P1 · 精确预算下 RGBA8 彩色页纹理分配失败后未回滚预算账本，永久阻塞扩页重试）**
   - **出处**：[engine/ui/glyph_atlas.cpp](../../engine/ui/glyph_atlas.cpp#L1243-L1275)（`DynamicGlyphAtlas::ResolveColorImpl`：`withinBudget` 第 1246 行，`colorMemoryBytesAllocated += colorPageBytes` 第 1261 行，`CreateColorPageTexture` 失败分支第 1266–1269 行）。
   - **根因**：分配新彩色页前先计算 `withinBudget = (colorPageBytes <= colorMemoryBudgetBytes - m_stats.colorMemoryBytesAllocated)`，随后调整 `newPage.pixelsRgba8` 并将 `m_stats.colorMemoryBytesAllocated += colorPageBytes`。若紧随其后的 `CreateColorPageTexture(newPage)` 返回错误，代码仅执行 `newPage.active = false; break;`，既未释放 `newPage.pixelsRgba8` 也未扣减 `m_stats.colorMemoryBytesAllocated`。当配置预算恰好等于目标页数总量（如 `colorMaxPages = 2, colorMemoryBudgetBytes = 2 * colorPageBytes = 32,768 B`）时，首次扩页 1 失败后 `colorMemoryBytesAllocated` 已达 `32,768 B`，再次重试时尽管 `newPage.pixelsRgba8` 已分配，外层 `withinBudget` 检查 `16384 <= 32768 - 32768` 恒为 `false`，导致页 1 无法通过重试激活。
   - **最小复现与实测输出**：`%TEMP%\nova-core-41\probe_core41.cpp`（Case 4E，`64×64` 彩色页、`colorMaxPages=2`、`colorMemoryBudgetBytes=32768`），原始日志输出：`CASE4_OBSERVED_GAP tight_color_budget_retry_blocked=1 activeColorPages=1 colorMemoryBytesAllocated=32768 budget=32768`。旧页 0 保持完好且退出时零内存/RHI 泄漏，但重试扩容持续返回占位符。
   - **修复与复测条件**：在 `CreateColorPageTexture(newPage).IsErr()` 失败分支释放 `newPage.pixelsRgba8`/`newPage.shelves` 并回滚 `m_stats.colorMemoryBytesAllocated -= colorPageBytes`（或仅在 `newPage.pixelsRgba8.Size() != colorPageBytes` 时做 `withinBudget` 增量检查）；修复后重跑 `probe_core41.exe` 应观测 `tight_color_budget_gap=0`、`activeColorPages=2` 且退出 0 泄漏。
2. **G-02（P2 · 复杂文本与跨端覆盖范围仍诚实受限）**
   - 按 [complex_text.cpp](../../engine/localization/complex_text.cpp) 与 [rmlui_font_bridge.cpp](../../engine/ui/rmlui_font_bridge.cpp)，全链路复杂文本整形认证保持 `certified = false` / `certifiedShaping = false`；Chrome 159 `TextMetrics` 扩展集群 API 全部缺失（`absent`），Web 端继续诚实走前缀回退路径。
   - 本轮未在物理 Android（`StaticLayout` JNI + GLES3/Vulkan）、物理 iOS（CoreText + Metal）与移动浏览器真机上实测，也未对真实 GPU 渲染出的字形帧执行硬件截图回读，不得外推。

---

## 分项判定与独立复核

按 [十五项验收检查](../../docs/engineering/DEFINITION_OF_DONE.md) 逐项记录（公共门禁 `python -B scripts/check_docs.py` 与 `python -B -m unittest discover -s scripts -p "test_*.py"` 见检查 13）：

| 检查号与目标 | 预期或断言引用 | 运行号、实测与原始材料 | 判定 | 缺口、负责人、复测条件 |
| --- | --- | --- | --- | --- |
| 01 功能 | `CORE-41` / `C13-01` / `PRD-003,005` / `FONT-01..06`：混排中英、缺字回退、RGBA8 彩色 Emoji、字体选择、测量与实际字形位置一致 | `CORE41-20261224-FONTRUNS-MSVC-01`（5/5 PASS）、`CORE41-20261224-WIN32-UI-MSVC-01`（`win32_glyph` + `nova_ui_tests` 18/18 PASS）、`CORE41-20261224-UI-WASM-01`（18/18 PASS）、`CORE41-20261224-PROBE-01`（Case 1/2/3 PASS，222/222） | 通过 | 复杂文本诚实保持 `certified = false` |
| 02 边界 | 空串、非法 UTF-8、未分配/越界码点、孤立代理项、超限字距、紧容量 64×64 恰好满载与超一项、4/4 公共头零 STL/RmlUi 隔离 | `CORE41-20261224-UI-WASM-01`（4/4 公共头 `-fsyntax-only -H` 通过、零 FreeType/SVG/Lottie）、`CORE41-20261224-FONTRUNS-MSVC-01`（`table_capacity` 4096 溢出、`font_runs` `±4096/±4097/INT32_MIN/MAX`）、`CORE41-20261224-PROBE-01`（Case 1B/3A/3B） | 通过 | 无 |
| 03 错误 | 注入未打开光栅器、短缓冲、坏 UTF-8、`CreateTexture`/`WriteBuffer`/`Submit` 失败与 OOM，核对错误码、占位符与零半成品 | `CORE41-20261224-WIN32-UI-MSVC-01`（`win32_glyph` 短缓冲保哨兵字节）、`CORE41-20261224-FONTRUNS-MSVC-01`（`ERROR_INSUFFICIENT_BUFFER 0x8007007a`、`dwrite_bridge` 拒载保旧）、`CORE41-20261224-PROBE-01`（Case 4 注入 4 次纹理/1 次写入/1 次提交/OOM 失败） | 通过 | 见 G-01（精确彩色预算下纹理创建失败未回滚预算计数） |
| 04 恢复 | 分配/上传/提交/RmlUi 回调失败后旧页仍可画，清故障重试成功且无悬挂引用 | `CORE41-20261224-PROBE-01`（Case 4A/4B/4C/4D/4F R8 扩页、脏上传、RmlUi 彩色回调与宽松预算彩色扩页重试全通过；**但 Case 4E 精确两页彩色预算重试被阻塞**）、`CORE41-20261224-UI-WASM-01`（`C15-ATLAS` 失败块重试与延迟驱逐重建通过） | **部分通过** | 缺口：**G-01**（`engine/ui/glyph_atlas.cpp:1243-1275`）；负责人：`high20-lead` 解冻后由 `C13-01`/`C15-01` 修复；复测条件：回滚失败页 `colorMemoryBytesAllocated` 后重跑 `probe_core41.exe` 输出 `tight_color_budget_gap=0` |
| 05 生命周期 | 惰性创建、Pin/Unpin、GPU 围栏、LRU 驱逐递增代次、拒收旧代次引用、设备重绑、关闭清空 | `CORE41-20261224-PROBE-01`（Case 3/4 退出 `liveTex=0 liveBuf=0`、旧代次 `PinPage`/`PinColorPage`/`NotifyPageSubmitted` 拒收）、`CORE41-20261224-FONTRUNS-MSVC-01`（`dwrite_bridge` Rebind + 驱逐、`ui_directwrite` `live=0`）、`CORE41-20261224-UI-WASM-01`（`C15-ATLAS` 延迟驱逐与 255 次字体版本回绕） | 通过 | 无 |
| 06 内存 | 退出零堆泄漏、零非法释放、OOM 注入安全、有界彩色预算与 64 KiB WASM 栈溢出保护 | `CORE41-20261224-PROBE-01`（4 组用例全部 `ActiveCount=0, ActiveBytes=0, InvalidDeallocationCount=0`）、`CORE41-20261224-FONTRUNS-MSVC-01`（`dwrite_bridge`/`font_runs` 退出 `ActiveCount=0`）、`CORE41-20261224-UI-WASM-01`（`C15_STACK bytes=65536`, `-sSTACK_OVERFLOW_CHECK=2`, 0 泄漏） | 通过 | 注：G-01 在进程存活期内使失败彩色页的 CPU 像素缓冲区滞留至 `Shutdown()`（退出时仍 0 泄漏） |
| 07 并发 | 线程归属（`DynamicGlyphAtlas`、`Win32GlyphRasterizer`、`NovaRmlFontEngine` 契约限定 UI 所属线程单线程调用） | [glyph_atlas.hpp](../../engine/ui/glyph_atlas.hpp#L432) 与 [win32_glyph.hpp](../../engine/ui/internal/win32_glyph.hpp#L248) 明确限定 UI 所属线程，无多线程并发写入路径 | N/A | 依据：模块公开契约限定 UI 线程串行所有权，不提供跨线程并发图集写入；待独立复核人确认 |
| 08 性能 | 局部脏矩形增量上传与 500 格 C15-COST 成本采样 | `CORE41-20261224-UI-WASM-01`（`FONT-04 dirty_bytes=2695 < full_page=16384`，`G11-CORE full_rebuilds=1 dirty_uploads=3 dirty_bytes=82480 wait_idle=0`，`costs.json` 留存 5 场景×20 帧采样）与 `CORE41-20261224-WIN32-UI-MSVC-01` | 通过 | 仅无头/模拟帧成本；真实 GPU 与移动真机 30 分钟长稳未测 |
| 09 跨端 | Windows DirectWrite、Web Emscripten WASM + Chrome Canvas2D、Android、iOS 四平台分列实测 | 已测 Windows x64 DirectWrite（MSVC）、Emscripten wasm32（Node）、Desktop Headless Chrome `159.0.8154.113` Canvas2D；未测 Android（NDK/GLES3/Vulkan/真机）、iOS（CoreText/Metal/真机）与移动浏览器真机 | 未测 | 缺口：Android/iOS/移动浏览器真机实跑；负责人：跨端真机验收人；复测条件：对应真机与工具链就绪后补录 |
| 10 正式集成 | 正式 `UiSystem`/`NovaRmlFontEngine`/`Win32GlyphRasterizer` 与 Windows/Web 宿主消费路径 | `ui_directwrite`、`nova_ui_tests`、`probe_core41` 经完整 `UiSystem` + RmlUi 6.1 + `Graphics2D` 消费并校验实际输出顶点/UV；但未在正式外部游戏与真实 D3D12/WebGL2 帧中做屏幕像素回读 | 部分通过 | 正式游戏制品与真实 GPU 端到端显示回读归后续 `CORE-49`/`CORE-50` 及外部游戏验收 |
| 11 真实制品 | 记录冻结修订、构建命令、开关、RmlUi 锁版本与全量产物 SHA-256 并实跑 | 上述 5 轮次全部基于 `f82b667` 与锁定 RmlUi `58c75153` 仓外编译并实跑，全部 12 项产物 SHA-256 已登记 | 通过 | 覆盖开发/测试原生与 WASM/Chrome 制品；正式游戏发行包另验 |
| 12 可观测性 | 运行号关联结构化日志、统计计数（`GlyphAtlasStats`、`ColorGlyphReport`、`capabilities.json`） | 5 轮次原始日志、WASM `verify_report.json`/`costs.json`、Chrome `capabilities.json` 与 `probe_core41.log` 全留存于 `%TEMP%\nova-core-41\` | 通过 | 无 |
| 13 自动化回归 | 文档检查、脚本单测及本轮全部 5 轮次回归退出码 `0` | `font_runs` CTest 5/5 (0)、`win32_glyph` (0)、MSVC `nova_ui_tests` 18/18 (0)、`tests/ui/verify.py` WASM 18/18 (0)、Chrome `browser.py` + `--capabilities` (0/0)、`probe_core41.exe` 222/222 (0)；`python -B scripts/check_docs.py`（`211 documents`, exit `0`）；`python -B -m unittest discover -s scripts -p "test_*.py"`（`122/122 OK`, 50.663s, exit `0`） | 通过 | 无 |
| 14 兼容 | 核对公共 API/ABI、ADR-0012 零 STL 边界、RmlUi 零补丁锁及复杂文本 `certified = false` 契约 | 零源码/ABI 变更；`tests/ui/verify.py` 4/4 公共头纯度通过；`probe_core41.cpp` 在 `/W4 /WX /EHs-c- /GR-` 下严格零 STL 编译通过；`certified == false` / `certifiedShaping == false` 全链路保持一致 | 通过 | 无 |
| 15 独立复核 | 由实现者以外的复核人核对差异、原始证据、G-01 复现与检查 07 N/A 依据 | 待 `@rev-r2-gfxui` 独立复核 | 未测 | 负责人：`@rev-r2-gfxui`；复测条件：审阅本报告、核对 G-01 与检查 07 N/A 依据并按需复跑仓外命令 |

### 独立复核结论（待填写）

- 复核人：待 `@rev-r2-gfxui` 填写
- 日期：待填写
- 复核意见 / 分歧 / N/A 确认：待填写
