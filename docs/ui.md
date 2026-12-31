# 用户界面系统规范（RmlUi Integration）

**SPEC-011 重构范围**　本文保留 RmlUi 接入与旧用例。新工程的 UI 源采用有序 JSON 控件树，标准控件和交互由引擎定义。现有适配器先接受同一套命中、输入法、合成和来源测试。新入口、替换条件及 TEST-011-08 见[表现契约](../specs/011-refactor/contracts/presentation.md)。RML 与 RCSS 不作为新资产的第二份可编辑源。

[ADR-0029](adr/0029-presentation.md) 已明确沿用 RmlUi。新增 [Spine、粒子、动态绘图与离屏结果接入](architecture/presentation/rmlui.md)复用本文的文档、布局和事件生命周期，见[验收 V16](engineering/PRESENTATION_ACCEPTANCE.md)。

> [方案评审稿](./design-review.md) · **所属总纲**：[architecture.md](./architecture.md) · **二维渲染出口**：[renderer-2d.md](./renderer-2d.md) · **跨端字体 PAL**：[platform.md](./platform.md) · **反射数据源**：[scripting.md](./scripting.md)<br>
> **核心理念**：UI 是建立在统一 `Graphics2D` 之上的布局与交互层；采用纯 C++ MIT 协议的 **`RmlUi`** 提供 HTML + CSS Flexbox 声明式界面，以无 FreeType 构建、可维护的 RML/RCSS 子集和脚本数据绑定为验证目标。

---

## 1. `RmlUi` 选型依据

RmlUi 内部可使用原版标准容器。Nova 私有桥将文字、顶点、索引和纹理身份转换为引擎视图与代际句柄。同步借用止于调用返回，待提交的绘制数据由帧缓冲或独立载荷持有。不得将供应商视图直接留给异步命令。[RmlUi 头文件对照](../probes/foundation/evidence.md)只覆盖借用边界，三座桥的功能与成本仍按 P0-2、P0-3 和 E04 核验。

| 候选方案 | 核心优点 | 需评估的代价 |
| :--- | :--- | :--- |
| **`DioxusLabs/blitz`** (Rust) | 可评估更广的网页排版需求 | 增加 Rust 与 C++ 跨端构建、绘制适配和包体测量成本 |
| **Yoga + 自研控件树** | 可控制布局和功能范围 | 需要另行解决绘制、文本、命中、滚动和控件状态 |
| **`RmlUi`（现有实现，继续使用）** | **纯 C++、MIT 协议、支持 Emscripten WASM、Flexbox、选择器、DataModel、渲染与字体接口** | 保留经验证的 RML/RCSS 子集。绝对定位与嵌套裁剪的组合仍需像素和命中复测。 |

---

## 2. 三大核心桥接架构（完全解耦渲染、字体与业务脚本）

