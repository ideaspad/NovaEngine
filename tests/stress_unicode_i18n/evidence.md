# 跨子系统 Unicode / UTF-8 / CJK / RTL / Emoji 端到端耐力与零损坏验证记录 (`tests/stress_unicode_i18n`)

本记录对应 `e2e-suite-9` 跨子系统端到端集成与耐力压力测试切片 `tests/stress_unicode_i18n/`，真实链接并全链路串联 **Foundation String/UTF-8/StringInternTable -> Localization (CSV/JSON/CLDR/BiDi/Fallback) -> Save (Binary/Bounded-RLE/JSON + A/B DoubleSlot/IndexedDB/Quota) -> Reflection (Variant COW/ClassDB/VariantCall/PtrCall) -> DynamicGlyphAtlas (Desktop + Canvas Rasterizer + NullDevice RHI) -> UI (RmlUi 6.1 DataModel/DOM/IME/MeasureText/Render)**，在 Windows x64 与 Emscripten wasm32 双端实证 **0 损坏、0 Foundation 堆泄漏、100% 跨端逐位一致**。

## 1. 身份、范围与基线

| 项目 | 记录值 |
| --- | --- |
| 日期 / 隔离运行目录 | 2026-12-15 / `C:/AA/.temp/NovaEngine/e2e-suite-9/run1/` |
| 写入范围 | 仅新建 `tests/stress_unicode_i18n/` 7 文件（`CMakeLists.txt`、`unicode_corpus.hpp`、`reflection_stage.hpp`、`reflection_stage.cpp`、`test_stress_unicode_i18n.cpp`、`verify.py`、`evidence.md`），零修改目录外 |
| 真实链接子系统 | `nova_foundation`（`engine/foundation/`）、`nova_localization`（`engine/localization/`）、`nova_save`（`engine/save/`）、`nova_reflection`（`engine/reflection/`）、`nova_ui`（`engine/ui/`，连同 `nova_rhi`、`nova_renderer_2d` 与私有 `rmlui_core`），零 Mock 绕过 |
| 锁定第三方依赖 | `RmlUi 6.1` commit `58c751531f4c1a1eb2dc56f409b8e8a323a0c9ad`（`C:/AA/.temp/NovaEngine/deps/rmlui-58c75153`，`git status --short` 为空，**0 本地补丁**） |
| 约束基线 | [ADR-0012](../../docs/adr/0012-stl-boundary.md) 严格零 STL、[C++ 编码规范](../../docs/engineering/CPP_STYLE.md) |

## 2. 工具链、编译门禁与复现命令

- **Native x64**：Windows x64，`g++.EXE (GCC) 15.1.0`（MinGW），GNU `nm`，CMake + Ninja。
- **Emscripten wasm32**：`emcc 3.1.41 (71634e036d20209a5d81c2b2171e145b44de1e12)`，`emnm`，Node `v26.8.1`。
- **自有目标编译选项**：`-std=c++20 -O2 -Wall -Wextra -Werror -fno-exceptions -fno-rtti -ffp-contract=off`。
- **RmlUi 裁剪门禁**：`BUILD_SHARED_LIBS=OFF`、`RMLUI_FONT_ENGINE=none`、`RMLUI_SVG_PLUGIN=OFF`、`RMLUI_LOTTIE_PLUGIN=OFF`、`RMLUI_THIRDPARTY_CONTAINERS=OFF`、`rmlui_core` 仅 `PRIVATE` 链接于 `nova_ui`。

### 独立复现命令（在 `c:/AA/tools/GameEngine` 执行）

```powershell
python -B tests/stress_unicode_i18n/verify.py --output C:/AA/.temp/NovaEngine/e2e-suite-9/review
python -B scripts/check_docs.py
python -B -m unittest discover -s scripts -p "test_*.py"
```

## 3. 双端构建、零 STL / 零禁用符号与一致性审计

| 检查项 | Windows x64 (`g++ 15.1.0`) | Emscripten wasm32 (`em++ 3.1.41` / Node `v26.8.1`) | 判定 |
| --- | --- | --- | --- |
| 自有源码零 STL / 零 RmlUi `-H` 包含闭包（2 TU，无 RmlUi 路径） | `test_stress_unicode_i18n.cpp` + `reflection_stage.cpp` 均零 RmlUi 头、零禁用 STL 头 | 同左 | **PASS** |
| `CMakeCache.txt` RmlUi 裁剪项 | `FONT_ENGINE=none`, `SVG=OFF`, `LOTTIE=OFF`, `THIRDPARTY_CONTAINERS=OFF`, `BUILD_SHARED_LIBS=OFF` | 同左 | **PASS** |
| 链接图（`stress_unicode_i18n.map`） | `20,303,621 B`，零 FreeType/SVG/Lottie 符号 | `15,383,663 B`，零 FreeType/SVG/Lottie 符号 | **PASS** |
| `librmlui.a` 符号表审计 | `nm --defined-only` `160,591` 行，零禁用符号 | `emnm --defined-only` `61,757` 行，零禁用符号 | **PASS** |
| 实跑断言与 Foundation 内存泄漏 | `suites=7/7`, `checks=27124`, `failures=0`, `allocs=1424410/1424410`, `leaks=0` | `suites=7/7`, `checks=27124`, `failures=0`, `allocs=1424410/1424410`, `leaks=0` | **PASS** |
| 跨端输出与指纹一致性 | `overall_fp=fa6ca13b923e3163` | `overall_fp=fa6ca13b923e3163`（**7 套件 + 汇总逐行 100% 一致**） | **PASS** |

