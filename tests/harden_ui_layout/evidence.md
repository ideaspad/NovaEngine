# UI Model / Binding / Glyph-Cache 加固与性质回归验证记录 (`tests/harden_ui_layout`)

本记录对应 `unit-harden-13` 子系统加固切片 `tests/harden_ui_layout/`，覆盖 **UI Model/Binding**、**元素代际句柄与样式拒绝**、**DynamicGlyphAtlas 脏矩形与 LRU 淘汰**、**Tofu 占位回退与畸形输入**、**Locale 切换期间命中测试捕获冻结与回滚** 以及 **600 步确定性状态机模糊测试**。

## 1. 身份、范围与基线

| 项目 | 记录值 |
| --- | --- |
| 日期 / 隔离运行目录 | 2026-12-15 / `C:/AA/.temp/NovaEngine/unit-harden-13/run1/` |
| 写入范围 | 仅新建 `tests/harden_ui_layout/` 4 文件（`CMakeLists.txt`、`test_harden_ui_layout.cpp`、`verify.py`、`evidence.md`），零修改目录外及受保护源码 |
| 被测子系统 | `engine/ui/`（`nova_ui`）、`engine/localization/`（`nova_localization`）、`engine/foundation/`、`engine/rendering/rhi/`、`engine/rendering/renderer_2d/` |
| 锁定第三方依赖 | `RmlUi 6.1` commit `58c751531f4c1a1eb2dc56f409b8e8a323a0c9ad`（`C:/AA/.temp/NovaEngine/deps/rmlui-58c75153`，`git status --short` 为空，**0 本地补丁**） |
| 约束基线 | [ADR-0012](../../docs/adr/0012-stl-boundary.md) 严格零 STL、[C++ 编码规范](../../docs/engineering/CPP_STYLE.md) |

## 2. 工具链、编译门禁与复现命令

- **Native x64**：Windows x64，`g++.EXE (GCC) 15.1.0`，GNU `nm`，CMake + Ninja。
- **Emscripten wasm32**：`emcc 3.1.41 (71634e036d20209a5d81c2b2171e145b44de1e12)`，`emnm`，Node `v26.8.1`。
- **自有目标编译选项**：`-std=c++20 -O2 -Wall -Wextra -Werror -fno-exceptions -fno-rtti -ffp-contract=off`。
- **RmlUi 裁剪门禁**：`BUILD_SHARED_LIBS=OFF`、`RMLUI_FONT_ENGINE=none`、`RMLUI_SVG_PLUGIN=OFF`、`RMLUI_LOTTIE_PLUGIN=OFF`、`RMLUI_THIRDPARTY_CONTAINERS=OFF`、`rmlui_core` 仅 `PRIVATE` 链接于 `nova_ui`。

### 独立复现命令（在 `c:/AA/tools/GameEngine` 执行）

```powershell
python -B tests/harden_ui_layout/verify.py --output C:/AA/.temp/NovaEngine/unit-harden-13/review
python scripts/check_docs.py
python -B -m unittest discover -s scripts -p "test_*.py"
```

## 3. 双端构建、零 STL / 零禁用符号与一致性审计

| 检查项 | Windows x64 (`g++ 15.1.0`) | Emscripten wasm32 (`em++ 3.1.41` / Node `v26.8.1`) | 判定 |
| --- | --- | --- | --- |
| 自有测试 `-H` 包含闭包（无 RmlUi 路径） | 零 RmlUi 头、零禁用 STL 头 | 零 RmlUi 头、零禁用 STL 头 | **PASS** |
| `CMakeCache.txt` 裁剪项 | `FONT_ENGINE=none`, `SVG=OFF`, `LOTTIE=OFF`, `THIRDPARTY_CONTAINERS=OFF` | 同左 | **PASS** |
| 链接图（`harden_ui_layout.map`） | `20,219,406 B`，零 FreeType/SVG/Lottie 符号 | `15,345,899 B`，零 FreeType/SVG/Lottie 符号 | **PASS** |
| `librmlui.a` 符号表审计 | `nm --defined-only` `160,591` 行，零禁用符号 | `emnm --defined-only` `61,757` 行，零禁用符号 | **PASS** |
| 实跑断言与 Foundation 内存泄漏 | `suites=6/6`, `checks=2915`, `failures=0`, `allocs=5504/5504`, `leaks=0` | `suites=6/6`, `checks=2915`, `failures=0`, `allocs=5504/5504`, `leaks=0` | **PASS** |
| 跨端输出与指纹一致性 | `overall_fp=7f55cfc71a6673dd` | `overall_fp=7f55cfc71a6673dd`（**逐行 100% 一致**） | **PASS** |

## 4. 六组加固与性质回归套件结果

