# 国际化与多语言本地化规范（Localization / i18n）

> [方案评审稿](./design-review.md) · **所属总纲**：[architecture.md](./architecture.md) · **UI 集成**：[ui.md](./ui.md) · **跨端字体**：[platform.md](./platform.md) · **资产系统**：[asset.md](./asset.md)<br>
> **核心原则**：引擎内部全链路强制 **UTF-8**；业务脚本与 `.rml` 模板严禁写死展示文案，全部通过稳定 `LocKey` 查询；游戏逻辑与存档严格与当前显示语言无关；支持运行时**原子零重启热切换语言**。

---

## 1. 职责边界与核心原则

1. **职责分层**：
   - `engine/localization/`（`LocalizationServer`）负责语言选择、Fallback 图解析、消息格式化、资产变体解析与热切换事务通知；
   - 文本分段（Unicode segmentation）、双向排版（BiDi）、整形（Shaping）与字形光栅化由文本/字体层与 UI Backend（[ui.md](./ui.md) / [platform.md](./platform.md)）负责，不与文案业务耦合。
2. **核心不变量**：
   - **稳定 Key**　同代文案润色或翻译修改不得改变 `LocKey` 或破坏引用。禁止用可翻译源文作持久主键。
   - 支持独立配置 **UI 语言（UI Locale）** 与 **区域格式（Region，日期、货币和度量单位）**。
   - **逻辑语言无关**：玩法数值的解析与序列化一律采用 locale-independent 规则（如 `.` 小数点），i18n 仅作用于展示层；切换语言不得重启或重建 `SceneWorld`。

---

## 2. 本地化资产模型与接口契约（`engine/localization/`）

### 2.1 四类核心对象

| 对象 | 核心内容与生命周期约束 |
| :--- | :--- |
| **`StringTable`** | `tableGUID`、`namespace`、`schema`、`keyId -> 源文/译文`、参数 schema、译者注释（translator note）与截图上下文 |
| **`LocalePack`** | 规范化 BCP-47 `LocaleId`、显式 Fallback 配置、编译后消息字节码、字体/贴图变体索引、锁定版本的 **CLDR 数据版本** |
| **`LocalizedString`** | `tableGUID + keyId + typed arguments`；**禁止跨 `generation` 缓存最终渲染字符串** |
| **`LocaleSnapshot`** | 不可变快照（`LocaleId`、`generation`、已装载 `LocalePack` 集合、已解析 Fallback 链）；供渲染/UI 线程无锁读取，通过 `generation` 自动失效格式化与排版缓存 |

按 [ADR-0030](adr/0030-pre-release-iteration.md)，键结构、参数契约或消息字节码换代时，同步更新调用点和绑定，从源表全量生成各语言包及动态键清单。加载时拒绝异代包。同代语言切换仍按下文原子发布，失败保留当前语言和布局。

### 2.2 核心接口契约

[服务接口](../engine/localization/localization_server.hpp)与[字符串表](../engine/localization/string_table.hpp)给出可调用签名。§2.1 的完整资产模型、§3 的离线格式和 §5.1 的异步流程是目标。当前接入按 §5 的实施决定执行。

| 当前入口 | 已有行为和限制 |
| --- | --- |
| `ParseLocaleId`、`BuildFallbackGraph` | [语言标识](../engine/localization/locale_id.hpp)接受 `language[-Script][-REGION]` 子集。图最多 32 个节点，每节点 8 条出边，路径深度上限 8。 |
| `LoadStringTable` | 接收语言标签、表内容和格式。直接解析 CSV 或 JSON，每种语言只接受一张表，同标签重复载入返回 `AlreadyExists`。PO 需经离线转换。 |
| `Get`、`Format` | 键为 `LocKey`（`StringView`）。同批读取显式传同一快照。快照保存语言和回退链，实际文本来自服务持有的表。 |
| `SetActiveLocale`、`SetActiveLocales` | 当前同步执行。通过 `AttachConsumer` 注册参与准备、提交和回滚的消费者。订阅回调在提交后收到通知，不承担可失败的 UI 操作。 |

> **作用域与线程规则**：`LocaleScope` 默认为应用级，并可按本地分屏扩展到 per-World/per-View（取决于 UI Backend 实际支持）；**禁止后台 Worker 直接修改全局 Locale**。

---