[RmlUi](https://raw.githubusercontent.com/mikke89/RmlUi/master/Include/RmlUi/Core/DataModelHandle.h) 支持变量更新通知。只读展示采用单向更新，按变更字段刷新受影响布局。[Runtime2D](../engine/runtime_2d/runtime_app.cpp)仍逐个设置七个 HUD 字段。字段到控件的业务映射归调用方，字段声明与脚本共享[反射元数据](scripting.md)。

```text
  .rml (HTML) + .rcss (CSS Flexbox)
                 │
                 ▼
         Rml::Context (每 Viewport/Canvas 独立上下文)
        ┌────────┼─────────────────┐
        ▼        ▼                 ▼
  RenderInterface  FontEngineInterface   DataModel & EventListener
        │                │                 │
        ▼                ▼                 ▼
  Graphics2D       DynamicGlyphAtlas    ClassDB / Variant / UIActionEvent
  (DrawMesh 20B)   -> PAL::IGlyphRasterizer  <-> daScript [observe] & AI Probe DOM
```

### 2.1 渲染桥：`NovaRmlRenderInterface -> Graphics2D`
`RmlUi` **不直接调用任何 Vulkan/WebGL2 API，也不建立独立 `UIRenderer`**，全部提交至目标 `Canvas` 的 `Graphics2D`：

```cpp
class NovaRmlRenderInterface final : public Rml::RenderInterface {
public:
    // 1. 缓存编译几何。Runtime2D 采用 CpuTransformed，仍有逐帧变换和复制成本。
    Rml::CompiledGeometryHandle CompileGeometry(
        Rml::Span<const Rml::Vertex> vertices,
        Rml::Span<const int>         indices) override;

    // 2. 提交至当前 Canvas 的 Graphics2D::DrawMesh（复用统一 ClipStateID 与 64-bit StableOrder）
    void RenderGeometry(Rml::CompiledGeometryHandle geometry,
                        Rml::Vector2f               translation,
                        Rml::TextureHandle          texture) override;

    // 3. 转交 RHI DeferredDeletionQueue 安全延迟销毁（绝不销毁 GPU 在途缓冲）
    void ReleaseGeometry(Rml::CompiledGeometryHandle geometry) override;

    // 4. 保存当前绝对裁剪状态，提交单个 Draw 时再压入和弹出
    void EnableScissorRegion(bool enable) override;
    void SetScissorRegion(Rml::Rectanglei region) override;

    // 5. 纹理桥：磁盘资源走 ResourceManager（支持异步水合）；内存纹理走 RHI WriteTexture
    Rml::TextureHandle LoadTexture(Rml::Vector2i& textureDimensions, const Rml::String& source) override;
    Rml::TextureHandle GenerateTexture(Rml::Span<const Rml::byte> source, Rml::Vector2i dims) override;
    void               ReleaseTexture(Rml::TextureHandle texture) override;

    // 6. 替换当前矩阵，空指针恢复单位矩阵
    void SetTransform(const Rml::Matrix4f* transform) override;
};
```

**桥接边界。** 几何句柄只缓存顶点和索引，纹理以 RenderGeometry 本次传参为准。先验证索引范围，逐字段转换顶点，禁止假定两种 Vertex 二进制兼容。LoadTexture 用清单提供的原始尺寸参与布局，缺尺寸时明确触发重新布局。SetScissorRegion 是替换，不能每次都压栈。普通矩形映射到 Scissor。旋转裁剪和相交蒙版需保留变换后的几何轮廓，可用模板附件或独立覆盖率纹理实现。滤镜与层合成使用独立的离屏输入和输出。各项以测试矩阵登记，不能用外接矩形冒充精确裁剪。

按 [RmlUi 接口变更说明](https://github.com/mikke89/RmlUi/blob/master/changelog.md) 与 [RenderInterface](https://github.com/mikke89/RmlUi/blob/master/Include/RmlUi/Core/RenderInterface.h) 核对锁定版。建议 UI 统一预乘 Alpha，采用 ONE 和 ONE_MINUS_SRC_ALPHA。RmlUi 已预乘的颜色和生成纹理禁止重复预乘，直通道 PNG 在导入后、滤波和生成 mip 之前转为预乘，采样时不再乘一次 Alpha。R8 字形覆盖率乘全部四通道。以 RGBA8 UNORM 同编码路径验证混合，线性光合成需明确原始编码和转换位置。

**验算样例。** 在 RGBA8 UNORM 离屏目标上关闭抖动和颜色空间转换。以预乘红 (128,0,0,128) 覆盖不透明蓝 (0,0,255,255)，按 `out = src + dst × (1 − src.a)` 计算，预期 (128,0,127,255)。再加 R8 字形覆盖 128/255，预期约 (64,0,191,255)。另将红色先画入透明目标再合成到蓝底，应与直接绘制一致。逐通道误差最多 1。增加透明边缘带异色 RGB 的直通道图片，放大和缩小检查是否渗色。前两种颜色样本分开跑，避免重复预乘与字形覆盖混淆。

**跨模块反例**。在带裁剪的 ScrollView 中放入动态图元和离屏精灵预览，滚动、改变尺寸并关闭窗口。用裁剪边界内外两组像素检查是否越界，检查关闭后旧纹理和输入捕获是否释放。

### 2.2 字体桥：`NovaRmlFontEngine -> PAL::IGlyphRasterizer`（彻底去 FreeType）
- 按[上游 CMake 选项](https://github.com/mikke89/RmlUi/blob/master/CMakeLists.txt)先试 `-DRMLUI_FONT_ENGINE=none -DRMLUI_SVG_PLUGIN=OFF -DRMLUI_LOTTIE_PLUGIN=OFF`，用锁定提交复核。初始化前安装字体接口，链接图确认无 FreeType；
- 自研极薄 `NovaRmlFontEngine : public Rml::FontEngineInterface`，内置 **动态字形图集（Dynamic Glyph Atlas）**：
  - **图集规格**：基线配置为 1–2 页 `1024 × 1024` `R8Unorm` 纹理，采用 **Shelf Skyline 装箱算法** + 1px Padding 防双线性采样渗色；
  - **按需光栅化**。Web 通过[宿主 Canvas 2D](../engine/ui/web_canvas_glyph.cpp)获取字形。度量与位图须共用实际回退字体和尺寸，缓存键覆盖字体版本、字重、字号、码点与缩放。图集脏区上传与 RmlUi 回调纹理的实际流量分开记录，见 §5.1。
  - **容量淘汰策略**：只回收本帧未引用且在途提交已完成的页。复用递增页代次，失效引用该页的缓存几何并重新生成。无可用页时保留预置缺字符号，登记缺字与重试次数，禁止覆盖在用 UV；
  - **中文与 ASCII 混排**：明确按 Unicode 区间与字符宽度执行断行（支持中文任意字符间断行、英文按单词边界断行）。

#### 2.2.1 字形缓存与排版一致性

- 维护字形页到字体句柄的反向索引。回收前先确认 GPU 在途引用已结束，再使引用旧页的几何失效。按 [RmlUi 字体接口](https://github.com/mikke89/RmlUi/blob/master/Include/RmlUi/Core/FontEngineInterface.h) 的 `GetVersion` 约定递增受影响字体的版本。仅改变纹理内容不会自动修复缓存中的旧 UV。
- 每次测量记录实际字体、字号、缩放、advance、基线和位图边界。把“字体无该字”“页无空间”“宿主栅格化失败”“上传尚未完成”分开计数。缺字符号仅用于故障期间保持画面可用，必测字符持续缺失仍判失败。
- E04 固定中英混排、标点、数字和长文本样本，先测静止 HUD，再轮换多组字符使累计工作集超过两页，最后返回首屏。验证旧几何未采样新字、按钮命中正确、正常负载无永久缺字、内存回到稳定区间。另测单屏可见集超出总容量，记录所需最小页数和驻留峰值，不能通过减少测试文本来通过。

### 2.3 数据与事件桥：`Rml::DataModel <-> ClassDB`
下面的 RML 仅示意调用方如何声明字段和动作。当前接入范围见 §5.1。

```html
<!-- 调用方界面示意 -->
<rml>
<head>
    <link type="text/rcss" href="hud.rcss"/>
</head>
<body data-model="player">
    <div class="hud-bar">
        <span id="score_label">{{ score_label }} {{ score }}</span>
        <span id="hp_label">{{ hp_label }} {{ hp }}</span>
    </div>
    <div class="modal" data-if="!alive">
        <h1>{{ game_over_label }}</h1>
        <button id="btn_restart" data-event-click="restart_game()">{{ restart_label }}</button>
    </div>
</body>
</rml>
```
- **本地化**。示例中的四个 `*_label` 由 [LocalizationServer](./localization.md) 绑定到当前语言文本。上下文初始布局在首次输入前完成。
- **状态下行**　由应用显式提交数据，提交前只收集候选变更。成功后按稳定字段 ID 汇总，统一交给私有桥标记 `DirtyVariable`。现有显式写入与自动绑定分开验收，见 §5。
- **事件上行**　按[应用帧](architecture/target/runtime.md)处理输入。UI 已消费的原始点击不再传给玩法。按钮可另发一条带来源序号、ActionId 和已复制参数的 `UIActionEvent`，按需携带 World 与 Entity 的有效身份。项目决定分发给哪次更新，禁止同时双投。旧夹具的目标 tick 与 First 只适用于对应回放。失效目标不得转发给新场景。关闭菜单等纯控制操作只改宿主状态。

---

## 3. 输入路由、命中测试与 `AI Probe` DOM 自省

模态关系决定哪些窗口有资格接收事件，捕获决定本次手势的目标。弹窗关闭又打开时栈深可能相同，旧按压仍须按指针、交互代次和释放目标拒绝。被取消或已消费的事件不得向底层补发合成点击。

- **输入优先级路由**：帧开始处理实时输入或目标步前处理 Probe 输入时，先送入 `ScreenCanvas` 对应的 `Rml::Context::ProcessMouseMove / ProcessMouseButtonDown`；适配器按[上游 Context 接口注释](https://github.com/mikke89/RmlUi/blob/master/Include/RmlUi/Core/Context.h)解释鼠标接口。当前约定返回 true 表示未与元素交互。结合模态与捕获状态决定是否下传，键盘按各自接口独立处理。验证按钮不穿透、空白透传、拖出释放与模态遮挡；
- **命中快照**。使用上次提交的布局与匹配的表面版本。暂停或零步帧可重排菜单。语言、旋转、热更或换世界改变命中区域时，先取消失效捕获，再发布新布局。旧版本 Up 只能解除捕获，禁止点击新布局下的同坐标按钮。世界血条、相机投影与像素截帧共享同一个插值样本。
- **Headless 模式支持**：布局型 Headless 才实例化 `Rml::Context`（配空绘制接口和轻量字符度量桩，标出度量来源，布局结果只对给定度量有效），照常执行 Flexbox 布局计算与事件命中，让 `AI Probe` 在无 GPU 的本地环境或 CI 下照样检测 UI 排版！
- **`AI Probe` DOM 自省导出**：遍历当前活跃 `Rml::ElementDocument`，输出每个可见元素的 `id / tag / text / computedBox(x,y,w,h) / clickable`，自动检出 **元素越出视口边界（`overflowElements`）**、**文字截断** 与 **零尺寸塌陷** 缺陷，并支持 `.rml / .rcss` 局部热重载。

---

## 4. 字形、输入法与主题扩展

Wave 1（`67e1e34..affad42`）、Wave 2（`affad42..2cb0713`）、Wave 3（`fdb9a34`、`21d8faa`）、Wave 4（`94cc66d`、`c81aa8a`）与 Wave 5（`db0171e`、`4ea8649`）在 UI、Web/Windows/Android 宿主及 Runtime2D 层落地以下已接入工程能力（跨端真机/完整复杂语种认证仍按 [localization.md §6.2](./localization.md) 保持未认证状态 `certified = false`）：

- **多页动态字形图集 + RGBA8 彩色 Emoji 支持**：[glyph_atlas.hpp](../engine/ui/glyph_atlas.hpp) / `glyph_atlas.cpp` 扩展 `GlyphPixelFormat` 支持 `R8Unorm` 常规字形页与彩色 `RGBA8` 字形页，并在 `RasterizedGlyphInfo` 记录 `isColorGlyph` 与 `colorFallbackUsed`；Windows 经 [win32_glyph.hpp](../engine/ui/internal/win32_glyph.hpp) / [win32_glyph.cpp](../engine/ui/win32_glyph.cpp) 桥接 DirectWrite 彩色字形与复杂布局，Wave 2（`e4a8e35`）已在 [rmlui_bridge.cpp](../engine/ui/rmlui_bridge.cpp)、[rmlui_bridge_private.h](../engine/ui/rmlui_bridge_private.h) 与 [rmlui_font_bridge.cpp](../engine/ui/rmlui_font_bridge.cpp) 完成 DirectWrite 段落/光标/命中/选区查询及 RGBA8 彩色 Emoji 页上传/提交追踪接线，覆盖测试见 [dwrite_bridge_tests.cpp](../tests/font_runs/dwrite_bridge_tests.cpp) 与 [ui_host.cpp](../tests/font_runs/ui_host.cpp)。
- **C15 字素簇感知文本编辑、段落布局查询、Web 选区/IME 防护与跨端字体桥接**：[ui_system.hpp](../engine/ui/ui_system.hpp) 新增 `UiCaretMove`、`UiTextDirection`、`UiTextLayoutSource`、`UiTextSelection`、`UiTextClusterInfo`、`UiTextRunInfo` 与 `UiCaretGeometry`，在 [rmlui_bridge.cpp](../engine/ui/rmlui_bridge.cpp)、[rmlui_font_bridge.cpp](../engine/ui/rmlui_font_bridge.cpp) 与 [web_canvas_glyph.cpp](../engine/ui/web_canvas_glyph.cpp) 接通字素簇光标导航、选区查询与 Web Canvas 回退；Android 侧在 Wave 2（`2d318e9`）补齐 `StaticLayout` 字素簇/BiDi/光标 JNI 桥（[android_font.hpp](../shells/android/game/android_font.hpp)、[android_font.cpp](../shells/android/game/android_font.cpp)、[GameActivity.java.tmpl](../templates/android/GameActivity.java.tmpl)，NDK 实编与物理 Android 真机待验）；Web 宿主在 Wave 3（`fdb9a34`）于 [runtime2d_host.js.tmpl](../templates/web/runtime2d_host.js.tmpl) 与 [runtime2d_main.cpp.tmpl](../templates/web/runtime2d_main.cpp.tmpl) 暴露字素簇安全选区/编辑导出（`nova_r2d_text_select_all`、`nova_r2d_text_move_caret`、`nova_r2d_text_delete`、`nova_r2d_text_delete_selection`、`nova_r2d_text_replace_selection`、`nova_r2d_text_selection_json`）、`compositionend` 后置非组合 `input` 双提交防护及运行时 UI 主题切换桥（`nova_r2d_switch_ui_theme`、`nova_r2d_active_ui_theme`），由 [check.cjs](../tests/web_host/check.cjs) 与 [ime.cjs](../tests/web_host/ime.cjs) 回归。
- **移动端/桌面 IME 输入法候选框位置同步**：对接 `IInputBridge::SetSoftKeyboardVisible` 与光标坐标上报（移动多端真机与 iOS 输入法仍待实机补测）。
- **复杂文本 Shaping**：按[本地化要求](localization.md)核对双向文字、合字和字素簇的测量、显示与命中，当前保持 `certified = false`。
- **事务性主题令牌、虚拟化列表、可复用游戏 UI 组件与脚本命令/回读桥**：
  - [ui_dom.hpp](../engine/ui/ui_dom.hpp) 与 [rmlui_data_model.cpp](../engine/ui/rmlui_data_model.cpp) 新增 `UiThemeToken` / `UiThemeDescriptor` / `UiThemeState`（支持事务性切换与失败回滚，配合 [ui_window_stack.hpp](../engine/ui/window_stack/ui_window_stack.hpp) 的 `UiTextureInvalidationReason::ThemeChanged`）以及 `UiVirtualizedListController`（`UiVirtualListConfig`、`UiVirtualListRange`、`UiVirtualListModelBindingConfig`）；
  - [ui_window_stack.hpp](../engine/ui/window_stack/ui_window_stack.hpp) / `ui_window_stack.cpp` 新增 Toast 队列（`UiToastConfig`、`UiToastDesc`、`UiToastEntry`、`UiToastStats`）、Tabbed Panel（`UiTabDesc`）与 Modal Confirm Guard，并在 `UiWindowStackStats` 统计主题切换/回滚、标签切换与确认守卫拦截计数；
  - Wave 2（`07dcd47`）在 [runtime_app_ui_assets.cpp](../engine/runtime_2d/runtime_app_ui_assets.cpp) 与 [runtime_ui_transaction.cpp](../engine/runtime_2d/runtime_ui_transaction.cpp) 将主题 JSON 挂载/切换（`MountRuntimeUiThemeConfigJson`、`RegisterRuntimeUiTheme`、`SwitchRuntimeUiTheme`）、虚拟列表、Toast 队列、标签页组与模态确认守卫接入 Runtime2D 事务与重置生命周期；Wave 3（`21d8faa`）在 [runtime_ui_transaction.cpp](../engine/runtime_2d/runtime_ui_transaction.cpp)、[runtime_script_world.cpp](../engine/runtime_2d/runtime_script_world.cpp) 与 [script_world_api.hpp](../engine/runtime_2d/script_world_api.hpp) 接通脚本暂存/提交 `confirm.*` / `vlist.*` 事务与非虚只读状态反馈（`ScriptUiStateFeedback` / `QueryUiStateFeedback` / `QueryUiVirtualListRange`，保持零 STL、零 RmlUi 暴露与冻结 ABI）；Wave 4（`c81aa8a`）在 [windows_manifest_wiring.hpp](../shells/windows_dx12/windows_manifest_wiring.hpp) / [windows_manifest_wiring.cpp](../shells/windows_dx12/windows_manifest_wiring.cpp) 接入 Windows DX12 冷启动清单 `ui.defaultTheme` / `ui.themesJson` 自动解析挂载（`ParseWindowsManifestUiThemeConfig`、`IsValidWindowsUiThemeId`，坏配置失败关闭）；Wave 5（`4ea8649`）在 Android Native 宿主 [startup_diagnostics.hpp](../shells/android/game/startup_diagnostics.hpp) / [startup_diagnostics.cpp](../shells/android/game/startup_diagnostics.cpp) 与 [game_bridge.cpp](../shells/android/game/game_bridge.cpp) 对齐清单 `ui.defaultTheme` / `themesJson` 解析与诊断（`ParseAndroidHostManifest`、`ValidateAndroidUiThemeId`、`ExtractAndroidManifestUiObjectSlice`，主机单测由 [test_android_host_manifest.cpp](../tests/android/test_android_host_manifest.cpp) 覆盖，Android NDK 实编与物理 Android 真机实测待验）；
  - **零 STL 安全富文本净化器、虚拟化聊天日志、输入历史环与 Runtime2D / `"__nova_ui"` 接线（Wave 4 `94cc66d` + Wave 5 `db0171e`，`WSTACK-21`）**：[ui_dom.hpp](../engine/ui/ui_dom.hpp) / [rmlui_data_model.cpp](../engine/ui/rmlui_data_model.cpp) 新增安全内联富文本解析与严格 XML 转义 RML 净化（`ParseSafeRichText`、`RenderRichTextToSafeRml`、`UiRichTextDocument`，支持 `[b]`/`[i]`/`[color]`/`[icon]`/`[link]` 且阻断原始 RML/HTML 注入，畸形或未闭合标签不崩溃）及有界环形缓冲虚拟化聊天日志与带草稿保留的输入历史控制器（`UiChatLogController`，复用 `UiVirtualizedListController`，稳态追加/淘汰/频道过滤/滚动零堆分配），同步更新 [ui_window_stack.hpp](../engine/ui/window_stack/ui_window_stack.hpp) / [ui_window_stack.cpp](../engine/ui/window_stack/ui_window_stack.cpp)；Wave 5（`db0171e`）在 [runtime_app_ui_assets.cpp](../engine/runtime_2d/runtime_app_ui_assets.cpp) 与 [runtime_ui_transaction.cpp](../engine/runtime_2d/runtime_ui_transaction.cpp) 将其接通至 Runtime2D 托管槽位（`SetRuntimeUiRichText`、`CreateRuntimeUiChatLog`、`DestroyRuntimeUiChatLog`、`PushRuntimeUiChatMessage`、`ClearRuntimeUiChatLog`、`SetRuntimeUiChatChannelFilter`、`ScrollRuntimeUiChatLog`、`PinRuntimeUiChatLogBottom`、`PushRuntimeUiChatHistory`、`RecallRuntimeUiChatHistoryPrev`/`Next`、`QueryRuntimeUiChatLogStats`/`Range`/`Message`）以及 `"__nova_ui"` 脚本事务命令（`richtext.set`、`chat.create`、`chat.push`、`chat.filter`、`chat.scroll`、`chat.history_push`、`chat.clear`、`chat.destroy`，失败原子回滚）；
  - 组件、主题、安全富文本/聊天、Web 选区/IME、Windows/Android 清单主题挂载与 Runtime2D `"__nova_ui"` 脚本接线回归套件见 [c15_components_suites.hpp](../tests/ui_window_stack/c15_components_suites.hpp)、[tests/ui_window_stack/verify.py](../tests/ui_window_stack/verify.py)、[test_runtime_ui_components.cpp](../engine/runtime_2d/tests/test_runtime_ui_components.cpp)、[test_windows_manifest_wiring_wave4.cpp](../shells/windows_dx12/tests/test_windows_manifest_wiring_wave4.cpp)、[test_android_host_manifest.cpp](../tests/android/test_android_host_manifest.cpp)、[check.cjs](../tests/web_host/check.cjs) 与 [ime.cjs](../tests/web_host/ime.cjs)。

## 5. 工业级验收（领域 15、16）

**当前证据。** [MODEL-01 测试](../tests/ui/test_ui.cpp)与 [Runtime2D 的 HUD](../engine/runtime_2d/runtime_app.cpp) 均显式写字段。[DATA-03](../tests/data03_ui_autobind/evidence.md) 用[专项绑定器](../tests/data03_ui_autobind/data03_autobind.hpp)验证了局部脏刷新与恢复后首击。[WSTACK-01 至 07](../tests/ui_window_stack/evidence.md) 在 NullDevice 上覆盖四层窗口、焦点恢复、模态拦截和 50 轮开关；Wave 1–5 增补 [c15_components_suites.hpp](../tests/ui_window_stack/c15_components_suites.hpp)（主题事务、虚拟列表、Toast/Tab/ConfirmGuard 及 `WSTACK-21` 安全富文本/虚拟化聊天与输入历史环）、[test_runtime_ui_components.cpp](../engine/runtime_2d/tests/test_runtime_ui_components.cpp)（Runtime2D 接线、脚本 `confirm.*`/`vlist.*`/`richtext.set`/`chat.*` 与只读状态回读）、[test_windows_manifest_wiring_wave4.cpp](../shells/windows_dx12/tests/test_windows_manifest_wiring_wave4.cpp)（Windows 冷启动主题自动挂载）、[test_android_host_manifest.cpp](../tests/android/test_android_host_manifest.cpp)（Android 主机侧清单主题解析，NDK/真机待验）、[dwrite_bridge_tests.cpp](../tests/font_runs/dwrite_bridge_tests.cpp) 与 [ui_host.cpp](../tests/font_runs/ui_host.cpp)（DirectWrite 复杂排版与 RGBA8 彩色 Emoji 接入 RmlUi）以及 [check.cjs](../tests/web_host/check.cjs) / [ime.cjs](../tests/web_host/ime.cjs)（Web 簇安全选区、IME 双提交防护与主题桥）。按 [ADR-0022](adr/0022-showcase-regression.md)，原 T02 专项已退役，绝对定位裁剪仍待重验。

以下决定沿用 PRD-003、PRD-006、[GAME-02](../specs/006-m5/work.md) 和 [DATA-02 至 DATA-04](../specs/009-industrial/work.md)。先以核心模块及真实消费者验证，产品验收按 [ADR-0024](adr/0024-four-platform-delivery.md) 分别覆盖 Windows、Android、iOS 与 Web（桌面与移动浏览器同一制品分测）四平台，并保持[现有等级](engineering/PRODUCTION_READINESS.md)，未落地/未实测平台保持待验。

### 5.1 领域 15　数据绑定与绘制

#### 15 实施决定

**现状。** [私有桥](../engine/ui/rmlui_bridge.cpp)已用 RmlUi 处理布局、数据模型、事件、几何编译和字体回调。`UpdateContext` 能跳过未标脏的上下文，但 `SetFieldText` 每次写入都标脏。Runtime2D 的 `PrepareHudText` 已暂存文本、检查容量并在绑定失败时尝试恢复，仍逐项写七个字段。当前 `CpuTransformed` 路径还将临时画布网格复制到主画布。缓存命中无法证明零复制。

**实施顺序与责任。** 保留 RmlUi 的 DOM、样式、排版、焦点和命中机制。Nova 管理数据所有权、版本、交互资格及 GPU 生命周期。公共头只传引擎值、句柄和调用期视图，保持现有显式设置接口可用。业务内容、映射表和动作含义归[调用方](architecture/GAME_BOUNDARY.md)。

| 顺序与源码落点 | 实施决定 | 拒绝条件与下一次操作 |
| --- | --- | --- |
| 1 · WIRE-07、MODEL、DATA-03 · [生成器](../tools/binding_generator/README.md) → [运行装配](../engine/runtime_2d/runtime_app.cpp) | 用同一反射声明生成字段与方法描述，装载时把稳定类型、字段 ID 解析为模型变量与类型化写入操作。订阅键含 WorldKey、实体及代次、类型、字段 ID，目标含上下文、文档代次、模型和变量。按字段建立反向索引，允许一源多控件。先验证整张表和事件签名，再切换订阅。 | 缺字段、类型漂移、同一变量多写者或重复动作绑定均报告文档与字段，保留旧表。关闭立即退订，旧世界或复用前的通知不得写新文档。修正后重载一次即能操作。 |
| 2 · UI-03、MODEL · [数据模型桥](../engine/ui/rmlui_bridge.cpp) | 一次提交内合并重复写入，提交失败丢弃该候选。多个成功步共用一次显示时按最终值更新展示字段，业务事件仍逐条保序。按类型和值比较，文本按完整 UTF-8 比较并检查目标容量。只对变化变量调用一次 `DirtyVariable`，合并尺寸、语言和内容更新后每上下文一次 `UpdateContext`。时间驱动样式和输入有独立更新理由。 | 分数按 A → B → A 变化时无需脏通知。改一个字段只刷新订阅它的模型及受布局约束影响的元素。测量独立面板的 DOM、布局计数和像素。第七项绑定失败与长度预检分开验证，按 REC-11 复测。 |
| 3 · GEOM-01 至 03 · [渲染桥](../engine/ui/rmlui_bridge.cpp) → [Renderer2D](../engine/runtime_2d/renderer_2d.cpp) | 缓存编译顶点与索引。每次绘制校验几何、纹理代次及设备版本，再应用本次变换、画序和裁剪。保留帧内自有数据至编批结束。先消除中间画布重复复制，保持同一 Graphics2D 出口。释放时立即失效句柄，按实际引用的最后提交令牌延迟回收 GPU 资源。 | 裁剪压栈失败、无效索引或失效纹理应拒绝对应提交，严禁去裁剪继续画。设备重建后用仍有效的 CPU 数据重新上传。验证新旧画面、裁剪边缘与画序，重绘不得重发动作。 |
| 4 · FONT、E04 · [字形图集](../engine/ui/glyph_atlas.cpp) → [提交回传](../engine/runtime_2d/runtime_app.cpp) | 区分图集页上传和实际采样的回调纹理。记录每批读取的页及代次，含静止缓存命中。已有 `NotifyFrameSubmitted` 回传到渲染桥，须把实际采样提交关联到 `NotifyPageSubmitted`，分块提交中途失败也保留已提交部分。按 §2.2 回收，页复用时失效对应字体和几何。 | 上传完成不能证明采样已结束。让最后一批延迟完成并施加换页压力，旧页不得复用。无空页时按缺字类型计数并重试，候选语言缺必要字形则拒绝切换。完成后再换页，旧 UV 不得采到新字。 |

**语言、布局与命中共同提交（DATA-02、REC-11）。** [现有用例](../engine/runtime_2d/tests/test_runtime_2d.cpp)以过长的末项译文触发预检，尚未进入末控件实际写入。运行装配也未把窗口栈语言事务接入 HUD 消费者。按以下顺序与[本地化](localization.md)和 §5.2 对接。

1. 在 UI 线程固定当前世界、请求序号、语言代次、表面版本和活跃窗口集合。以候选语言准备译文、参数、必要字体和图集空间，调用窗口栈 `BeginLocaleRefresh`。候选文档隔离输入及事件，先完成字段写入、样式、布局和命中检查。保留旧文档、滚动位置、焦点与输入法编辑内容。
2. 在同一安全点复查身份和版本，把窗口栈提交中可能失败的校验提前完成。禁止在不可失败的 `CommitLocale` 回调里忽略可失败的 `CommitLocaleRefresh` 返回值。取消失效捕获，一次发布语言、HUD 文本、窗口代次、布局与命中。绘制和输入读取同一已发布版本。绘制提交失败只重绘，已提交的模拟步仍有效。
3. 在前六项成功后使第七项实际写入失败，再分别注入布局失败、图集耗尽及切换中关窗。撤销候选，检查旧语言、DOM、画面、焦点和点击目标。若恢复本身失败，记录原错误与恢复错误，隔离受损上下文输入并从上次有效版本重建。重试后旧抬手零触发，新中文按钮首击恰好一次。

**成本复核。** 沿用 [E04](roadmap.md) 与[现有预算](engineering/PERFORMANCE_BUDGET.md)。以 500 个活跃绑定分别测预热后静止、单字段重复写、整批换语和跨页滚动。按帧记录通知数、更新与布局次数、几何编译次数、CPU 变换与复制字节、图集与回调纹理上传量、分配次数、在途页及新旧文档并存峰值。静止且无输入、样式或尺寸变化时新增脏通知、重排、几何重编和上传均应为零。按受影响订阅数检查刷新成本，分别报告布局与提交耗时分布及最慢帧。

### 5.2 领域 16　正式窗口与交互

#### 16 实施决定

**现状。** [窗口栈](../engine/ui/window_stack/ui_window_stack.hpp)已有 32 层上限、窗口代际句柄、焦点恢复、单活动指针捕获及两阶段语言刷新。[实现](../engine/ui/window_stack/ui_window_stack.cpp)按同步开关管理文档。以下状态用于补齐异步准备、关闭和迟到回调。复用同一栈处理独立开关且有返回路径的页面，页签和列表项随父页销毁。

| 状态转移 | 焦点、模态与捕获 | 失败及竞态处理 |
| --- | --- | --- |
| 空闲 → 准备 | 分配窗口句柄与请求序号。候选文档不接收输入，旧窗口保留焦点。打开动作在原目标消费一次。 | 加载失败或关闭取消时只释放候选。完成回调先核对栈代次、窗口槽及代次、请求序号和文档版本。 |
| 准备 → 活动 | 首次布局成功后保存旧焦点，统一发布可见层、遮挡和焦点。Overlay 仅透传未命中区域，Modal 遮挡底层输入，Exclusive 还隐藏下层。 | 上层抢占时取消失去资格的捕获。点遮罩关闭也须匹配同一次主指针按下与释放。无效按压及次键不得关窗。 |
| 活动 → 活动，布局或语言变化 | 依 §5.1 更新，先保存焦点元素 ID、滚动和编辑内容。若几何或目标失效，先取消捕获再启用新版命中。 | 候选准备期间到达的关窗和失焦先使候选失效，再处理控制事件。迟到刷新不得覆盖新布局。 |
| 活动 → 关闭中 | 撤销捕获、退订、停止新动作，保留原模态屏障到退场完成。重复返回和关闭只消费一次，不向下层补发。 | 关闭期间同名重开排队到旧实例退出。超时、取消与正常完成只允许一次清理。无需依赖自研动画。 |
| 关闭中 → 空闲 | 移除文档、递增代次、清空选中项。顶层退出后恢复仍可见且可聚焦的旧节点，失效时依次选择首个可聚焦节点、窗口根。 | 中层关闭只修正焦点恢复链，不能抢走顶层焦点。相同 ID 和栈深的旧完成通知仅能释放自己持有的资源。 |

**落地顺序与成本。**

1. 在 [UiWindowStack](../engine/ui/window_stack/ui_window_stack.cpp) 的现有槽位和顺序表上实现上述转移。同步路径走同一转移，操作完成即可返回。异步结果只向 UI 线程交付自有数据，文档与焦点只由 UI 线程修改。复用现有深度上限，满栈和待处理队列耗尽时保留当前栈并返回错误。仅在可见层或模式变化时重算屏障。
2. 在 [Runtime2D](../engine/runtime_2d/runtime_app.cpp) 同步模态输入上下文，衔接[输入路由](input.md)。按指针、按键、窗口句柄、文档与交互代次和释放目标确认点击。单捕获期间第二指针不能接管第一指针的按压。失焦、旋转、关闭或换世界后，旧 Up 只结束该手势。返回从顶向下找首个允许处理的窗口，遇不可关闭的模态即消费并停止。单次返回最多关一层。
3. 在[窗口栈测试](../tests/ui_window_stack/evidence.md)和实际装配中分别执行 DATA-04、FIX-05、REC-12。连续 50 轮按 HUD、背包、详情、确认窗的顺序开关，覆盖背景按下后弹窗、拖出失焦、关闭中返回、重开后迟到加载和旧 Up、删除原焦点及绝对定位越过裁剪右边界。核对屏障下玩法动作零新增，裁剪外既无像素也无命中，恢复后新按压只成功一次。

按帧号、表面版本和布局版本对齐焦点、捕获、命中日志、DOM 与像素。比较浅栈和满栈时路由、开关与焦点恢复耗时，统计分配、活跃文档、订阅、待处理请求及在途资源峰值。静止栈避免每帧重建文档和全树扫描，排空后持有量回到预热基线。移动浏览器另核对触屏、多指、返回、软键盘和前后台切换。