| 套件 | 断言数 | Foundation 泄漏 | 指纹（双端一致） | 核心覆盖的边界、畸形输入与不变量 |
| --- | --- | --- | --- | --- |
| `MODEL_BINDING_HARDEN` | 154 | 0 | `39ae04af71b5e915` | 8 Model / 32 Field / 16 Action 容量上限与越界拒绝；跨类型重复字段名拒绝；4 种类型错配写入保护原 DOM；`INT32_MIN`/`INT32_MAX` 与 220B 超长文本确定性 127B 截断；5 类 Action 参数封送；同 Tick `(tick, actionId, sourceElementId)` 去重 vs 异源按钮不去重；分批 FIFO `DrainActionEvents`；单帧 32 字段风暴 + Resize 批处理重排 `<= 1`；销毁上下文后晚到写入拒收 |
| `ELEMENT_HANDLE_LIFECYCLE` | 49 | 0 | `5f444ae60fc40c4f` | 首排前 `ProcessPointerMove`/`Click`/`KeyEvent` 全拒收门禁；6 组畸形内联主题 RCSS + 5 组畸形/未闭合/缺失外链 RML 全部拒绝且 100% 保留活文档、焦点与 IME 预编辑/已提交值；加载新文档立即递增 `documentGeneration`、同槽复用并使全部旧元素/文档句柄返回 `StaleLease`/`InvalidHandle` |
| `GLYPH_CACHE_DIRTY_RECT_EVICTION` | 390 | 0 | `b6a33f2cd24294a9` | 非法配置与未初始化防护；多字号混合 Shelf-Skyline 装箱几何无重叠（含 Page 0 预留 Tofu 槽隔离）与 1px Padding 零像素渗漏；脏矩形包围盒精确等于新增字形并集且增量上传字节严格小于整页；同帧固定（`pinnedInFrame`）与在途 GPU 提交（`IsPageInFlight`）双重禁止淘汰；部分 GPU 完成选择性淘汰空闲页（仅被淘汰页递增 `pageGeneration` 并标全页脏）；3 页严格 LRU 淘汰序；Page 0 淘汰后预留 Tofu 槽像素完好；超页尺寸字形安全降级占位；`InvalidateCodepoint` 多字号清理与 `RebindDevice` 新 Epoch 重建 |
| `TOFU_FALLBACK_HARDEN` | 49 | 0 | `13383f91810917d7` | Page 0 Tofu 边框+对角线像素逐字节不变量；欠长缓冲拒写零越界；Emoji/Arabic/Cyrillic/PUA/控制符/`U+FFFD`/`>U+10FFFF` 缺字计数隔离；畸形 UTF-8 语料（孤立续字节、截断 2/3/4 字节、过长编码、UTF-16 代理项、`0xFE`/`0xFF` 混排有效 CJK/ASCII）在 `MeasureText` 与 RML 渲染管线安全降级；`SetFontMissing` 切换恢复；`CanvasGlyphRasterizer` 宿主回调返回 `false`、零宽位图谎报、负尺寸、`SetForceEmptyBitmap` 均计入独立 `hostRasterizeFailureCount` 且不污染缓存，瞬态故障恢复后即刻命中；严格守恒 `placeholderFallbackCount == missingCodepointCount + hostRasterizeFailureCount + atlasFullCount` |
| `LOCALE_SWITCH_HIT_TEST_CAPTURE_FREEZE` | 178 | 0 | `20533da8494e5c54` | 集成 `UiSystem` + `LocalizationServer` + `LocalePointerGate` + `ILocaleConsumer`：按住 `#btn_confirm` 期间触发 `en-US -> zh-CN` 布局重排按钮换位（原坐标下变为 `#btn_cancel`），验证 `InteractionGeneration` 递增、捕获立即冻结取消、旧/新代际晚到抬起均返回 `RejectedCanceled` 且零误触发事件；屏幕旋转 `NotifyLayoutRotation` 捕获失效；`PrepareLocale` 故障注入与畸形主题 RCSS 触发 `RollbackLocale` 保留原活捕获与 DOM；订阅回调内重入切语返回 `InvalidState`；`PseudoLocalize` + `DetectTextOverflow` 溢出检测与多语种图集轮换；跨模态+切语按键捕获抑制与 `UiKeyCaptureState` 64 键上限边界 |
| `DETERMINISTIC_STATE_FUZZ` | 2095 | 0 | `a0063cc27cb6333f` | 600 步确定性 `XorShift64`（seed `0x2026121555494C59`）状态机模糊测试，交错执行模型变更、6 字形突发解析（含缺字/阻塞）、脏矩形上传与随机部分 GPU 完成、重排渲染、切语提交/回滚、旋转与指针按抬；每步持续校验在途页零淘汰、Tofu 槽完整、图集计数守恒、裁剪栈归零与捕获冻结不变量，实测触发真实页淘汰与取消抬起拒收 |

## 5. 仓库文档/单测检查与边界声明

- `python scripts/check_docs.py`：退出 0（零 ADR-0012 / 链接 / 索引违规）。
- `python -B -m unittest discover -s scripts -p "test_*.py"`：全部通过。
- **诚实边界**：本套件在桌面 Windows x64 与 Node Emscripten wasm32 Headless 环境下使用 `rhi::NullDevice` 与 `Graphics2D` 验证状态机、图集像素与几何提交不变量，未外推真机 GPU 像素回读或物理微信小游戏宿主 Canvas 2D 运行时行为。
