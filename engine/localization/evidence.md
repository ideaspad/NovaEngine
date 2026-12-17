# TASK-005-04 · 本地化与运行时语言切换（LANG-01..03、LOC-01..04）

2026-12-15，DSH。对应 [M4 工作项](../../specs/005-m4/work.md) 第 26–32 行、[本地化规范](../../docs/localization.md)、[ADR-0012](../../docs/adr/0012-stl-boundary.md)。仅写入 `engine/localization/`；未修改根 `CMakeLists.txt`、`engine/foundation/`、`engine/ui/`、`engine/input/`、`engine/save/`、`shells/`、`specs/`、`docs/`、`probes/`、`tests/`。

## 复现与结果

在 GameEngine 根执行，三条命令退出码均为 0。全部构建、日志与中间产物位于仓库外 `C:/AA/.temp/NovaEngine/TASK-005-04/localization-20261215/`。

```powershell
python -B engine/localization/verify.py --output C:/AA/.temp/NovaEngine/TASK-005-04/localization-20261215
python scripts/check_docs.py
python -B -m unittest discover -s scripts -p "test_*.py"
```

环境：Windows x64，MinGW GCC 15.1.0，Emscripten 3.1.41（wasm32，Node 26.8.1，默认 64 KiB 栈），CMake 3.27.0-rc4，Ninja 1.13.1，Python 3.11.0。统一驱动 72/72 项检查通过，`RESULT PASS`。

| 目标 | nova_localization_tests | nova_localization_purity_probe | 链接与导入 |
| --- | --- | --- | --- |
| Windows x64 · MinGW GCC 15.1.0 | 7 组 / 711 项检查 / 0 失败 / 0 堆泄漏 | `NOVA_LOCALIZATION_PURITY ok` | 仅直接链接 `nova_foundation`；两个 exe 仅导入 `KERNEL32.dll` + `msvcrt.dll`；归档无 STL 容器符号；链接图不含其它 nova 模块或图形库 |
| wasm32 · Emscripten 3.1.41 · Node 26.8.1 | 7 组 / 711 项检查 / 0 失败 / 0 堆泄漏 | `NOVA_LOCALIZATION_PURITY ok` | 仅直接链接 `nova_foundation`；wasm 导入仅为 `env` / `wasi_snapshot_preview1` Emscripten 运行时函数 |

两端完整输出经换行归一化后逐字节一致。全部 11 个自有源码（5 公共头 + 4 实现 + 2 测试）通过严格 `-std=c++20 -O2 -Wall -Wextra -Werror -fno-exceptions -fno-rtti` 编译命令核对与零 STL 扫描（仅使用 Foundation 容器/所有权与 C 头文件 `string.h`/`stdio.h`/`stdlib.h`）。5 个公共头分别在 `g++` 与 `em++` 下独立编译通过（5/5 × 2），`-H` 依赖闭包仅含 `engine/localization/` 与 `engine/foundation/`。`python scripts/check_docs.py` 通过（142 份文档、0 违规）；`python -B -m unittest discover -s scripts -p "test_*.py"` 43/43 通过。验证前后源码散列一致。

## 逐项验收

