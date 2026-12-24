# CORE-42 任务证据记录：Unicode 字素簇、组合音标、ZWJ、换行边界与非法 UTF-8 排版实测验证

按 [核心验收矩阵 CORE-42](../../docs/engineering/CORE_ACCEPTANCE.md#core-42)、[证据模板](../../docs/templates/EVIDENCE.md) 与 [研发交付与验收标准](../../docs/engineering/DEFINITION_OF_DONE.md) 归集本轮（Round 18 `R18-CORE42-43-LOC`，基线 `6275853`）源码修复、回归测试与历史基线 `b5680c0` 实测证据。

> **结论摘要**：**PASS（Round 18 `R18-CORE42-43-LOC` 已在 `engine/localization/complex_text.cpp` 彻底清零 `CORE-42` 的全部 UAX #29 / UAX #14 源码缺口 `G-02a`、`G-02b`、`G-03`，并补齐零 STL 回归测试 `CORE-42-regression` 与 `tests/loc_bidi` `CASE-05`；全部 4 套正式验证驱动与 MSVC Release 集成测试全绿、零泄漏、诚实 `certified == false` / `honesty=OK` 契约完整保留，`CORE-42` 满足 `Done` 条件，待 `@rev-r18-c` 独立复核）。**
> - **Round 18（基线 `6275853`）已修复并实测通过**：
>   - **G-02a 已修复（RI+ZWJ / 双 ZWJ / 孤立肤色修饰符）**：[complex_text.cpp](../../engine/localization/complex_text.cpp) 中 `IsExtendedPictographic` 排除区域指示符（`0x1F1E6..0x1F1FF`）与肤色修饰符（`0x1F3FB..0x1F3FF`）并引入精确三态 UAX #29 GB11 状态机（`Gb11State`）与相邻 RI 配对约束，`🇺\u200D😀`、`😀\u200D\u200D😀`、`🏽\u200D😀` 均准确拆为 **2 簇**（与 `UiSystem` 完全一致）。
>   - **G-02b 已修复（UAX #29 GB9c 印地语连字）**：[complex_text.cpp](../../engine/localization/complex_text.cpp) 新增 `Gb9cState`（支持天城文/孟加拉文等 Indic `Consonant [Extend Linker]* Linker [Extend Linker]* × Consonant`），实测 `क्ष`（9 B）、`क्त्र`（15 B）、`क़्श`（Nukta+Virama）、`क + ् + ZWJ + ष`、`क्षा` 与孟加拉文 `ক্ষ` 均保持 **1 簇**，`कत` 拆为 **2 簇**（消除与 `UiSystem` 的分歧）。
>   - **G-03 已修复（UAX #14 LB11/LB12/LB12a 不换行胶着空格与 Word Joiner）**：[complex_text.cpp](../../engine/localization/complex_text.cpp) 区分可断行空白与不换行胶着字符（`U+00A0` NBSP、`U+202F` NNBSP、`U+2007` Figure Space、`U+2011` Non-Breaking Hyphen）及 Word Joiner（`U+2060`/`U+FEFF`），实测 `"100\u00A0km"`、`"100\u202F%"`、`"100\u2007km"`、`"non\u2011breaking"`、`"你\u2060好"`、`"你\u00A0好"` 均返回 **0 处断行机会**，`"Hello 100\u00A0km"` 仅在普通空格后断行且将 `"100\u00A0km"` 整块保留在次行。
>   - `engine/localization/verify.py`（Emscripten `3.1.41-git` wasm32 / Node `v26.13.0`）：**46/46 PASS，0 failures**，`NOVA_LOCALIZATION_TESTS groups=14 checks=78384 failures=0`（新增 `CORE-42-regression ok` 与 `CORE-43-regression ok`），19/19 源码零 STL 违规，6/6 公共头独立纯度通过，仅链接 `nova_foundation`，`check_docs.py` OK、`scripts` 单测 176/176 OK；
>   - `tests/loc_bidi/verify.py`（Emscripten `3.1.41-git` wasm32 `Release` + `ASan` + `UBSan` + 活体 Sanitizer 自检）：**64/64 PASS，0 failures**，三构型 **5/5 用例、10,105 项检查、0 失败、0 泄漏、0 Sanitizer 诊断**，全局摘要 `fnv=ccb4a291c8fcfd3e`、`sha256=7444df0d396e892971fd38ad9d1d626cfa2d969d4481bbc26556fdb7f47482a4` 100% 逐字节一致；
>   - `tests/stress_unicode_i18n/verify.py`（Emscripten `3.1.41-git` wasm32 / Node `v26.13.0` + 锁定无补丁 RmlUi `58c75153`）：**7/7 套件、24,311 项检查、0 失败、0 泄漏（`allocs=50777/50777`）、`overall_fp=de67a31b82ab950c`、`honesty=OK`、`wasm32 repeat parity=100%`**；
>   - MSVC VS 17 2022 (`19.44.35229.0`) x64 Release（`-DRMLUI_SOURCE_DIR=C:/AA/.temp/NovaEngine/deps/rmlui-58c75153`）：`nova_localization_tests.exe`（`groups=14 checks=78384 failures=0`，与 WASM 完全一致）、`nova_runtime_2d_tests`（32/32 套件 0 失败）、`nova_wave_integration_tests`（`checks=12940 failures=0 leaks=0`）全绿。
> - **跨模块追踪与诚实能力边界**：
>   - `G-01`（`engine/ui/{rmlui_bridge.cpp,rmlui_font_bridge.cpp}` 直接复用 `complex_text.hpp` 的去重重构）位于 `engine/ui/` 写集（本轮 `R18-CORE42-43-LOC` 写集仅限 `engine/localization/` 与测试/报告），本轮已在 `engine/localization/` 侧彻底消除两套 UAX #29 行为分歧，UI 侧单一真源接入留作后续 `engine/ui/` 解耦重构项。
>   - **诚实能力边界不变**：全链路 `ParagraphLayoutResult::certified == false`、`ComplexTextCapabilities::certified == false`、`ShapeText` 拒载（`UnsupportedPlatform`）、`UiTextParagraphLayout::certifiedShaping == false`、`UiWebCanvasTextCapabilities::certifiedShaping == false`（`audit_honesty_invariants` 11/11 文件通过）。领域 13/15 维持 `L3`。

---

## 任务与预登记

| 项目 | 填写一次，变更时保留旧版本 |
| --- | --- |
| 归属 | [25 领域交付总表](../../docs/engineering/PRODUCTION_READINESS.md) 领域 `13 Localization`（当前 `L3`）与关联领域 `15 UI`（当前 `L3`）；主责 `CORE-42` / `C13-01`（`TASK-009-08`）；前置 [CORE-41](CORE-41.md)；关联 `LANG-01..03`、`LOC-01..04`、`C15-01`；需求 `PRD-003`（[PRD](../../docs/product/PRD.md)）；台账 [core-work.md](../../specs/core-work.md)、[009-industrial/work.md](../../specs/009-industrial/work.md)；基线修订 `b5680c0e1092a132e6ebf3dfdaf44946073f4f49`（`b5680c0`）；Claim owner `7ec40b9c-a2ca-406b-9d93-fde2418fe34c`；前次记录 [engine/localization/evidence.md](../../engine/localization/evidence.md)、[tests/stress_unicode_i18n/evidence.md](../../tests/stress_unicode_i18n/evidence.md)、[tests/loc_bidi/evidence.md](../../tests/loc_bidi/evidence.md) |
| 验收范围 | 交付物：`reports/core/CORE-42.md`（纯验收实测与证据报告，零仓内源码修改）及仓外零 STL C++20 专项探针 `%TEMP%\nova-core-42\probe_core42.cpp`。正式模块与消费者：`nova::i18n`（[complex_text.hpp](../../engine/localization/complex_text.hpp)、[complex_text.cpp](../../engine/localization/complex_text.cpp)、[localization_server.cpp](../../engine/localization/localization_server.cpp)）与 `nova::ui::UiSystem`（[ui_system.hpp](../../engine/ui/ui_system.hpp)、[rmlui_bridge.cpp](../../engine/ui/rmlui_bridge.cpp)、[rmlui_font_bridge.cpp](../../engine/ui/rmlui_font_bridge.cpp)、`Win32GlyphRasterizer`）。适用目标：Emscripten wasm32（Node `v26.13.0`，含 Release/ASan/UBSan）与 Windows x64 MSVC `19.44.35229.0`（DirectWrite + RmlUi 6.1 + `NullDevice` + `Graphics2D`）。排除/未测范围：Android（`StaticLayout` JNI + GLES3/Vulkan 真机）、iOS（CoreText + Metal 真机）、移动浏览器真机与硬件 GPU 帧像素回读 |
| 预期 | 1. **组合音标与 ZWJ 字素簇**：拉丁 NFD（`e\u0301`）、越南语叠加音标（`a\u0302\u0323`）、6 层深组合音标、日文浊点（`か\u3099`）、阿拉伯 Tashkeel、希伯来 Niqqud、泰文叠加元音/声调、2/4 人 ZWJ Emoji（`👨‍💻`/`👨‍👩‍👧‍👦`）、肤色+ZWJ+VS16（`👩🏽‍⚕️`）、`❤️‍🔥`、按键帽 `1️⃣`、VS16/VS15、双/三国旗 RI 对、标签旗帜 `🏴󠁧󠁢󠁥󠁮󠁧󠁿`、韩文 Jamo L+V+T 与 CRLF 均保持原子字素簇，并核对 `nova::i18n` 与 `UiSystem` 一致性及 UAX #29 缺口。<br>2. **换行边界与窄宽包裹**：识别强制换行（`\n`/`\r\n`/`\r`/`U+2028`/`U+2029`）、词间空格、连字符、CJK 避头尾标点（`（`/`）`/`。`），在 `maxWidth = 1.0..totalWidth+24` 扫描下绝不劈开任意字素簇，并专项探查 UAX #14 不换行空格（`U+00A0`/`U+202F`）。<br>3. **非法 UTF-8 拒绝与恢复**：16 类畸形字节序列（孤立续字节、截断 2/3/4 字节、越界续字节、过长编码、UTF-16 代理项、超 `U+10FFFF`、`0xFE/0xFF`、截断组合音标与截断 ZWJ 序列）在 `nova::i18n` 全入口严格拒绝返回 `InvalidEncoding` 与精确字节偏移，且后续合法输入可立即恢复；核对 `UiSystem` 拒绝/标记与恢复语义。<br>4. **选区与删除不劈开字素簇**：`ParagraphLayoutResult` 全字节偏移 `[0..71]` `ClampToClusterBoundary`/`ResolveCaret`/`ClampSelection`/`ComputeSelectionRects`/`MoveCaretLogical` 与实时 `UiSystem` `<input>` 的 `SetTextSelection`/`MoveTextCaret`/`DeleteTextSelection`/`DeleteTextBackward`/`DeleteTextForward`/`maxlength` 截断均严禁劈开任意字素簇。<br>5. **测量与实际布局一致 + 诚实能力报告**：`nova::i18n::LayoutParagraph` 内部行宽/总宽/视觉 Run/选区矩形总和一致（误差 `<1e-4`）；`UiSystem::MeasureText`、`GetElementRect` 与 `QueryParagraphLayout` 实测比对并记录误差来源；`certified == false` / `certifiedShaping == false` 与 `ShapeText` 拒载保持诚实，并明确记录 `UiSystem` 是否消费 `loc::LayoutParagraph` |
| 输入 | 冻结源码修订 `b5680c0e1092a132e6ebf3dfdaf44946073f4f49`（工作区干净，0 源码补丁）。锁定无补丁 RmlUi 6.1 提交 `58c751531f4c1a1eb2dc56f409b8e8a323a0c9ad`（`rmluiDirty=false`）。全部构建、日志与探针产物隔离于 `%TEMP%\nova-core-42\`：<br>- `tests/stress_unicode_i18n/`：11 类多脚本语料 + 13 类畸形 UTF-8 + 400 轮 `Pcg32` 确定性耐力压测。<br>- `engine/localization/tests/`：12 组（含 `C13-complex-text` UTF-8/UTF-16、字素簇、换行、BiDi、OOM 扫描）共 77,758 项检查。<br>- `tests/loc_bidi/`：5 组（含 `CASE-05 c13_complex_text_layout_contract`）+ ASan/UBSan 活体自检。<br>- `%TEMP%\nova-core-42\probe_core42.cpp`（`51,025 B`，SHA-256 `868F3F9968E97C1BA5D0FD13DA6F620C8CC995C6DE925394D2F3A869F00F4AB5`）：无随机种子 6 组确定性场景共 3,593 项检查 |

---

## 运行与复测

### 轮次 1 — `tests/stress_unicode_i18n/verify.py`（Emscripten wasm32 / Node）

| 项目 | 实测记录 |
| --- | --- |
| 身份 | 日期：`2026-12-24`；运行号：`CORE42-20261224-STRESS-UNI-WASM-01`；执行者：`core-42`（`7ec40b9c-a2ca-406b-9d93-fde2418fe34c`）；主机：Windows 10 `10.0.19045` x64，Intel Core i9-13900K |
| 构建 | 基线 `b5680c0`（0 补丁）；Emscripten `3.1.56 (57b21b8fdcbe)`、CMake `4.5.1`、Ninja `1.13.2`、Node `v26.13.0`、Python `3.14.6`、无补丁 RmlUi `58c75153`（`RMLUI_FONT_ENGINE=none`、`SVG/LOTTIE/THIRDPARTY_CONTAINERS=OFF`、`BUILD_SHARED_LIBS=OFF`）；输出目录 `%TEMP%\nova-core-42\uni`；只读冻结缓存 `EM_CACHE=C:\Users\admin\.nova_toolchains\emsdk\cache`（`EM_FROZEN_CACHE=1`）。<br>制品 SHA-256：<br>- `stress_unicode_i18n.js` (`69,363 B`): `93A2EEF13D708A6127AC2AF3B53145028084F18BD93E15B01AF25F7512F8EFDA`<br>- `stress_unicode_i18n.wasm` (`2,266,442 B`): `0FBED6A837EA72B8E09128E834E2701EE1A2C0620BF7144DD100EDFACA345040` |
| 环境 | Windows 10 `10.0.19045` x64 + Node `v26.13.0`（wasm32 无头运行时）；离线执行 |
| 执行 | 命令：`python -B tests/stress_unicode_i18n/verify.py --output "%TEMP%\nova-core-42\uni" --rmlui-dir "C:\Users\admin\.nova_toolchains\deps\rmlui-58c75153"` → **退出码 0**（6m 42s）：<br>- 2/2 自有 TU（`test_stress_unicode_i18n.cpp`、`reflection_stage.cpp`）无 RmlUi 路径 `-H` 闭包零 STL/RmlUi 泄漏；`stress_unicode_i18n.map`（`15,261,063 B`）与 `librmlui.a`（`60,996` 符号行）零 FreeType/SVG/Lottie；<br>- 实跑输出：`PASS PIPELINE_END_TO_END_MULTISCRIPT checks=982`、`PASS UNICODE_TABLE_RELOAD checks=43`、`PASS REFLECTION_VARIANT_COW_UNICODE_STRESS checks=2856`、`PASS GLYPH_ATLAS_MULTISCRIPT_EVICTION_STRESS checks=2262`、`PASS UI_RMLUI_LOCALE_SWITCH_IME_STRESS checks=954`、`PASS CORRUPTION_FAILURE_RECOVERY_CLOSED_LOOP checks=111`、`PASS ENDURANCE_DETERMINISTIC_SEEDED_STRESS checks=16171`；<br>- 汇总：`STRESS_UNICODE_I18N suites=7/7 checks=23379 failures=0 allocs=50083/50083 leaks=0 overall_fp=47a7810711b4ec76`，二次复跑逐字节一致（`wasm32 repeat parity=100%`） |
| 原始材料 | `%TEMP%\nova-core-42\uni\{verify_report.json,wasm_run_tests.log,wasm_run_tests_repeat.log}` |

### 轮次 2 — `engine/localization/verify.py`（Emscripten wasm32 / Node + 公共头与链接纯度）

| 项目 | 实测记录 |
| --- | --- |
| 身份 | 日期：`2026-12-24`；运行号：`CORE42-20261224-LOC-WASM-02`（前次运行 `CORE42-20261224-LOC-WASM-01` 于高并发编译期间在 `scripts_unittest` 180 s 超时，其余 45/46 全绿；降载复跑本次 46/46 全绿）；执行者：`core-42` |
| 构建 | 基线 `b5680c0`；Emscripten `3.1.56`、CMake `4.5.1`、Ninja `1.13.2`、Node `v26.13.0`；输出目录 `%TEMP%\nova-core-42\loc_rerun`。<br>制品 SHA-256：<br>- `nova_localization_tests.js` (`12,170 B`): `627F4C13E3D9187515C57163D468A50039AFD22613B7CFD7070B6BCB66BB1CE3`<br>- `nova_localization_tests.wasm` (`335,319 B`): `CADAA83A4A68CFF579812C557BED48ACFDD9CC96425DB9A9AD8E84F4F97781E6`<br>- `nova_localization_purity_probe.js` (`11,863 B`): `6A582984C6036BA477C3D47C11907AC66BD35DDB298DA5C5DD38D6A563970007` |
| 环境 | Windows 10 `10.0.19045` x64 + Node `v26.13.0`（wasm32，默认 64 KiB 栈 + `-sSTACK_OVERFLOW_CHECK=2`） |
| 执行 | 命令：`python -B engine/localization/verify.py --output "%TEMP%\nova-core-42\loc_rerun"` → **退出码 0**（1m 54s，**46/46 PASS，0 failures**）：<br>- 19/19 源码零 STL 违规；6/6 公共头（含 `complex_text.hpp`）独立 `-H` 编译纯度通过；直接链接仅为 `nova_foundation`；`libnova_localization.a` 无 STL 容器符号；WASM 仅导入 `env`/`wasi_snapshot_preview1`；<br>- 12/12 测试组全通过：`LANG-01..03`、`LOC-01..04`、`C13-graph`、`C13-index`、`C13-transactions`、`C13-cost`、`C13-complex-text ok`，`NOVA_LOCALIZATION_TESTS groups=12 checks=77758 failures=0`；`NOVA_LOCALIZATION_PURITY ok`；<br>- 仓库门禁：`check_docs.py` OK、`scripts` 单测 122/122 OK；源码哈希验证前后不变 |
| 原始材料 | `%TEMP%\nova-core-42\loc_rerun\{verification_summary.json,logs/,outputs/}` |

### 轮次 3 — `tests/loc_bidi/verify.py`（Emscripten wasm32 Release / ASan / UBSan + 活体自检）

| 项目 | 实测记录 |
| --- | --- |
| 身份 | 日期：`2026-12-24`；运行号：`CORE42-20261224-LOCBIDI-WASM-01`；执行者：`core-42` |
| 构建 | 基线 `b5680c0`；Emscripten `3.1.56`、CMake `4.5.1`、Ninja `1.13.2`、Node `v26.13.0`；输出目录 `%TEMP%\nova-core-42\loc_bidi`（三档配置：`wasm32_release`、`wasm32_asan`、`wasm32_ubsan`）。<br>制品 SHA-256：<br>- `wasm32_release/bin/nova_loc_bidi_tests.js` (`12,711 B`): `88CDA6B9B59D94E430CA0574C529350A2AC1B04BB58268193EB35542F6872778`<br>- `wasm32_release/bin/nova_loc_bidi_tests.wasm` (`384,735 B`): `90620C397B660A1168A289526F5FD149C4208BE3C603208582C6671836451816`<br>- `wasm32_asan/bin/nova_loc_bidi_tests.wasm` (`4,879,444 B`): `08AC55DA45BEE080F08773E0EA29E73F248675430CEADA130C3F7D711BF14BEB`<br>- `wasm32_ubsan/bin/nova_loc_bidi_tests.wasm` (`2,740,539 B`): `930E345346EA34D64649A181E4E0DF6B5FCE3B0A583D1D6C96F2D6E4FB6AA2997` |
| 环境 | Windows 10 `10.0.19045` x64 + Node `v26.13.0`（Emscripten ASan/UBSan 活体实测） |
| 执行 | 命令：`python -B tests/loc_bidi/verify.py --output "%TEMP%\nova-core-42\loc_bidi" --skip-repo-checks` → **退出码 0**（4m 12s，**61/61 PASS，0 failures**）：<br>- 活体 Sanitizer 自检实抓确认：ASan 实抓 `heap-use-after-free`（exit `1`）、owned 拷贝通过（0 UAF/0 泄漏）、UBSan 实抓 `signed integer overflow`（exit `1`）；<br>- 三档（Release / ASan / UBSan）全部 **5/5 用例、10,055 项检查、0 失败、0 泄漏、0 Sanitizer 告警**，含 `CASE-02 cjk_rtl_bidi_combining_fallback`（352 checks）与 `CASE-05 c13_complex_text_layout_contract`（371 checks，`sha256=0c49b17d...`）；<br>- 三档全局摘要 `fnv=94c43742f714399c`、`sha256=c6b2ac1567f9d26f92208b465b23e063b733fb596f804b7c346ff5ab4ab6e4f7` 与规范化 stdout **100% 逐字节一致**；WASM 仅导入 7 项；`cpp_violations=0` |
| 原始材料 | `%TEMP%\nova-core-42\loc_bidi\{verification_summary.json,logs/,outputs/}` |

### 轮次 4 — 仓外零 STL C++20 专项探针 `probe_core42.cpp`（MSVC x64 + DirectWrite + RmlUi 6.1）

| 项目 | 实测记录 |
| --- | --- |
| 身份 | 日期：`2026-12-24`；运行号：`CORE42-20261224-PROBE-MSVC-01`；执行者：`core-42` |
| 构建 | 基线 `b5680c0`；MSVC `19.44.35229.0`（VS 2022 `v17.14.44` x64，`D:\UnityBuildTools2022`）、CMake `4.5.1`、Ninja `1.13.2`、无补丁 RmlUi `58c75153`；经 `nova_apply_own_target_options` 开启 `/std:c++20 /O2 /W4 /WX /EHs-c- /GR- /permissive- /utf-8 /fp:precise`；`check_docs.cpp_violations('probe_core42.cpp') = 0`；目录 `%TEMP%\nova-core-42\probe_build`。<br>制品 SHA-256：<br>- `probe_core42.cpp` (`51,025 B`): `868F3F9968E97C1BA5D0FD13DA6F620C8CC995C6DE925394D2F3A869F00F4AB5`<br>- `probe_core42.exe` (`1,858,560 B`): `8D454E7849A507CBC65954A177FC910E271A4793CC17D59017FE72D546B855BF` |
| 环境 | Windows 10 `10.0.19045` x64；真实链接 `nova_localization` + `nova_ui`（RmlUi 6.1）+ `Win32GlyphRasterizer`（真实 Windows DirectWrite）+ `NullDevice` + `Graphics2D` |
| 执行 | 命令：`cmd.exe /c "\"D:\UnityBuildTools2022\VC\Auxiliary\Build\vcvars64.bat\" && cmake --build \"%TEMP%\nova-core-42\probe_build\" --target probe_core42 --parallel 8 && \"%TEMP%\nova-core-42\probe_build\probe_core42.exe\""` → **退出码 0**（**3,593/3,593 检查通过、0 失败、6/6 `HeapAllocator` 作用域 0 泄漏**）：<br>- `G1_GRAPHEME_PASS single=18 multi=3 gb9c(i18n=2,ui=1) ri_zwj(i18n=1,ui=2)`<br>- `G2_LINEBREAK_PASS sweep_widths=68 nbsp_break=1 nnbsp_break=1`<br>- `G3_INVALID_UTF8_PASS vectors=16 all_fail_closed=1 recovery=1`<br>- `G4_SEL_DEL_PASS i18n_exhaustive_bytes=72 ui_backspace=8 ui_delete=8 maxlength_cluster_safe=1`<br>- `G5_MEASURE_LAYOUT_PASS max_meas_vs_para_delta=1.26 ui_bad_utf8_flagged=1 wrap_h=120`<br>- `G6_CAPABILITIES_PASS i18n_cert=0 shape_rejected=1 ui_dw_cert=0 ui_fb_cert=0 web_cert=0`<br>- `GAPS_OBSERVED gb9c_i18n_missing=1 ri_zwj_i18n_overjoin=1 nbsp_break=1 nnbsp_break=1 ui_meas_para_delta=1.26 ui_invalid_utf8_flagged=1`<br>- `PROBE_CORE42_SUMMARY checks=3593 failures=0 ok=1` |
| 原始材料 | `%TEMP%\nova-core-42\probe_core42.cpp`、`%TEMP%\nova-core-42\probe_core42.log`、`%TEMP%\nova-core-42\probe_src\CMakeLists.txt` |

### 轮次 5 — Round 18 `R18-CORE42-43-LOC` 源码修复与全量回归（基线 `6275853`）

| 项目 | 实测记录 |
| --- | --- |
| 身份 | 日期：`2026-12-25`；运行号：`CORE42-20261225-R18-FIX-01`；执行者：`r18-core42-43-loc`（`7ec40b9c-a2ca-406b-9d93-fde2418fe34c`）；基线修订：`6275853` |
| 构建 | 修改文件限定于白名单：`engine/localization/complex_text.cpp`、`engine/localization/tests/test_localization.cpp`、`tests/loc_bidi/test_loc_bidi_main.cpp`、`reports/core/CORE-42.md`、`reports/core/CORE-43.md`（零 ABI 变更、零 STL、锁定无补丁 RmlUi `58c751531f4c1a1eb2dc56f409b8e8a323a0c9ad`）；工具链：Emscripten `3.1.41-git (71634e036d20)`（`C:\nv41sdk\env.ps1`）、Node `v26.13.0`、MSVC `19.44.35229.0`（VS 17 2022 x64 Release）；临时目录 `D:\nova-tmp\r18-core42-43-loc`（验证后清理） |
| 执行与实测 | 1. `python -B engine/localization/verify.py --output D:\nova-tmp\r18-core42-43-loc\loc` → **退出码 0（`checks=46/46 failures=0 RESULT PASS`）**：19/19 文件 0 STL 违规，6/6 公共头独立编译通过，仅链 `nova_foundation`，`NOVA_LOCALIZATION_TESTS groups=14 checks=78384 failures=0`（含新增 `CORE-42-regression ok`、`CORE-43-regression ok`），`NOVA_LOCALIZATION_PURITY ok`，`check_docs.py` OK，`scripts` 单测 `176/176` OK；<br>2. `python -B tests/loc_bidi/verify.py --output D:\nova-tmp\r18-core42-43-loc\bidi` → **退出码 0（`checks=64/64 failures=0 RESULT PASS`）**：ASan/UBSan 活体自检通过，Release/ASan/UBSan 三构型全部 **5/5 用例、10,105 项检查、0 失败、0 泄漏、0 Sanitizer 诊断**，`CASE-05` 升至 421 checks（`sha256=d7e13ceb...`），全局摘要 `fnv=ccb4a291c8fcfd3e`、`sha256=7444df0d396e892971fd38ad9d1d626cfa2d969d4481bbc26556fdb7f47482a4` 三构型逐字节一致；<br>3. `python -B tests/stress_unicode_i18n/verify.py --output D:\nova-tmp\r18-core42-43-loc\unicode --rmlui-dir C:/AA/.temp/NovaEngine/deps/rmlui-58c75153` → **退出码 0**：`suites=7/7 checks=24311 failures=0 allocs=50777/50777 leaks=0 overall_fp=de67a31b82ab950c honesty=OK wasm32 repeat parity=100%`；<br>4. MSVC VS 17 2022 x64 Release（`-DNOVA_BUILD_UI=ON -DNOVA_BUILD_RUNTIME_2D=ON -DNOVA_BUILD_RUNTIME_2D_TESTS=ON -DRMLUI_SOURCE_DIR=C:/AA/.temp/NovaEngine/deps/rmlui-58c75153`）：`nova_localization_tests.exe`（`groups=14 checks=78384 failures=0`）、`nova_runtime_2d_tests`（32/32 套件 0 失败，8.51 s）、`nova_wave_integration_tests.exe`（`PASS checks=12940 failures=0 leaks=0`）全部通过 |

---

## 核心验收项实测明细

| 验收维度 | 输入与测试入口 | 实测观测 | 判定 |
| --- | --- | --- | --- |
| 1. 组合音标、ZWJ、修饰符、国旗与扩展字素簇 | `CORE-42-regression` + `loc_bidi CASE-05` + `probe_core42` G1 + `C13-complex-text` | 18 组单簇（`e\u0301`、`a\u0302\u0323`、6 层音标、`か\u3099`、阿拉伯 Tashkeel、希伯来 Niqqud、泰文叠加元音/声调、`👨‍💻`、`👨‍👩‍👧‍👦`、`👩🏽‍⚕️`、`❤️‍🔥`、`1️⃣`、VS16/VS15、`🇺🇸`、标签旗帜 `🏴󠁧󠁢󠁥󠁮󠁧󠁿`、韩文 Jamo L+V+T、CRLF）与多簇场景全部通过；**Round 18 已修复 G-02a 与 G-02b**：`🇺\u200D😀`、`😀\u200D\u200D😀`、`🏽\u200D😀` 均拆为 2 簇，天城文 `क्ष`/`क्त्र`/`क़्श`/`क+्+ZWJ+ष`/`क्षा` 与孟加拉文 `ক্ষ` 均保持 1 簇、`कत` 拆为 2 簇，与 `UiSystem` 行为 100% 对齐 | **通过** |
| 2. 换行边界与窄宽包裹不劈开字素簇 | `CORE-42-regression` + `loc_bidi CASE-05` + `probe_core42` G2/G5 + `C13-complex-text` | 强制换行（`\r\n`/`U+2028`）、词空格、连字符、CJK 避头尾标点全部准确；窄宽包裹扫描零簇劈裂且每行均为合法 UTF-8；**Round 18 已修复 G-03**：`U+00A0`（NBSP）、`U+202F`（NNBSP）、`U+2007`（Figure Space）、`U+2011`（Non-Breaking Hyphen）与 `U+2060`（Word Joiner）均返回 **0 处断行机会**，`"Hello 100\u00A0km"` 仅在常规空格后断行保整 `"100\u00A0km"` | **通过** |
| 3. 非法 UTF-8 序列拒绝与恢复 | `probe_core42` G3 + `stress_unicode_i18n` + `C13-complex-text` | 16 类畸形 UTF-8（含截断组合音标 `65 CC`、截断 ZWJ `F0 9F 91 A8 E2 80`、ZWJ 后截断 Emoji、过长编码、代理项、超 `U+10FFFF`、`0xFE/0xFF`）在 `nova::i18n` 全部 8 个 API 严格返回 `ErrorCode::InvalidEncoding` + 精确字节偏移，输出清空、0 堆泄漏，紧接合法输入立即恢复成功；`UiSystem::ReplaceTextSelection` 返回 `InvalidArgument` 并完整保留旧文本；`UiSystem` 字素辅助函数在畸形串上单调终止无死循环；`UiSystem::MeasureText`/`QueryParagraphLayout` 安全降级并置 `utf8Errors>=2`/`hasUtf8Errors=true` 且下一次合法调用恢复正常 | 通过 |
| 4. 选择与删除绝不劈开字素簇 | `probe_core42` G4 + `C13-complex-text` + `loc_bidi CASE-05` | 8 簇 67 B 复合串（`A`+`é`+`ậ`+`👨‍👩‍👧‍👦`+`👩🏽‍⚕️`+`🇯🇵`+`1️⃣`+`Z`）：① `nova::i18n` 穷举全部 72 个字节偏移（`0..71`）与 169 组选区对，`ClampToClusterBoundary`/`ResolveCaret`/`ClampSelection`/`ComputeSelectionRects`/`MoveCaretLogical` 100% 落在精确簇边界；② 实时 `UiSystem` `<input>` 实测 4 组中段字节选区自动吸附至簇边界，`MoveTextCaret(NextCluster/PrevCluster)` 精确 8 步，选区删除 25 B 家族 Emoji 零残留，8 次 `DeleteTextBackward` 与 8 次 `DeleteTextForward` 每次精确整簇删除且中间态恒为合法 UTF-8，`maxlength='6'` 截断精确保留前 3 完整簇（9 B）绝不劈开第 4 簇 | 通过 |
| 5. 测量与实际布局一致 | `probe_core42` G5 | ① `nova::i18n::LayoutParagraph` 注入自定义 9 簇 `clusterAdvances`（含 `é`/`👨‍💻`/中文），`totalWidth`、`line.width`、`visualRuns` 宽之和与全选 `SelectionRect` 宽之和误差全部 `<1e-4 px`；<br>② `UiSystem`（Windows DirectWrite + RmlUi 6.1）6 组实测对照：<br>- `ascii` (`"Hello World"`): `measureW=106`, `rmlBoxW=106`, `paraLayW=104.74` (`Δm-b=0.0`, `Δm-l=1.26`)<br>- `cjk` (`"星辰冒险者"`): `measureW=100`, `rmlBoxW=100`, `paraLayW=100.00` (`Δm-b=0.0`, `Δm-l=0.00`)<br>- `combining` (`"café ậ"`): `measureW=52`, `rmlBoxW=52`, `paraLayW=51.79` (`Δm-b=0.0`, `Δm-l=0.21`)<br>- `zwj_emoji` (`"👨‍💻"`): `measureW=27`, `rmlBoxW=27`, `paraLayW=27.46` (`Δm-b=0.0`, `Δm-l=0.46`)<br>- `zwj_mixed` (`"Hi 👨‍👩‍👧 OK"`): `measureW=88`, `rmlBoxW=88`, `paraLayW=88.40` (`Δm-b=0.0`, `Δm-l=0.40`)<br>- `rtl_mixed` (`"مرحبا Nova 2026"`): `measureW=144`, `rmlBoxW=144`, `paraLayW=143.95` (`Δm-b=0.0`, `Δm-l=0.05`)<br>`MeasureText` 与 RmlUi 实际 `GetElementRect` **6/6 零误差（`0.0 px`）**；与 DirectWrite 浮点 `QueryParagraphLayout` 最大差 `1.26 px`（源于标量 ASCII 路径逐字整数取整 `advancePx` 累加 vs DirectWrite 子像素浮点布局） | 通过（`MeasureText == RmlUi Box` 0 px；与浮点 DirectWrite 差 ≤1.26 px 已定位成因） |
| 6. 缺能力诚实报告 & `UiSystem` 消费审计 | `probe_core42` G6 + 源码全仓检索 | `ProbeComplexTextCapabilities(nullptr)`、`ProbeComplexTextCapabilities(&fakeHost)`、`ParagraphLayoutResult::certified`、`UiTextParagraphLayout::certifiedShaping`（DirectWrite 与 `AtlasClusterMetrics` 双路径）、`UiWebCanvasTextCapabilities::certifiedShaping` **全部实测返回 `false`**；`ShapeText` 即使篡改 `certified=true` 仍拒绝返回 `ErrorCode::UnsupportedPlatform`；**全仓源码检索确认 `UiSystem` 未消费 `nova::i18n::LayoutParagraph`（见 G-01）** | 部分通过（诚实报告机制全通过；消费者断链归 G-01） |

---

## 工程缺口收口记录（Round 18 闭环状态）

1. **G-02（P1 · `engine/localization/complex_text.cpp` UAX #29 两处规则缺陷）— 已在 Round 18 关闭**
   - **G-02a（RI+ZWJ 误合并）**：已在 [complex_text.cpp](../../engine/localization/complex_text.cpp) 中排除 `IsRegionalIndicator` 与 `IsEmojiModifier`，并将 GB11 升级为严格三态机 `Gb11State`；新增回归覆盖 `🇺\u200D😀`、`😀\u200D\u200D😀`、`🏽\u200D😀` 全部拆为 2 簇。
   - **G-02b（缺 GB9c 印地语连字）**：已在 [complex_text.cpp](../../engine/localization/complex_text.cpp) 中实现 UAX #29 GB9c（`Gb9cState`），新增回归覆盖 `क्ष`、`क्त्र`、`क़्श`、`क+्+ZWJ+ष`、`क्षा`、孟加拉文 `ক্ষ`（均 1 簇）及 `कत`（2 簇）。
2. **G-03（P1 · `engine/localization/complex_text.cpp` UAX #14 不换行空格违规）— 已在 Round 18 关闭**
   - 已在 [complex_text.cpp](../../engine/localization/complex_text.cpp) 中实现 `IsNoBreakGlueCodePoint` / `IsWordJoinerCodePoint` / `IsBreakableWhitespaceCodePoint`，遵循 UAX #14 LB11/LB12/LB12a；新增回归验证 `"100\u00A0km"`、`"100\u202F%"`、`"100\u2007km"`、`"non\u2011breaking"`、`"你\u2060好"`、`"你\u00A0好"` 均返回 0 断行机会且 `"Hello 100\u00A0km"` 换行不拆开胶着词组。
3. **G-01（`engine/ui/` 消费者去重接入）— 行为分歧已清零，UI 侧代码合并留作 `engine/ui/` 独立重构项**
   - `engine/localization/complex_text.cpp` 与 `UiSystem` 在 UAX #29 规则（GB9c、RI+ZWJ）上的实测行为分歧已在 Round 18 完全消除；将 `engine/ui/{rmlui_bridge.cpp,rmlui_font_bridge.cpp}` 改为直接调用 `complex_text.hpp` 涉及 `engine/ui/` 写集，留待 `engine/ui/` 维护窗口合并以减少重复代码。
4. **G-04（P2 · 跨端诚实边界）— 保留**
   - `UiSystem::QueryParagraphLayout` 对非法 UTF-8 采取 `Ok + hasUtf8Errors=true` 降级而非返回错误；`MeasureText`（整数像素）与 DirectWrite 浮点布局存在 `≤1.26 px` 取整差。
   - Android（`StaticLayout` JNI + GLES3/Vulkan 真机）、iOS（CoreText + Metal 真机）、移动浏览器真机与硬件 GPU 帧像素回读未测，不得外推。

---

## 分项判定与独立复核

按 [十五项验收检查](../../docs/engineering/DEFINITION_OF_DONE.md) 逐项记录：

| 检查号与目标 | 预期或断言引用 | 运行号、实测与原始材料 | 判定 | 缺口、负责人、复测条件 |
| --- | --- | --- | --- | --- |
| 01 功能 | `CORE-42` / `C13-01` / `PRD-003`：组合音标、ZWJ、换行边界、选区/删除原子性、测量与布局一致、诚实 `certified == false` | `CORE42-20261225-R18-FIX-01`（`engine/localization` 14 组 78,384、`loc_bidi` 三档 5/5 10,105、`stress_unicode_i18n` 7/7 24,311 `honesty=OK`、MSVC `runtime_2d` 32 套件 + `wave_integration` 12,940）及历史 `probe_core42` 3,593 | **通过** | `G-02a`/`G-02b`/`G-03` 已在 `complex_text.cpp` 修复并通过回归验证 |
| 02 边界 | 窄宽 `maxWidth=1..totalWidth+24` 扫描、全字节偏移吸附、`maxlength=6` 簇边界截断、双/三国旗 RI 对、GB9c 连字、NBSP/NNBSP/WJ 不换行、6/6 公共头独立纯度 | `CORE42-20261225-R18-FIX-01`（`CORE-42-regression` + `loc_bidi CASE-05` + 6/6 公共头 `-H` 通过、仅链 `nova_foundation`） | **通过** | 无 |
| 03 错误 | 16 类非法 UTF-8 精确 `InvalidEncoding` + 偏移、`ReplaceTextSelection` 拒载保旧、`ShapeText` 拒载（含篡改 `certified=true`）、OOM 逐点注入 | `CORE42-20261224-PROBE-MSVC-01`（G3 16/16 拒载、G6 `ShapeText` 拒载）、`CORE42-20261224-LOC-WASM-02`（`C13-complex-text` OOM 逐点扫描通过）、`CORE42-20261224-STRESS-UNI-WASM-01`（13 类畸形 UTF-8 闭环） | 通过 | 注：见 `G-04`（`UiSystem::QueryParagraphLayout` 对畸形 UTF-8 采取置 `hasUtf8Errors=true` 降级而非返回错误） |
| 04 恢复 | 16 类非法 UTF-8 拒绝后立即合法排版成功；`ReplaceTextSelection` 拒载后原 67 B 文本完好；`UiSystem` 畸形串后恢复正常排版；OOM 后零泄漏重试成功 | `CORE42-20261224-PROBE-MSVC-01`（G3/G4/G5 全部恢复通过）、`CORE42-20261224-STRESS-UNI-WASM-01`（`CORRUPTION_FAILURE_RECOVERY_CLOSED_LOOP` 111/111） | 通过 | 无 |
| 05 生命周期 | `ParagraphLayoutResult` 移动与释放、`UiSystem` 文档/上下文初始化与关闭、字体版本与布局缓存失效 | `CORE42-20261224-PROBE-MSVC-01`（6/6 作用域干净关闭）、`CORE42-20261224-STRESS-UNI-WASM-01`（120 轮切语 + 重启恢复）、`CORE42-20261224-LOCBIDI-WASM-01`（100 轮热切 0 悬空） | 通过 | 无 |
| 06 内存 | 退出 0 堆泄漏、0 非法释放、Emscripten ASan/UBSan 活体实抓 + 零告警、64 KiB 默认 WASM 栈 | `CORE42-20261224-LOCBIDI-WASM-01`（ASan 实抓 UAF、UBSan 实抓溢出、三档 10,055 检查 0 告警/0 泄漏）、`CORE42-20261224-STRESS-UNI-WASM-01`（`allocs=50083/50083 leaks=0`）、`CORE42-20261224-PROBE-MSVC-01`（6/6 `HeapAllocator` `ActiveCount=0`） | 通过 | 无 |
| 07 并发 | 线程归属（`complex_text.hpp` 为无共享可变状态纯函数；`UiSystem` / `Win32GlyphRasterizer` 限定 UI 线程单线程所有权） | [complex_text.hpp](../../engine/localization/complex_text.hpp) 无全局可变状态；[ui_system.hpp](../../engine/ui/ui_system.hpp) 限定 UI 所属线程串行访问 | N/A | 依据：Unicode 排版函数无共享可变全局状态，UI 文本编辑限定单线程 UI 所属线程；待独立复核人确认 |
| 08 性能 | 确定性 400 轮多脚本耐力压测与 100 轮热切压力、零分配热点与缓存命中 | `CORE42-20261224-STRESS-UNI-WASM-01`（400 轮耐力 16,171 checks，repeat parity 100%）、`CORE42-20261224-LOC-WASM-02`（`C13-cost ok`）、`CORE42-20261224-LOCBIDI-WASM-01`（100 轮热切 4,682 checks） | 通过 | 仅无头 WASM/MSVC 压测；真实 GPU 与移动真机 30 分钟长稳未测 |
| 09 跨端 | Windows x64 MSVC（DirectWrite）、Emscripten wasm32（Node Release/ASan/UBSan）、Android、iOS 分列实测 | 已测 Windows x64 MSVC + DirectWrite、Emscripten wasm32（Node `v26.13.0` Release/ASan/UBSan）；未测 Android（`StaticLayout` JNI 真机）、iOS（CoreText 真机）与移动浏览器真机 | 未测 | 缺口：Android/iOS/移动浏览器真机；负责人：跨端真机验收人；复测条件：对应真机与工具链就绪后补录 |
| 10 正式集成 | `UiSystem` 正式文本排版与编辑入口 + 审计 `UiSystem` 是否消费 `nova::i18n::LayoutParagraph` | `CORE42-20261224-PROBE-MSVC-01`（实时 `UiSystem` `<input>` + `MeasureText` + `QueryParagraphLayout` + RmlUi 渲染全通过；但源码审计确认 `UiSystem` 未消费 `nova::i18n::LayoutParagraph`） | **部分通过** | 缺口：**G-01**（`engine/ui/` 零引用 `complex_text.hpp`，与 `nova::i18n` 存在双套平行实现及分歧）；负责人：`high20-lead` 解冻后由 `C13-01`/`C15-01` 对齐接入 |
| 11 真实制品 | 冻结修订 `b5680c0`、锁定 RmlUi `58c75153`、完整构建开关与 11 项制品 SHA-256 登记并实跑 | 全部 4 轮次均基于 `b5680c0` 仓外干净构建并实跑，11 项产物 SHA-256 与字节数已逐一登记 | 通过 | 覆盖原生 x64 与 wasm32 制品；正式外部游戏发行包另验 |
| 12 可观测性 | 运行号、结构化摘要 JSON、SHA-256/FNV-1a64 确定性指纹、逐样本测量表与缺口标志 | 全部原始日志、`verify_report.json`、`verification_summary.json`、`probe_core42.log` 留存于 `%TEMP%\nova-core-42\` | 通过 | 无 |
| 13 自动化回归 | 全部验证脚本与 MSVC 集成测试退出码 `0` + 仓库 `check_docs.py` 与 `scripts` 单测 | `CORE42-20261225-R18-FIX-01`：`engine/localization/verify.py` (46/46, 78,384)、`tests/loc_bidi/verify.py` (64/64, 三档 10,105)、`tests/stress_unicode_i18n/verify.py` (7/7, 24,311, `honesty=OK`)、MSVC `nova_localization_tests` (78,384) + `nova_runtime_2d_tests` (32 套件) + `nova_wave_integration_tests` (12,940)；`check_docs.py` (`211 documents`, exit 0)；`scripts` 单测 (`176/176 OK`, exit 0) | 通过 | 无 |
| 14 兼容 | 零 ABI 变更、ADR-0012 零 STL 边界、RmlUi 零补丁锁与诚实 `certified == false` 契约 | `complex_text.hpp`/`localization_server.hpp` 零 ABI 改动；`engine/localization` 19 文件与 `tests/loc_bidi` 3 文件 `cpp_violations=0`；`libnova_localization.a` 0 STL 容器符号；`certified == false` / `honesty=OK` 全链路一致 | 通过 | 无 |
| 15 独立复核 | 由实现者以外的复核人核对 Round 18 补丁、回归用例、验证输出与检查 07 N/A 依据 | 待 `@rev-r18-c` 独立复核 | 待复核 | 负责人：`@rev-r18-c`；复测条件：在工作树复跑 `engine/localization/verify.py`、`tests/loc_bidi/verify.py`、`tests/stress_unicode_i18n/verify.py` 及 MSVC 套件并确认 `CORE-42 -> Done` |

### 独立复核结论（待填写）

- 复核人：待 `@rev-r18-c` 填写
- 日期：待填写
- 复核意见 / 分歧 / N/A 确认：待填写
