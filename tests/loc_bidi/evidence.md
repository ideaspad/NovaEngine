# M4 多语言本地化 Bidi/复数与热切语言压力专项验收证据（`tests/loc_bidi`）

2026-12-15，`loc-bidi`。对应 [本地化规范](../../docs/localization.md)、[M4 本地化既有证据](../../engine/localization/evidence.md)、[C++ 编码规范](../../docs/engineering/CPP_STYLE.md) 与 [ADR-0012](../../docs/adr/0012-stl-boundary.md)。

- **写入范围**：新建 `tests/loc_bidi/` 6 文件（`CMakeLists.txt`、`loc_bidi_support.hpp`、`sanitizer_selfcheck.cpp`、`test_loc_bidi_main.cpp`、`verify.py`、`evidence.md`），并在协调者授权（`#116`）下最小化修复实测暴露的 3 处 `engine/localization/` 真实缺陷（仅修改 `engine/localization/message_format.cpp` 与 `engine/localization/localization_server.cpp`）。
- **临时构建与日志**：全部位于仓库外 `C:/AA/.temp/NovaEngine/loc_bidi/`（及回归目录 `C:/AA/.temp/NovaEngine/loc_bidi_regression/`）。

## 复现命令与环境

在 `c:/AA/tools/GameEngine` 下执行（退出码均为 `0`）：

```powershell
python -B tests/loc_bidi/verify.py --output C:/AA/.temp/NovaEngine/loc_bidi
python -B engine/localization/verify.py --output C:/AA/.temp/NovaEngine/loc_bidi_regression
python -B scripts/check_docs.py
python -B -m unittest discover -s scripts -p "test_*.py"
```

- **实测工具链**：Windows x64，MinGW GCC `15.1.0`，Emscripten `3.1.41`（wasm32，Node `v26.8.1`），CMake `3.27.0-rc4`，Ninja `1.13.1`，Python `3.11.0`。
- **统一驱动结果**：
  - `tests/loc_bidi/verify.py`：**`75/75` 检查全通过，`RESULT PASS`**；
  - `engine/localization/verify.py`（修复后 0 回归）：**`72/72` 检查全通过，`RESULT PASS`**（双端 7 组 / `711` 项检查 / 0 失败 / 0 堆泄漏 / 逐字节一致）；
  - `python -B scripts/check_docs.py`：`OK 143 documents, 7 PRDs, 14 ADRs, 8 specs, 58 requirements, 58 scenarios, 58 tasks, 13 experiments, 446 execution units`；
  - `python -B -m unittest discover -s scripts -p "test_*.py"`：**`43/43 OK`**。

## 实测发现并经授权修复的 3 处 `engine/localization/` 真实缺陷

压力测试在首次未改引擎源码实跑时暴露出以下 3 处真实缺陷，经协调者 `#116` 批准实施最小化修复并全部纳入回归断言：

| 编号 | 位置与根因 | 修复前最小反例与影响 | 最小修复与修复后复测 |
| --- | --- | --- | --- |
| BUG-1 (P0) | `engine/localization/message_format.cpp:274-284`（`MessageCompiler::ParseSequence`）：调用 `ParsePlaceholder()` 会把参数名与分支键追加至 `m_ownedText`，但返回后未刷新 `literalStart = static_cast<uint32_t>(m.m_ownedText.Size())`，导致任意 `{...}` 之后的字面量切片整体左移。 | ① `"n={v, number} raw={v}"` 实出 `"n=0v raw0"`（泄露内部参数名 `v`）；② 韩文 `"{player}님 점수: {score, number}점"` 实出截断字节 `"민수player님 \xEC\xA09850sco"`，**`ValidateUtf8` 失败**；③ 阿拉伯文 `"مَرْحَبًا \u2066{player}\u2069: ..."` 丢失闭合 BiDi 隔离符 `U+2069`。 | 在 `message_format.cpp:283` 后补充 `literalStart = static_cast<uint32_t>(m.m_ownedText.Size());`（SHA-256 `64ed82ba223c136ff58af1a91e3a8c1771a1a0c9f27bb37da0638bd5116c1db7`）。修复后 18 项失败断言全绿，CJK/RTL/BiDi/混合插值输出 100% 合法 UTF-8。 |
| BUG-2 (P1) | `engine/localization/localization_server.cpp:157`（`AccentAscii`）：`case 'v': outLength = 2; return "\xE1\xB9\xBD";` 中 `ṽ`（U+1E7D）实际为 3 字节 UTF-8，误写长度 `2`。 | 对含小写 `v` 的文本（如 `"Save level {count} ..."`）调用 `PseudoLocalize` 会输出截断非法 UTF-8 `\xE1\xB9`。 | 修正为 `outLength = 3`（SHA-256 `11eab1e0496663f19647902af5bd995128c058ce64e1b218eadafff46f992b1d`）。修复后 CASE-02 对 `"Save level {count} 得分 e\u0301"` 实测通过 `ValidateUtf8` 且完整保留 `ṽ`（`\xE1\xB9\xBD`）。 |
| BUG-3 (P1) | `engine/localization/message_format.cpp:653-658`（`SelectPluralCategory`）：`if (n < 0) n = -n;` 在 `INT64_MIN` 时触发有符号整数溢出 UB。 | 传入 `INT64_MIN` 在 UBSan 下触发 `signed integer overflow`。 | 改为与 `AppendInteger` 一致的无符号幅值计算 `uint64_t n = count < 0 ? (static_cast<uint64_t>(-(count + 1)) + 1u) : static_cast<uint64_t>(count);`。CASE-01 对 `en`/`ru`/`ar` 传入 `INT64_MIN` 在 `wasm32_ubsan` 下 0 UB 全过。 |