| 编号 | 用例和实测结果 |
| --- | --- |
| LANG-01 | `StringTable` 支持 UTF-8（允许 BOM）CSV 与结构化 JSON。CSV 正确解析带引号逗号、`""` 转义与单元格内换行，记录起始物理行号（`greet` 第 2 行、跨行 `multiline` 第 3 行、`coins` 第 5 行），并解析 `name:type` 参数 schema 与译者注释；重复键 `a` 位于跨行记录之后时返回 `DuplicateKey`，`sourceTag=StringTable.CSV`、`message=duplicate key`、`position=5`（精确源行）；`StringTable::LoadCsv` 事务化失败后已提交表条目、文本与 `generation` 保持不变，成功重载才递增代次并替换内容。JSON 支持 `entries` 数组（对象/数组两种 args schema、`\uXXXX` 与代理对转 UTF-8、`note`）与直接键映射/字符串简写，重复键同样定位精确行号（示例第 5 行）；非法键、缺 `text`、尾逗号、未知参数类型、未闭合字符串/转义均返回结构化错误。 |
| LANG-02 | `CompiledMessage` 编译命名参数 `{player}`、`{count, number}`、`{{`/`}}` 转义、`plural`、`selectordinal`、`select`、嵌套分支与 `#` 数值替换；字符串参数默认做 RML/HTML 标记转义（`<b>&"'` → `&lt;b&gt;&amp;&quot;&#39;`）。CLDR 复数规则覆盖 `en`（基数 `one/other`、序数 `one/two/few/other`，含 11/21/22/23 边界）、`zh`（仅 `other`）、`ru`（`one/few/many`，1/2/5/11/21 边界）、`ar`（`zero/one/two/few/many/other`，0/1/2/3/11/99/100 边界）；缺参数返回 `InvalidArgument / MessageFormat / missing required argument` 且 `position=3`（占位符 `{` 字节偏移）；未闭合、空占位符、未知类型、未知复数类别、重复分支键、缺强制 `other` 分支、未声明参数、schema 类型不符与运行期选择器类型不符均返回精确 code/message/position。 |
| LANG-03 | `ParseLocaleId` 规范解析并规范化 `language[-Script][-REGION]`：`zh-hans-cn → zh-Hans-CN`、`zh-Hant-HK`、`en-US`、`es-419`（数字地区）、`ar-SA` 与 `he` 的 `isRtl=true`；拒绝空串、单字符语言、非法地区长度、错误子标签顺序（`en-US-Latn`）、空子标签、下划线、非 ASCII 标点、过多子标签等 13 类反例。`LocaleFallbackGraph` 按声明顺序解析确定性链并去重：`zh-Hant-HK → zh-Hant → zh-Hans → en-US` 与多边 `fr-CA → fr-FR → fr → en-US`；自环/三元环返回 `CyclicDependency`，超深链（>8 边）返回 `Overflow`，未知节点/重复节点/重复边/构建后修改分别拒绝。服务器逐键回退实测：`zh-Hant-HK` 下取到 `zh-Hant` 的 `ui.title`、`zh-Hans` 的 `shared` 与 `en-US` 的 `only.en` 和 `coins`（复数按来源回退语言 `en` 选 `1 coin`/`2 coins`）；缺失键开发模式返回 `[MISSING:no.such.key]` 并去重计数，Shipping 模式仅返回 `[MISSING]`。 |
| LOC-01 | `LocaleSnapshot` 含 `uiLocale`/`voiceLocale`/`regionLocale`、单调 `generation` 与已解析 UI 回退链，由 `Shared` 持有。`SetActiveLocales` 先校验图与表可用性，再创建候选快照并在提交前调用全部 `ILocaleConsumer::PrepareLocale`；两名消费者实测切换后文本、`appliedGeneration` 与 `layoutGeneration` 均等于快照同一代次（1→2→3），订阅回调收到 old/new 代次。注入第二个消费者 `PrepareLocale` 失败时，第一个消费者收到 `RollbackLocale(previous)`，服务器 `generation`、活动 locale、可见文本与两消费者代次保持旧值，`RollbackCount=1`、订阅不触发、`SwitchCount` 不增加；修复绑定后重试成功提交新代次。三名消费者分别提交后，`SetActiveLocales("zh-Hans","en-US","ar-SA")` 验证三维度独立且同属 generation 4；`Unsubscribe` 后不再通知、重复退订被拒绝。 |
| LOC-02 | `LocalePointerGate` 与服务器交互代次联动：在 `button.play` 按下捕获后切换语言，活动按压立即取消（`Cancellations=1`），以旧指针在旧坐标/新按钮 `button.quit` 上松开（无论传新代次还是旧代次）均返回 `RejectedCanceled`，不产生点击；同代次新按下/抬起返回 `Clicked` 且 `LastClickedButton=button.quit`。独立布局旋转 `NotifyLayoutRotation` 递增 `LayoutRevision`/交互代次并同样取消捕获，旧按压松开不触发点击，旋转后新点击成功。失败回滚的语言切换不使按键失效（捕获仍活动并可正常抬起），成功切换后才取消。 |
| LOC-03 | `PseudoLocalize` 输出 `[!! … !!]` 边界、ASCII 字母重音变体（多字节 UTF-8）、保留 `{...}` 占位符原文；12 码点输入（"Hello player"）内部扩为 16 码点（33.3%，处于 30%–50% 区间），20 码点输入精确扩为 27 码点（+35%）；可关闭括号、`pseudoRtl` 仅附加 U+200F 标记并在报告中单列。`DetectTextOverflow` 对 3 个边界/测量对检出唯一越界项（index=1、overflowX=60、overflowY=5），源文本在 220 px 按钮内不溢出而伪本地化文本越界（`overflowCount=1`）。`ProbeComplexTextCapabilities(nullptr)` 与不可用宿主均返回 `CapabilityStatus::Unavailable`（shaping/bidi）、`rtlMirroring=Unsupported`、`certified=false`；仅声明整形但无 BiDi 的宿主返回 shaping=Supported、bidi=Unavailable、`certified=false`；`ShapeText` 在未认证配置下返回 `UnsupportedPlatform`，不声称支持复杂排版或仅靠反转冒充 RTL。 |
| LOC-04 | `SaveLocalePreferences` 输出带版本与校验和的规范文本 `nova.locale.prefs.v1`（`ui/voice/region` 规范标签 + FNV-1a64 16 位十六进制 checksum）。在全新服务器上恢复有效偏好：`restored=true fallbackUsed=false reason=none`，恢复 `ui=zh-Hans`、`voice=en-US`、`region=zh-Hans`，首个发布 generation=1 且格式化输出为中文。篡改载荷一字节返回 `reason=checksum` 并回退到可用 `en-US` 输出英文；截断/空串/垃圾返回 `reason=malformed`；版本改为 v2 返回 `reason=version`；合法校验和但图中不存在的 `xx-YY` 返回 `reason=unknown-locale`；所有失败路径均无崩溃并停在可用语言，无效标签序列化被拒绝。 |