## 3. 导入、离线编译与消息格式化

### 3.1 多格式导入与 Cooker 强校验
- **支持源格式**：`CSV`（UTF-8、规范处理引号与单元格内换行）、`JSON`（结构化参数定义）、`PO`（`msgctxt` / `msgid` / `msgstr` / `plural`），由导入器统一转为内部中间表示（IR）。
- **PO 复数表达式安全边界**：PO 头中的 `Plural-Forms` 必须转换为引擎内置白名单规则或严格隔离解析，**禁止把任意表达式当脚本 `eval` 执行**。
- **离线 Cooker 门禁**：允许源文件含 UTF-8 BOM，但 Cooker 一律输出规范无 BOM UTF-8 与紧凑消息字节码；以下错误在构建期直接失败：
  - 重复 Key 或哈希冲突（Key 采用稳定 ID 或经冲突检测的哈希）；
  - 非法 UTF-8 / 孤立代理码点；
  - 复数/选择语句缺失强制 `other` 分支；
  - 译文引用了 schema 未声明的参数、参数类型不匹配或花括号/语法未闭合。

### 3.2 ICU MessageFormat 兼容子集与 CLDR 复数规则
离线编译目标为运行时只执行经校验的消息 AST / 字节码，支持命名参数、数字/日期/时间、基数/序数复数（`plural` / `selectordinal`）、`select` 与受限深度嵌套消息。超出子集的语法在构建期明确拒绝。当前 [Format](../engine/localization/localization_server.cpp) 仍逐次调用 [CompiledMessage::Compile](../engine/localization/message_format.cpp)，已支持的规则以该实现和对应测试为准。

```json
{
  "inventory.coins": {
    "args": { "count": "number" },
    "en": "{count, plural, one {# coin} other {# coins}}",
    "ru": "{count, plural, one {# монета} few {# монеты} many {# монет} other {# монеты}}",
    "zh-Hans": "{count, number} 枚金币"
  }
}
```

- **完整 CLDR 复数类别**：必须按 CLDR 语言规则支持 `zero / one / two / few / many / other`（如中文仅 `other`，英语 `one/other`，俄语 4 类，阿拉伯语 6 类），严禁把所有语言简化为“单数/复数”。
- **日期、时区与货币安全**：格式化时间与货币必须显式传入 `timezone` 与 `currencyCode`；**严禁使用无精度保证的浮点数承载真实交易金额**（应使用定点数或最小货币单位整数如分/美分）。
- **防标记注入（Markup / RML Injection）**：所有运行时格式化参数默认做纯文本转义，`RmlUi` 侧优先使用纯文本绑定而非 raw markup 拼接；富文本仅允许预定义安全标签白名单（如强调色、图标占位）与结构化校验，确保玩家昵称、聊天内容等外部输入**绝不能注入 RML 标签或脚本**。Wave 4（`94cc66d`）与 Wave 5（`db0171e`）已在 [ui_dom.hpp](../engine/ui/ui_dom.hpp) / [rmlui_data_model.cpp](../engine/ui/rmlui_data_model.cpp) 及 [runtime_app_ui_assets.cpp](../engine/runtime_2d/runtime_app_ui_assets.cpp) / [runtime_ui_transaction.cpp](../engine/runtime_2d/runtime_ui_transaction.cpp) 落地零 STL 安全内联富文本净化器（`ParseSafeRichText` / `RenderRichTextToSafeRml`）、虚拟化聊天日志与 Runtime2D / `"__nova_ui"` 事务命令桥（`richtext.set`、`chat.*`，回归见 [test_runtime_ui_components.cpp](../engine/runtime_2d/tests/test_runtime_ui_components.cpp)）。

---

## 4. Locale 选择与显式 Fallback 图

1. **默认优先级**：`用户手动设置 > 平台首选语言列表匹配 > 项目默认语言`。
2. **显式无环 Fallback 图**：
   - 使用固定版本 locale matching 数据处理 `language + script + region`（例如 `zh-Hant-HK -> zh-Hant -> 项目默认`），**禁止盲目跨书写体系回退**（如简体未命中时不自动糊弄成完全不同地区的繁体或异语种，除非项目在 Fallback 图中显式声明）；
   - 构建期验证 Fallback 图**严格无环**且限制最大深度。