## 四目标实跑与跨端输出哈希一致

全部 4 目标采用严格 `-std=c++20 -Wall -Wextra -Werror -fno-exceptions -fno-rtti -ffp-contract=off`，**规范化 stdout 与全部 SHA-256 / FNV-1a64 逐字节完全一致**，每组用例前后经 `nova::HeapAllocator` 核算 **`ActiveCount=0`、`ActiveBytes=0`**，且 ASan/UBSan 零报错、零泄漏：

| 目标配置 | 用例 / 检查数 | 失败 / 堆泄漏 | Sanitizer 诊断 | 全局摘要（`NOVA_LOC_BIDI_DIGEST`） | 纯度与导入 |
| --- | --- | --- | --- | --- | --- |
| `native_x64`（MinGW GCC 15.1.0 `-O2`） | 4 cases / 9,185 checks | 0 / 0 | N/A（MinGW 无 `libasan`/`libubsan`） | `fnv=e3f42cb6f3e11e8b`<br>`sha256=3ceb0812f4e71066ba7b548bbada5944f31e7733ce8fb7f7f1abed59ea2ec6c1` | `nm -C` 0 STL 容器符号；PE 仅导入 `KERNEL32.dll` + `msvcrt.dll` |
| `wasm32_release`（Emscripten 3.1.41 `-O2`） | 4 cases / 9,185 checks | 0 / 0 | N/A | `fnv=e3f42cb6f3e11e8b`<br>`sha256=3ceb0812f4e71066ba7b548bbada5944f31e7733ce8fb7f7f1abed59ea2ec6c1` | wasm 仅导入 7 个 `env`/`wasi_snapshot_preview1` 函数 |
| `wasm32_asan`（Emscripten 3.1.41 `-O1 -g -fsanitize=address -fno-sanitize-recover=all`） | 4 cases / 9,185 checks | 0 / 0 | **0 ASan/LSan 告警** | `fnv=e3f42cb6f3e11e8b`<br>`sha256=3ceb0812f4e71066ba7b548bbada5944f31e7733ce8fb7f7f1abed59ea2ec6c1` | 活体自检已证明 ASan 实抓 UAF |
| `wasm32_ubsan`（Emscripten 3.1.41 `-O1 -g -fsanitize=undefined -fno-sanitize-recover=all`） | 4 cases / 9,185 checks | 0 / 0 | **0 UBSan 告警** | `fnv=e3f42cb6f3e11e8b`<br>`sha256=3ceb0812f4e71066ba7b548bbada5944f31e7733ce8fb7f7f1abed59ea2ec6c1` | 活体自检已证明 UBSan 实抓溢出 |

### Emscripten ASan/UBSan 活体自检（`sanitizer_selfcheck.cpp`）