## 接口适配与边界

- **保持 Foundation 唯一依赖**：为满足“仅链接 `nova_foundation`”，`LocKey` 定义为 `StringView` 稳定键别名（而非 Kernel StringName），`LocArg` 为 `StringView + Int64/Float64` 的本地类型化参数（不依赖 Reflection Variant），`CapabilityStatus` 在 `nova::i18n` 中定义与 RHI 同语义枚举（Supported/Unsupported/Unavailable）。宿主能力通过 `IComplexTextHost` 适配口查询；默认无 HarfBuzz/BiDi 时严格报告 `Unavailable`。UI/布局与输入捕获通过 `ILocaleConsumer`（Prepare/Commit/Rollback）与 `LocalePointerGate` 适配口解耦，未链接 `engine/ui/`、`engine/input/` 或 `engine/save/`。
- **容量与所有权**：`StringTable` 条目存储通过 Foundation `Unique` 堆分配，避免 wasm 默认 64 KiB 栈溢出；表最多 128 条、键 ≤96 B、文本 ≤1024 B、每条 8 参数；`CompiledMessage` 最多 32 节点 / 16 分支 / 4 层嵌套；回退图 32 节点 / 每节点 8 边 / 最大 8 边深度；服务器 16 表 / 8 消费者 / 16 订阅；超限返回 `OutOfCapacity`/`Overflow` 结构化错误。
- **伪本地化与排版**：扩展率按 Unicode 码点计算并四舍五入到目标 35%（示例 20→27）；`pseudoRtl` 只附加方向标记用于伪 RTL 质检，不替代真实 BiDi/整形；溢出检测为边界与宿主/布局测量值比较器，不包含完整排版引擎。`ShapeText` 在未认证能力下拒绝，不伪造整形结果。
- **持久化边界**：偏好序列化/反序列化与启动回退在 `LocalizationServer` 内完成，未直接写磁盘或接入 `engine/save/`（由并行任务负责），调用方可将返回字符串交给存档系统；FNV-1a64 用于损坏检测，不提供防篡改签名。
- **未覆盖项**：PO 导入、`SetActiveLocaleAsync` 异步加载取消、GPU 字体/字形图集与 RmlUi/daScript 真实绑定、真实磁盘持久化、真实复杂脚本整形（HarfBuzz/ICU BiDi）与阿拉伯/印地语像素渲染。根 `CMakeLists.txt` 按隔离要求未修改，集成接线由集成负责人完成；未运行 clang-format/clang-tidy。

## 产物

`C:/AA/.temp/NovaEngine/TASK-005-04/localization-20261215/`：`verify_stdout.txt`、`verification_summary.json`、`logs/`（构建/运行/头探测/文档/单测逐条日志）、`outputs/`（两端原始输出与导入清单）、`native/`、`wasm/`、`header_probes/`、`sources_before.json`。