3. **逐 Key 缺失处理**：
   - 单条 Key 缺失时沿显式图独立回退。当前 `Get` 未命中返回空视图，`Format` 记录缺键并按开发模式返回 `[MISSING:key]` 或 `[MISSING]`。验收时按实际条目是否存在区分缺译和合法空文案。必需项缺失时拒绝候选，只有可选项允许使用占位。交付包不得向玩家暴露内部键名。

---

## 5. 零重启热切换事务与 `RmlUi` / `daScript` 协同

### 13 实施决定

**现有路径**　[Runtime2D](../engine/runtime_2d/runtime_app.cpp) 的 `SetLocale` 和 HUD 语言按钮都调用 `SetActiveLocale`。`RuntimeLocaleConsumer` 先构造候选 `HudText`，检查七个字段的 UTF-8 容量，再通过 `BindHudText` 写入当前数据模型并更新布局。提交时替换缓存，失败时用旧缓存恢复，恢复失败另记错误。常规分数、焦点刷新也先暂存后写入。这里仍会在准备阶段修改活动 UI，尚未把全部窗口、图集与命中测试隔离到候选版本。

**语言、字体、布局、窗口代次提交表**　按 [DATA-01 → DATA-02](../specs/009-industrial/work.md) 顺序实施。第 1 至 4 步都可失败，只有最后一步允许对外发布。每次切换关联请求序号、世界身份、语言及表版本、字体版本、表面版本和各窗口文档代次。不同计数器按本次提交记录关联，不要求它们的数值相等。

| 顺序与入口 | 实施要求 | 拒绝与恢复 |
| --- | --- | --- |
| 1. [StringTable::Find](../engine/localization/string_table.cpp) 与 [Get / Format](../engine/localization/localization_server.cpp) | 保留项目稳定键的完整 UTF-8 字节。载入时建键到条目下标的只读索引，哈希命中后比较原键。按候选快照逐键查找，沿用 Runtime2D 显式的 `zh-Hant → zh-Hans → en-US`。格式化使用命中表的语言和命名参数。 | 重复键、回退环、越界、缺少必需键或参数错误均返回具体键与来源。禁止用译文、哈希值或数组下标替代持久身份。 |
| 2. [字体桥](../engine/ui/web_canvas_glyph.cpp) 与 [DynamicGlyphAtlas](../engine/ui/glyph_atlas.hpp) | 按 §6 选择实际字体，度量与栅格化共用字体、字号和缩放。准备必需字形，记录页号和 `pageGeneration`，核对上传结果。保留旧布局引用的页，直到读者和 GPU 在途提交都释放。 | 必需字形只能取得占位、图集无可回收页或上传失败时释放候选引用，保留旧页。可选字形占位另计。宿主 Canvas 成功出图不能证明复杂文字整形正确。 |
| 3. [RuntimeLocaleConsumer](../engine/runtime_2d/runtime_app.cpp) 与 [UiWindowStack](../engine/ui/window_stack/ui_window_stack.cpp) | 枚举独立 HUD 和栈内依赖译文的窗口。用 `BeginLocaleRefresh` 准备窗口文档，隔离 HUD 数据模型和布局，逐项验证绑定、焦点、滚动、裁剪与命中盒。先核对最后一个字段，再检查窗口是否关闭、表面是否改变。 | 本消费者失败时自行撤销，调用 `RollbackLocaleRefresh` 丢弃待发布窗口。已准备的其他消费者由服务逆序撤销。恢复失败保留原错和恢复错误，阻止混合版本参与绘制与输入。 |
| 4. [PublishSnapshot](../engine/localization/localization_server.cpp) 提交前 | 在 UI 安全点重新检查请求序号、上下文、窗口和图集页代次，冻结本次参与对象，禁止中途重入或分派输入。将 `CommitLocaleRefresh` 可能失败的上下文、待提交状态检查前移并保持有效至交换完成。 | 现有 `CommitLocale` 无错误返回，而 `CommitLocaleRefresh` 可能失败。若无法保证交换阶段无失败，须在服务更换当前快照前拒绝本次操作，禁止在通知回调里补做窗口提交。 |
| 5. 同一 UI 安全点发布 | 同时切换语言快照、HUD、窗口文档、布局和命中数据，更新运行时语言标识，恢复兼容焦点与滚动位置。取消失效的按压和捕获，确保订阅者、绘制与下一次输入只观察到同一版。 | 淘汰过期回调、旧按压的抬起和失效窗口事件。释放旧资源前核对读者及提交令牌。保持玩法状态，下一次有效点击只派发一次。 |