| 探针 | 编译选项 | 实测退出码 | 实测诊断 |
| --- | --- | --- | --- |
| `NOVA_PROBE_UAF_VIEW`（跨 `nova::String` 析构持悬空 `StringView`） | `-fsanitize=address -fno-sanitize-recover=all` | `1`（实抓阻断） | `ERROR: AddressSanitizer: heap-use-after-free on address 0x13801ec0` |
| `NOVA_PROBE_SAFE_OWNED`（深拷贝至自有 `nova::String`） | `-fsanitize=address -fno-sanitize-recover=all` | `0`（通过） | `SAFE_OWNED_PASS`（0 UAF、0 泄漏） |
| `NOVA_PROBE_UBSAN`（有符号 `int32_t` 溢出） | `-fsanitize=undefined -fno-sanitize-recover=all` | `1`（实抓阻断） | `sanitizer_selfcheck.cpp:57:19: runtime error: signed integer overflow` |

## 逐项覆盖明细与分项哈希（四目标一致）

| 用例 | 覆盖内容 | 检查数 / 记录数 / 泄漏 | FNV-1a64 / SHA-256 |
| --- | --- | --- | --- |
| `CASE-01`<br>`plurals_interpolation_malformed` | ① CLDR 基数/序数边界全矩阵（`en` 基数与 11/12/13/21/22/23/111/负值序数、`zh`/`ja`/`ko`、`ru` 4 类含负值与 `INT64_MIN`、`ar` 全 6 类 0/1/2/3/10/11/99/100/103/111/200/负值/`INT64_MIN`）；② 命名参数乱序、重复引用、冗余参数容忍、`{{}}` 转义、嵌套 `select`+`selectordinal`+`plural` 与 `#` 作用域；③ 数值边界（`INT64_MIN`/`INT64_MAX`/`-0.0`/小数四舍五入/`NaN`/`+Inf`、`>9e15` 防护、浮点作复数选择器）；④ RML/HTML 标记注入转义（含 `select`/`plural` 分支内）；⑤ 4 层合法 vs 5 层超限、4096B/32 节点/8 分支/8 Schema 上限；⑥ 24 类畸形占位符（空/未闭合/孤立 `}`/非法标识/未知类型/`=0`/缺 `other`/重复键/Schema 冲突/运行期缺参偏移与类型失配）+ 5 类非法 UTF-8/内嵌 NUL 防御。 | `4,359` checks<br>`141` records<br>`leaks=0` | `5b23c34677cf2617`<br>`84fd4d06b2cded96dd6e32f3af7059893e11244c5a861deb92dbf6730d9506ca` |
| `CASE-02`<br>`cjk_rtl_bidi_combining_fallback` | ① BCP-47 规范化与 RTL 标记（`zh-Hans-CN`/`zh-Hant-HK`/`ja-JP`/`ko-KR`/`ar-SA`/`ar-EG`/`ar-Arab-SA`/`he-IL`/`fa-IR`/`ur-PK`/`ug-CN`/`vi-VN`/`fr-CA`/`es-419` 及 8 类非法标签拒载）；② 回退图环路（`CyclicDependency`）、超深 >8（`Overflow`）与菱形 DAG 去重；③ 多脚本严格隔离回退（`zh-Hant-HK -> zh-Hant -> en-US` 严禁盲跨至 `zh-Hans`；`ar-EG -> ar-SA -> ar -> en-US` 按来源回退表语种选择阿拉伯 6 类或英文 2 类复数）；④ 真实 UTF-8 混合文本（CJK 简/繁/扩展 B 4 字节 `\U00020000`、假名组合浊点 `か\u3099`、韩文、阿拉伯 Tashkeel 组合元音 + BiDi 隔离符 `U+2066`/`U+2069`、希伯来 Niqqud、越南语多层 NFD 组合变音符 `a\u0302\u0323`、Emoji VS16 `\u2764\uFE0F` 与 ZWJ `👨‍💻`）经 CSV/JSON/Format/`PseudoLocalize`（含小写 `v`→`ṽ` 与 `U+200F`）无损往返；⑤ 原子 Grapheme Cluster 字体回退链校验（12 簇 0 撕裂、覆盖字节 100% 连续合法 UTF-8）；⑥ `ProbeComplexTextCapabilities` 与 `ShapeText` 诚实报告（未认证宿主一律 `UnsupportedPlatform`，绝不靠反转字符串冒充 RTL；认证宿主无损透传）。 | `323` checks<br>`64` records<br>`leaks=0` | `3b5d351d3e0a10fd`<br>`9d871dac32cb3a47945fa1384dda519e24d2ed22ea9e3d208f36e313f19e16d3` |
| `CASE-03`<br>`missing_key_dev_vs_shipping` | ① 诊断模式（默认 `InDevelopmentMode()==true`）：`Format` 输出 `[MISSING:<key>]`、`Get` 返回空视图、`MissingKeyCount` 累计而 `DistinctMissingKeyCount` 去重；② 发布模式（`SetDevelopmentMode(false)`）：不改变 `Generation()`，对含敏感路径与标记注入字符的缺键一律仅输出 `[MISSING]`（0 内部键名泄露），同时保持遥测计数准确；③ 回退链命中键在双模式下均不计入缺键；④ 显式快照与运行时模式双向切换；⑤ 40 个独立缺键打满 32 槽去重表（总计 `49`、去重安全封顶 `32`、0 越界）；⑥ 发布态偏好恢复故障回退（校验和篡改 `checksum`、版本不符 `version`、未知语种 `unknown-locale` 安全回退可用默认语种，有效配置三维度无损恢复）。 | `227` checks<br>`12` records<br>`leaks=0` | `6ce2a27dd298b795`<br>`96ac69481b05d2603506a8e3d5a22c18a7240f4de5e2ba1a8e8296ebe512c317` |
| `CASE-04`<br>`hot_switch_100_rounds_stress` | ① 8 语种（`en-US`/`zh-Hans-CN`/`zh-Hant-HK`/`ja-JP`/`ko-KR`/`ar-SA`/`he-IL`/`ru-RU`）连续 **100 轮**三维度（UI/Voice/Region）热切换（总计 `101` 次成功提交，含 RTL↔LTR 往返）；② 3 个活跃 `ILocaleConsumer` + 3 个常驻订阅 + 每 5 轮动态订退的活跃订阅（验证 `Destroy` 钩子 20 次与旧句柄重复退订拒载）；③ 每 17 轮注入 `PrepareLocale` 失败回滚（5 次原子回滚：旧快照、旧代次、旧绑定与活动 `LocalePointerGate` 按压均不受损），成功切换取消旧按压且旧松开返回 `RejectedCanceled`；④ 订阅回调内尝试重入 `SetActiveLocale` 被 `InvalidState` 精确拦截（101/101）；⑤ 旧未固定快照逐轮释放、固定快照每 10 轮轮换、UI 绑定严格深拷贝至自有 `nova::String`（0 悬空 `StringView`，ASan 全程 0 UAF）；⑥ 另加 100 轮 `StringTable::LoadCsv` 事务化热重载（含每 10 轮重复键失败回滚保旧表，91 代提交）在 ASan 下验证旧堆存储释放后 0 悬空引用、0 泄漏。 | `4,276` checks<br>`1,294` records<br>`leaks=0` | `3722d482aa126fb4`<br>`4db9d8c0b6c67703a8c6f810d9214f920c81f5a4d0b66e49f79b99fdf0ea874c` |