## 4. 七组跨子系统端到端与耐力压测套件结果

| 套件 | 断言数 | Foundation 泄漏 | 指纹（Native==WASM） | 串联子系统与核心覆盖 |
| --- | ---: | ---: | --- | --- |
| `PIPELINE_END_TO_END_MULTISCRIPT` | 1,202 | 0 | `2e533c7152108a7f` | 11 类真实多语种语料（ASCII、简体中文、繁体+CJK Ext-B 4 字节 `𠮷𠀀`、日文假名组合浊点 `か\u3099`、韩文 Hangul、阿拉伯 Tashkeel + BiDi 隔离符 `U+2066`/`U+2069`、希伯来 Niqqud、越南语 NFD 叠加变音符、俄语西里尔、Emoji SMP/VS16/ZWJ/肤色修饰/国旗、混排 polyglot）全 6 阶无损闭环：`ValidateUtf8`/`DecodeUtf8`/`EncodeUtf8` + 强碰撞 `StringInternTable` -> `LocalizationServer`（BOM CSV + `\uXXXX`/代理对 JSON + 8 语种 CLDR 复数 + 回退链）-> `SaveManager`（Desktop Binary 原样 + Binary+Bounded-RLE + Browser JSON + `SimulateRestart`）-> `Variant` COW（`1->3->1`）+ `ClassDB::CallVariantByName` -> `DynamicGlyphAtlas` 逐码点解析 + `FlushDirtyUploads` -> `UiSystem`（RmlUi DataModel + DOM + `MeasureText` + `RenderContext` + `CaptureDomSnapshot`） |
| `SAVE_CODEC_RLE_JSON_UNICODE_STRESS` | 362 | 0 | `bfb6d78d6320c852` | 高重复 CJK/Emoji/RTL/ASCII 载荷验证 `kCodecBoundedRle` 真实压缩缩小体积并逐字节无损还原；JSON 特殊转义（引号/反斜杠/换行/制表/控制符 `\x01\x1F` + 原始多字节 UTF-8）与手写 `\u4E2D\u6587` + UTF-16 代理对 `\uD83D\uDE80`/`\uD840\uDC00` 解析至与 Binary 逐字节一致；携带混排 Unicode 字段的 Schema `v1->v2` 迁移与 `v2` 校验器；未来版本 `v5` 按 `v2` 读取返回 `UnsupportedFutureVersion` 且导出原始字节严格只读未变 |
| `REFLECTION_VARIANT_COW_UNICODE_STRESS` | 2,856 | 0 | `848805e174654b99` | 32B/align8 `Variant` 静态布局；256 项多语种 `StringName -> String` 转换、`Array<Variant>` COW 共享与归 1 校验；`InvokePtrCall` 与 `CallVariantByName` 双通道一致；内嵌 NUL 的 Unicode 串（`你好\0世界`）在 `String`/`Variant` 中精确保留字节长且 `TryCStr()==nullptr`、`TryAssignCString` 拒收不损旧值；自定义 `FailingAllocator` 注入 OOM 覆盖 `String::TryAppend`、`Variant::TrySetString`、`Variant::TryConvertTo` 均保护原 Unicode 串零损坏；`ExportApiSchemaJson` 跨端逐字节确定性 |
| `GLYPH_ATLAS_MULTISCRIPT_EVICTION_STRESS` | 2,343 | 0 | `f57aea7369371dd5` | 3 页 `128x128`（`paddingPx=1`）受限图集承受 640 次 CJK/Arabic/Hebrew/Emoji 多字号（18/22/26/28 px）与多倍率（1.0×/1.5×）突发解析；验证 1px 边距越界零发生、脏矩形增量上传、在途 GPU 提交保护与真实多页 LRU 淘汰（`pagesEvicted > 0` 且 `pageGenerationBumps == pagesEvicted`）；Page 0 预留 Tofu 槽像素逐字节完好；`DesktopGlyphRasterizer` CJK/ASCII 命中 vs RTL/Emoji/Ext-B/`U+FFFD` 占位回退计数严格守恒；`InvalidateCodepoint` 清理与 `RebindDevice` 新 Epoch 重建 |
| `UI_RMLUI_LOCALE_SWITCH_IME_STRESS` | 987 | 0 | `868ab85b8a83c158` | 真实 `ILocaleConsumer` 桥接 `LocalizationServer` 与 `UiSystem`（RmlUi 6.1）+ `LocalePointerGate`：8 语种 120 轮三维度（UI/Voice/Region）热切、每次切语冻结旧按压并拒收旧抬起（`RejectedCanceled`）、每 15 轮经 `SaveManager`（交替 RLE/JSON）持久化偏好并重启恢复至全新 `LocalizationServer`；`PseudoLocalize`（+35% 扩写 + 伪 RTL 标记）+ `MeasureText` + `DetectTextOverflow` 溢出闭环；`ProbeComplexTextCapabilities`/`ShapeText` 未认证诚实拒载；CJK+RTL+Emoji IME 预编辑/取消/提交分离闭环；RML/HTML 标记注入经 `LocalizationServer::Format` 转义后在 RmlUi DOM 还原为纯文本零标签注入 |
| `CORRUPTION_FAILURE_RECOVERY_CLOSED_LOOP` | 202 | 0 | `d9097fb6efa742cd` | 全子系统异常/损坏/回滚/恢复闭环：13 类畸形 UTF-8 精确返回 `Utf8Error`、错误字节偏移与前置码点数；CSV 重复键精确行号定位保旧表；篡改偏好校验和自动回退 `en-US`；JSON 非法 UTF-8 与孤立高低代理项（`\uD83D`/`\uDC80`）返回 `CorruptedUnrecoverable`；超长 Unicode 串受 `maxStringLength` 拒绝；Desktop A/B 双槽 3 类提交前崩溃注入重启恢复 rev 1（CJK Ext-B）、提交后索引前崩溃恢复 rev 2（Arabic BiDi）、主槽损坏回退备份 rev 1 且脱敏诊断零泄露原始 Unicode 载荷；`MinigameQuotaBackend` 配额回收缓存成功提交及超配额 `QuotaExceeded` 保旧档；`MeasureText` 畸形 UTF-8 混排安全计数；`CanvasGlyphRasterizer` 瞬态故障不污染缓存且恢复即命中；畸形 RML/RCSS 拒载保留活韩文 DOM；文档关闭后旧句柄失效；`PrepareLocale` 失败回滚保活指针捕获 |
| `ENDURANCE_DETERMINISTIC_SEEDED_STRESS` | 19,172 | 0 | `32ac844dda1475af` | 400 轮 `Pcg32` 确定性种子驱动的全 6 子系统联调耐力压测：每轮动态拼装多脚本混排 Unicode 串（CJK/Ext-B/假名组合/韩文/阿拉伯/希伯来/Emoji ZWJ/NFD），贯穿 `StringInternTable` -> `LocalizationServer` -> `SaveManager`（Binary/RLE/JSON + 周期性崩溃注入与 `SimulateRestart` 恢复校验）-> `Variant` + `ClassDB` -> `DynamicGlyphAtlas` 突发解析与周期脏上传 -> `UiSystem` DataModel/DOM 更新读回与渲染；零损坏、零泄漏、双端指纹完全一致 |