**缓存与成本**　当前 `StringTable::Find` 对每张表线性扫描，常规 HUD 刷新仍格式化关卡与分数并写入七个字段。先按表版本和稳定键复用已编译消息，再按语言代次、表版本、区域、键和有类型的参数值复用格式化结果。仅更新变化字段，每次提交集中重排。字体或缩放变化使相关度量和布局失效，字形页换代时重建引用该页的几何。缓存按现有内存预算限额，淘汰后须得到相同文本。按 §8 分开测冷查、热查、切换与失败恢复，记录查表次数、编译次数、重排次数、分配字节、双版本并存峰值和回收后驻留。稳定输入下重复编译和无变化字段写入的目标均为零。

### 5.1 原子热切换事务流程

下图说明异步扩展目标，当前同步入口依照上表准备和提交。图中 `SetActiveLocaleAsync` 为流程示意。
```text
SetActiveLocaleAsync(target, seq++)
   │ 1. 解析 BCP-47 与 Fallback 图，确定所需 LocalePack / 必要字体
   │ 2. 异步加载与校验（若收到更新 seq 请求，立即取消旧请求，防止 A→B→A 乱序覆盖！）
   │ 3. 后台构建完整不可变 LocaleSnapshot（失败则保留旧快照并返回错误）
   ▼
[UI / Main Thread Safe Barrier]
   │ 4. 在隔离候选布局中完成关键字体度量、变体解析和重排，验证焦点与必需绑定
   │ 5. 复查 seq、WorldKey、脚本与表面版本，取消会失效的捕获，再原子发布 LocaleSnapshot 和布局，递增 generation
   │ 6. 广播 LocaleChanged(oldSnap, newSnap, generation)，通知失败单独报告
   ▼
[GPU Fence / Reader 全部释放后]
   │ 7. 延迟回收旧 LocalePack 与闲置字形页
```

- **绝不允许半新半旧**：翻译表、参数与必要字体全部准备就绪后，才能在 UI 安全边界整体发布；若切换中途失败或加载取消，继续稳定使用旧语言。
- **视图生命周期**　`Get()` 返回的视图借用表内存。保留快照不会延长表的生命周期。跨帧缓存须持有键或值的副本，不能保存借用的 `StringView`。
- **内存峰值** 新旧语言包短暂并存时记录高水位。低内存平台先准备 UI 文本、核心字体和必需贴图，可选贴图按需加载。

### 5.2 `RmlUi` 与 `daScript` 协同
- **`RmlUi` 绑定**：通过 `DataModel`（或注册 `tr(key, args)` 转换器 / 自定义 `data-loc="hud.score_title"` 属性处理器）保存 `LocKey + args`，按候选 `generation` 集中标脏并完成一次 Flexbox 重排，通知阶段避免重复重排（防止德语/俄语文本变长撑爆按钮）。
- **状态保留**：语言切换时保留输入框已输入文字、焦点与滚动位置（布局不再兼容时做安全夹紧），用户输入内容本身不参与自动翻译。
- **图像与字幕变体** 标题图和字幕按 `AssetGUID` 解析变体，不同语种可以独立配置字幕时间轴。
- **`daScript` 绑定**：脚本侧提供类型安全封装 `tr(key, args)` 与语言变更事件，AOT 构建期间保留动态 Key manifest 中的引用，防止 LTO/裁剪误删。

---

## 6. 字体回退、复杂文本与 RTL 排版

1. **有序字体回退链**：
   - `LocalePack` 声明有序字体回退：`项目指定字体 -> 当前 Script 字体 -> 通用符号/Emoji -> Missing Glyph`（如 `["GameMain", "CJK_Fallback", "Latin_Fallback", "Symbol"]`）；
   - **Web** 默认使用宿主 Canvas 2D，桌面与移动浏览器分别记录系统字体覆盖和缺字；**Windows、Android、iOS** 原生目标按 [ADR-0024](adr/0024-four-platform-delivery.md) 独立验证各自平台字体后端与缺字回退。各宿主已接入的接口与未测项见 §6.1。
   - 语言切换后若字形图集页接近饱和，按 [ui.md](./ui.md) 策略按页代次回收闲置字形，保留常用 UI 字形并受内存预算约束。