## 零 STL 边界与已知缺口

- **零 STL 与依赖纯度**：`tests/loc_bidi/` 全部 3 份自有 C++20 源码及 `engine/localization/` 全部 11 份自有源码通过 `check_docs.cpp_violations`（0 违规）与 `verify.py` 扫描（0 违规）；Native 归档 `nm -C` 零 STL 容器符号；Native PE 仅导入 `KERNEL32.dll` + `msvcrt.dll`；WASM Release 仅导入 7 个 `env`/`wasi_snapshot_preview1` 函数。
- **已知环境与能力边界**：
  1. 本机 MinGW GCC `15.1.0` 与 MSVC x64 未安装原生 Windows x64 `libasan`/`libubsan`（与全仓 E05 环境记录一致），因此 ASan/UBSan 动态插桩在 Emscripten wasm32 上实跑并通过活体自检，Native x64 通过 `nova::HeapAllocator` 精确块/字节归零校验 0 泄漏；
  2. 复杂脚本整形与真机像素渲染（HarfBuzz / ICU BiDi / GPU 字形图集与 RmlUi 真实排版）仍属未接入宿主能力，本套件已按规范严格验证 `ProbeComplexTextCapabilities` 诚实报告与 `ShapeText` 未认证拒载，以及离线原子 Grapheme Cluster 字体回退链不变量。