## 5. 跨子系统集成发现与诚实边界声明

1. **真实跨子系统头文件碰撞记录（已知 RFC-0005）**：在同一 C++ 翻译单元同时包含 `engine/reflection/reflection.hpp` 与 `engine/ui/ui.hpp`（经 `graphics2d.hpp -> world.hpp -> entity.hpp` 传递引入 `engine/scene/world/entity.hpp`）时，会触发 `struct nova::EntityHandle` 与 `struct nova::EntityRef` 重定义碰撞（见 [RFC-0005](../../docs/rfc/0005-entity-handle-unification.md)）。本测试套件在不修改任何引擎受保护文件的前提下，将 `nova_reflection` 阶段置于独立翻译单元 `reflection_stage.cpp` 并与 `test_stress_unicode_i18n.cpp` 链接进同一原生/WASM 可执行程序，既真实链接全部 5 个目标子系统（零 Mock），亦如实记录该集成边界供后续 RFC-0005 落地收口。
2. **UI DataModel 文本长度边界**：`UiSystem` 内部 DataModel 文本槽采用 `UiFixedText<128>`（127 字节上限），DOM 快照与 `GetElementText` 采用 `UiFixedText<256>`（255 字节上限）；本套件对 `<=127 B` 文本验证 DataModel 与 DOM 双通道零损坏往返，对超过 127 B 的多字节 UTF-8 文本仅走 DOM 通道并在上层规避按字节硬截断拆分多字节序列。
3. **运行环境边界**：本套件在 Windows x64（MinGW GCC 15.1.0）与 Emscripten wasm32（Node v26.8.1）下基于 `rhi::NullDevice`、`Graphics2D`、确定性内存持久化后端与 `DesktopGlyphRasterizer`/`CanvasGlyphRasterizer` 验证状态机、编解码、图集像素与 RmlUi DOM 渲染提交不变量；真机 GPU 纹理回读、复杂脚本 HarfBuzz/ICU BiDi 像素整形及物理微信小游戏沙盒文件系统不在离线套件外推范围内。
4. **仓库文档与脚本门禁**：`python -B scripts/check_docs.py` 与 `python -B -m unittest discover -s scripts -p "test_*.py"` 均退出 0。