2. **Grapheme Cluster 选字与复杂脚本红线**：
   - 必须按 **Unicode Grapheme Cluster / Shaping Run** 选择回退字体，**严禁逐 UTF-8 字节或拆开组合变音符号（combining marks）分别选字**；
   - CJK 需关注地区异体字形差异；拉丁、标点、阿拉伯、希伯来、印地语（Devanagari）、泰语与 Emoji/Variation Selectors 需独立测试；
   - 复杂脚本与 RTL 依赖 `HarfBuzz + 合规 BiDi 实现` 并在所用 `RmlUi` Backend 上实际验证；**尚未验证的语种必须明确标记为“未认证（Uncertified）”，严禁仅靠反转字符串假装支持 RTL**。
3. **RTL 布局规则**：
   - 依据 `LocaleId::isRtl` 驱动逻辑方向（`start / end` 替代写死 `left / right`）；
   - 仅对控件镜像白名单（返回箭头、进度条方向等）做水平翻转，播放/快进等语义图标不镜像；混合阿拉伯文中的数字与拉丁片段须正确使用 BiDi isolate。
4. **字体许可门禁**：字体子集化（subsetting）与打包嵌入权限须纳入 [packaging.md](./packaging.md) 构建门禁审计。

### 6.1 当前接口与证据边界

[本地化服务](../engine/localization/localization_server.hpp)只依赖 Foundation。`IComplexTextHost` 提供能力声明和后端名，`ComplexTextCapabilities::certified` 保持为假。[ShapeText](../engine/localization/localization_server.cpp) 在分配器无效时返回 `InvalidState`，其余宿主未接入前返回 `UnsupportedPlatform`。[拒绝用例](../tests/loc_bidi/test_loc_bidi_main.cpp)覆盖伪造的完整能力声明。

Wave 1 在 [复杂文本契约](../engine/localization/complex_text.hpp)（实现 [complex_text.cpp](../engine/localization/complex_text.cpp)）落地了纯 Foundation 的 C13 段落排版契约与 Unicode 辅助：`GraphemeClusterIterator` / `GraphemeClusterSpan`、`VisualRun`、`ParagraphLine`、`CaretPosition`、`SelectionRange` / `SelectionRect`、`LineBreakOpportunity`、`ParagraphLayoutOptions` 与 `ParagraphLayoutResult`（其 `certified` 字段默认并严格保持 **`false`**）。对应单元与回归用例见 [complex_text_cases.hpp](../engine/localization/tests/complex_text_cases.hpp) 与 [loc_bidi](../tests/loc_bidi/test_loc_bidi_main.cpp)。该契约用于统一跨端段落查询、字素簇导航与选区语义，**不代表已通过完整 HarfBuzz/BiDi 认证**。

实际显示走 [RmlUi 字体桥](../engine/ui/rmlui_font_bridge.cpp) 和 [动态图集](../engine/ui/glyph_atlas.cpp)。普通拉丁文和常用 CJK 可复用单字缓存。组合、连写、方向控制和其他需整形的文本按 RmlUi 传入的片段处理，换行处重新选择方向。显式方向由 RmlUi 提供，自动方向采用启发式判断。图集支持 `R8Unorm` 覆盖率页及彩色 Emoji `RGBA8` 页，保留度量与覆盖率。运行段最多 4096 个 UTF-8 字节，Windows 同时限制为 1024 个 UTF-16 单元。单段墨迹必须适合一页，超界或无空间时保留旧缓存并记录占位。

| 宿主 | 已接入的显示路径 | 本轮证据和局限 |
| --- | --- | --- |
| Windows | [DirectWrite 正式桥](../engine/ui/internal/win32_glyph.hpp) / [win32_glyph.cpp](../engine/ui/win32_glyph.cpp) 导出段落、运行段、簇映射、点击命中与彩色字形报告，并经 Wave 2（`e4a8e35`）接入 [RmlUi 字体/UI 桥](../engine/ui/rmlui_font_bridge.cpp) / [rmlui_bridge.cpp](../engine/ui/rmlui_bridge.cpp)（段落/光标/命中/选区查询与 [RGBA8 彩色字形图集页](../engine/ui/glyph_atlas.hpp)） | [dwrite_bridge_tests.cpp](../tests/font_runs/dwrite_bridge_tests.cpp)、[ui_host.cpp](../tests/font_runs/ui_host.cpp) 与 [独立探针](../tests/font_runs/dwrite_layout.cpp) 共同核对 [clusterMap](https://learn.microsoft.com/en-us/windows/win32/api/dwrite/ns-dwrite-dwrite_glyph_run_description)、双向层级、[点击结果](https://learn.microsoft.com/en-us/windows/win32/api/dwrite/nf-dwrite-idwritetextlayout-hittestpoint)、彩色 Emoji 与缓冲区不足重试。仅覆盖所测 Windows 宿主样本，仍为未认证状态（`certified = false`）。 |
| Web | [Canvas 2D](../engine/ui/web_canvas_glyph.cpp) 与 [RmlUi 字体/UI 桥](../engine/ui/rmlui_font_bridge.cpp) 对同一字体、方向和片段调用度量与绘制，并经 [ui_system.hpp](../engine/ui/ui_system.hpp) 接入 C15 字素簇编辑、段落布局查询与 Web Canvas 回退 | 桌面 Chrome 软件 Canvas 已测。所测 Chrome 159 默认配置的 TextMetrics 未暴露 `getIndexFromOffset`、`getTextClusters` 或 `getSelectionRects`。遇到疑似缺字符号时，将该字符换成未分配码位并比较整段度量和覆盖率。该判定可能误报或漏报，不能给出实际字体文件与字形编号。移动浏览器与全语种整形认证待测。 |
| Android | Wave 2（`2d318e9`）扩展 [StaticLayout](../templates/android/GameActivity.java.tmpl) 与 [android_font.hpp](../shells/android/game/android_font.hpp) / [android_font.cpp](../shells/android/game/android_font.cpp) JNI 桥接，支持按 `Layout` 回传段落行、字素簇、BiDi 运行段、光标与选区几何，同时保留度量与位图栅格化路径；Wave 5（`4ea8649`）在 [startup_diagnostics.hpp](../shells/android/game/startup_diagnostics.hpp) 与 [game_bridge.cpp](../shells/android/game/game_bridge.cpp) 对齐宿主清单解析与主题挂载 | 主机侧 Mock JNI、布局与清单解析逻辑已由 [test_android_text_bridge.py](../tests/android/test_android_text_bridge.py)、[test_android_text_bridge_jni.cpp](../tests/android/test_android_text_bridge_jni.cpp)、[test_android_text_layout.cpp](../tests/android/test_android_text_layout.cpp) 与 [test_android_host_manifest.cpp](../tests/android/test_android_host_manifest.cpp) 覆盖；**Android NDK 实编与物理 Android 真机上的混排、选区、缺字、清单加载及输入法联动仍未验证**，保持 `certified = false`。 |
| iOS | [Core Text 排版契约](../shells/ios/core_text_layout.hpp) 与 [core_text.mm](../shells/ios/core_text.mm) 通过段落样式设置基础方向，使用 CTLine/CTRun 导出运行段、字素簇、行度量、光标与选区（`CoreTextLayoutRequest`、`CoreTextRunInfo`、`CoreTextClusterInfo`、`CoreTextCaretResult`、`CoreTextSelectionRect`） | 主机侧契约逻辑由 [core_text_layout_test.cpp](../shells/ios/tests/core_text_layout_test.cpp) 覆盖；受限于缺少 macOS / Xcode 27+ 环境，Apple 实机编译与真机排版仍待外部验证。 |

[C13 字体测试](../tests/font_runs/CMakeLists.txt)在 Windows 运行 `font_runs` 及新增的 DirectWrite 桥接测试（[dwrite_bridge_tests.cpp](../tests/font_runs/dwrite_bridge_tests.cpp)）。设置 `NOVA_FONT_RUNS_UI=ON` 并提供锁定的 RmlUi 源码后，[UI 测试](../tests/font_runs/ui_host.cpp)覆盖 Windows 和 Web 的首帧、损坏 UTF-8、未分配码位、非字符、旧布局重用和修正后重试。Web 用 [browser.py](../tests/font_runs/browser.py) 的 `--ui` 参数加载构建出的 `font_runs_ui.js`。另用 `--capabilities` 记录浏览器 TextMetrics 方法的实际返回或缺失，字素分段结果不替代字形映射。此测试使用真实字体后端和 NullDevice，交付画面仍需通过 §8.2 核对。窗口栈对显式必需命中目标的可见文字检查占位，独立的装饰文字允许降级，见 [WSTACK-12](../tests/ui_window_stack/c16_suites.hpp)。

### 6.2 复杂文字上线条件

复杂文字和 RTL 的语言认证仍为 **未认证**。发布前按语言、宿主和字体版本分别核对以下项目。

1. 记录实际使用的 HarfBuzz、BiDi 实现、Unicode 数据和字体来源，完成许可与大小检查。新增核心依赖先走 RFC 和 ADR，维持 [UI 字体桥](./ui.md) 的无 FreeType 约束和本地化模块依赖方向。
2. 在相同版本的 Unicode 数据上核对 [UAX #9](https://www.unicode.org/reports/tr9/) 的 `BidiTest.txt`、`BidiCharacterTest.txt` 与 [UAX #29](https://www.unicode.org/reports/tr29/) 的 `GraphemeBreakTest.txt`。逐例保留差异和跳过项。排版簇、扩展字素簇和 UTF-16 单元有不同边界，需显式关联原始 UTF-8 字节区间、字体与视觉位置。
3. 在目标制品上复核段落换行、方向隔离、数字、地区异体字、必需字形回退、光标命中、选择与输入法。字体变化或页面换代后丢弃旧映射。缺字、超界或上传失败时保留原视图，重试通过后再提交新语言、命中区与焦点。

---

## 7. 工具链、伪本地化（`AI Probe`）与离线兜底

1. **翻译工作流与工具**：
   - CLI 支持字符串表搜索、上下文/截图附注、未翻译率统计、参数校验、多语言实时预览与文本溢出检查；
   - 导出 Translator Pack（CSV/PO/JSON），回导按稳定 Key 合并并保留冲突标记供人工确认；
   - CI 静态抽取脚本/场景/`.rml` 模板中显式标记的 Key（动态拼接 Key 需在 manifest 显式声明），同时扫描模板硬编码文案；绝不自动翻译用户生成内容（UGC）。
   - **Wave 6 / Wave 7 工具链实装（`3920ca0` 及 QA 预检门禁）**：[locale_graph.py](../tools/project_builder/nova_builder/locale_graph.py) 已实现 CSV 规范读写（`parse_locale_csv` / `serialize_locale_csv`）、ICU MessageFormat 子集 `{placeholder}` 解析与对等审计（`parse_message_placeholders` / `audit_locale_tables`）、`.rml`（`data-loc`、`tr()`）与 `.das`（`tr()`）静态键引用扫描（`scan_project_locale_references`），以及带 SHA-256 内容摘要与源/译文漂移冲突检测的 JSON Translator Pack 导出/回导（`export_translator_pack_json` / `import_translator_pack_json`，覆盖 [test_locale_graph.py](../tools/project_builder/test_locale_graph.py)）；[nova_build.py check](../tools/project_builder/nova_builder/pipeline.py) 与 [nova_qa.py preflight](../tools/qa_cli/qa_core/pipeline.py)（`localeAudit`，[test_qa_cli.py](../tools/qa_cli/test_qa_cli.py)）已接通 `{placeholder}` 失配/语法畸形硬失败门禁，同时清晰上报缺键、空译文与未定义键引用覆盖率告警（仍保持复杂文本 `certified = false`）。
2. **伪本地化（Pseudo-Localization）自动化质检 `[配合 AI Probe]`**：
   - 内置虚拟语言 `pseudo`：自动将文案拉长 30%–50%（默认 35%）、添加重音变体字符与方括号边界（如 `"[Şćőŕé: 30 ~~~]"`），并可选开启伪 RTL 模式；Wave 6（`3920ca0`）已在 [locale_graph.py](../tools/project_builder/nova_builder/locale_graph.py) 落地确定性伪本地化生成器 `generate_pseudo_locale_text` 与 `generate_pseudo_locale_csv`（保留 `{placeholder}` 原样、默认 35% 扩长并支持 BiDi 隔离伪 RTL）；
   - 配合 [ai-probe.md](./ai-probe.md) `InspectSceneJson()` 自动遍历所有 UI 界面，批量检测文本溢出、按钮截断、缺字与安全区遮挡。
3. **偏好校验与离线兜底**：
   - 运行期语言切换只接受合法 `LocaleTag` 与回退图校验，损坏或缺失配置平滑回退内置默认语言包（跨进程存档槽已按 [ADR-0016](./adr/0016-drop-save.md) 移出）；
   - 启动时先加载内置最小默认语言包（含关键错误提示），再按宿主或运行参数选择目标语言，扩展语言包从本地分包按需加载。

---

## 8. 参考性能预算与验收矩阵

> 以下预算为拟定设计目标与压测参考基线，非已实测承诺，最终按目标平台 Profile 校准。

| 指标 | 参考目标 | 观测项（上报 [diagnostics.md](./diagnostics.md)） |
| :--- | :--- | :--- |
| 短消息格式化（低端机 1000 条常用短消息） | 单条 p95 ≤ 100 µs（不含 shaping） | `i18n_format_us` |
| UI 热切换（500 个活跃 UI Binding） | 原子发布不阻塞单帧超 Profile 预算，总切换耗时单独记录 | `i18n_locale_swap_ms` |
| 缺失与缓存健康度 | 线上未预期缺失 Key 率趋近 0；图集占用受预算约束 | `i18n_missing_keys` / `i18n_fallback_hits` / `i18n_glyph_miss` / `i18n_atlas_bytes` |

### 8.1 核心验收测试清单
- **格式与规则**：CLDR 多复数类别（`zh / en / ru / ar`）、命名参数乱序与缺参、参数含 RML/HTML 特殊字符防注入、Unicode 规范化、长文本溢出；
- **复杂脚本与交互**：混合 RTL、Grapheme/Emoji 不被撕裂、切换语言期间 IME 输入内容与焦点不丢失、切换中途关闭 UI 文档；
- **并发与故障**：`A -> B -> A` 连续切换乱序完成、语言包读取失败回退旧快照、低内存峰值、AOT 裁剪保留动态 Key；
- **真机截图**：多语种与伪本地化在安全区、超宽屏与竖屏下的溢出与缺字巡检。

> **标准参考**：Unicode TR35（LDML Numbers & MessageFormat）作为复数与格式化规则参考（运行时不强制依赖 MF2）。

### 8.2 领域 13 的游戏验收

**证据边界**　[模块测试](../tests/loc_bidi/evidence.md)记录了 100 轮切换和 5 次预检失败回滚。[Runtime2D 测试](../engine/runtime_2d/tests/test_runtime_2d.cpp)包含末字段超长和常规刷新超长用例。两者都未覆盖写入前六项后第七项实际失败。[ADR-0022](adr/0022-showcase-regression.md) 已退役原多语及同局专项。[LOC-01 至 LOC-03](../specs/005-m4/work.md) 与 [REC-11](architecture/FAILURE_RECOVERY.md) 仍需通过外部工程导出的同一份 Web 包在桌面和移动浏览器分别复核。

**目标。** 按[工业级验收要求](engineering/PRODUCTION_READINESS.md)，在 [GAME-02](../specs/006-m5/work.md) 同一制品、同一局中验证以下行为。

1. 中英切换时注入缺译、缺参、绑定失败和字体图集耗尽。缺译按显式回退图解析，必需文本或字形仍不可用时拒绝提交。失败帧保留旧语言、布局、焦点和命中区。重试后文本与布局同代发布，旧按压松开无效，新点击仅计分一次。记录图集峰值与围栏完成后的回收量。
2. 在竖屏和超宽屏将文案拉长 35%，逐项对照 DOM、GPU 截图与点击结果，关键按钮不得截断、重叠或越出安全区。声称支持 RTL 的宿主须实测阿拉伯文与数字混排、连写和字素簇回退。整形能力未测与明确不支持分列。
3. 分别在第七项 `restart_label` 写入、最后一个窗口准备、布局更新和图集上传处注入失败，记录实际抵达的调用点。冻结玩法输入，对照失败前后语言、文案、文档代次、布局、可见像素和点击目标。失败后立即操作旧按钮，再撤销故障切换至中文，首击只触发一次。另测准备中关闭窗口、旧请求迟到、恢复本身失败，核对无过期输入、无跨层补发、无泄漏。
