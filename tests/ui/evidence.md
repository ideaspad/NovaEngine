# TEST-004-02 RmlUi 引擎集成、三大桥接与 Headless HUD 回归验证记录

**证据范围修正（2026-12-15）**　下表 18 项属于确定性回放。默认 `UiSystemConfig::rasterizer = nullptr` 使用按码点绘制散列图案的 `DesktopGlyphRasterizer`。原 `FONT-01..03` 只覆盖合成度量、图集与故障恢复，`FONT-06` 只覆盖直接调用预编辑和提交接口。真实 Windows 字形另测。宿主 Canvas、系统输入法与候选框位置需分别验收。

本记录对应 **M3 `TASK-004-02`**（`FR-004-02` / `TEST-004-02` / `PRD-003` / `ADR-0004` / `ADR-0006` / `ADR-0012` / `E04` / `E07`），覆盖 `engine/ui/` 与 `tests/ui/` 下的 18 项软件可验子项（`UI-01..03`、`GEOM-01..03`、`FONT-01..06`、`MODEL-01..04`、`HUD-01..02`），并明确声明 `HUD-03` 的真机边界。

## 1. 身份与基线

### Windows 系统字体独立复测

原生完整构建使用 `cmake -S engine/ui -B C:/AA/.temp/NovaEngine/fix1215/ui/native -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_COMPILER=g++ -DCMAKE_C_COMPILER=gcc -DRMLUI_SOURCE_DIR=C:/AA/.temp/NovaEngine/deps/rmlui-58c75153 -DNOVA_UI_WIN32_GDI=ON` 与 `cmake --build C:/AA/.temp/NovaEngine/fix1215/ui/native --target nova_ui_tests nova_ui_win32_tests --parallel 3`。运行这两个目标的 exe，前者 18/18，后者通过。日志分别为临时输出目录下的 `cmake-ui-test.log` 和 `cmake-win32-test.log`。`FONT-01` 新增了独立上下文，向 `UiSystem` 注入 GDI，实测「得分 10」的字体身份、图集栅格化与缺字计数。原有 74/148 像素输出仍来自合成回放。本次未重新运行 WASM。

2026-12-15，Windows x64，MinGW GCC 15.1.0，输出 `C:/AA/.temp/NovaEngine/fix1215/ui/quick-test.log`。独立测试使用 `win32_glyph.cpp` 与 `test_win32_glyph.cpp`，通过 `objdump -p` 核对 `GDI32.dll` 的 `GetGlyphIndicesW`、`GetGlyphOutlineW`。首次严格比较英文字体名遇到中文系统返回本地化名称，加入微软雅黑的中英文名映射后同条件复跑通过。不存在的字体仍拒绝隐式替换。

| 32 px 微软雅黑 | R8 宽 × 高 | 非零像素 | Hash64 |
| --- | --- | --- | --- |
| U+4E00 | 32 × 3 | 96 | `7da0caeeccdf6173` |
| U+4F00 | 32 × 30 | 400 | `436390c2a22d4acd` |
| 得 | 31 × 31 | 419 | `e152876c86ead1d0` |
| 分 | 31 × 30 | 316 | `a4d9dc74ad6d8b8c` |
| A | 23 × 25 | 230 | `7450a47113214cf0` |

该机原本图案碰撞的前两个码点现已区分。恰好容量、少一字节、行对齐、空格、孤立代理项、无效字体、2 倍缩放及恢复通过。不同 Windows 字体版本的像素和度量可变化，测试仅校验同机不变量。

Windows 上启用 `NOVA_UI_WIN32_GDI` 后，创建 `nova::ui::Win32GlyphRasterizer` 并在初始化前传入 `UiSystemConfig::rasterizer`。由 UI 线程持有至界面销毁。临时切换后端应重新创建界面及图集，避免沿用旧字形。现有 `nova_ui_tests` 保留双端合成度量，`nova_ui_win32_tests` 独立检验系统字形。测试只覆盖 Windows 基本多文种平面的单字栅格化，未验证正式壳、复杂排版、彩色 Emoji 或屏幕回读。

在项目根目录复现独立验证，先将工具链加入 PATH。目录使用与原测试相同的本机临时根。

```powershell
$out = 'C:/AA/.temp/NovaEngine/fix1215/ui'
New-Item -ItemType Directory -Force -Path $out | Out-Null
$inc = 'ui','foundation','scene','camera/2d','rendering/rhi','rendering/core','rendering/renderer_2d','kernel/core','kernel/jobs','platform/core' | ForEach-Object { "-Iengine/$_" }
g++ -std=c++20 -DNOVA_UI_WIN32_GDI=1 -O2 -fno-exceptions -fno-rtti -Wall -Wextra -Werror @inc engine/ui/win32_glyph.cpp tests/ui/test_win32_glyph.cpp -lgdi32 -o "$out/ui_win32_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'GDI build failed' }
& "$out/ui_win32_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'GDI test failed' }
```

### 历史双端回放

| 项目 | 记录值 |
| --- | --- |
| 日期 / 运行目录 | 2026-12-15 / `C:/AA/.temp/NovaEngine/TASK-004-02/ui-20261215/` |
| 关联追踪 | `TASK-004-02` · `FR-004-02` · `TEST-004-02` · `PRD-003` · `ADR-0004` · `ADR-0006` · `ADR-0012` |
| 本轮覆盖子项（18 项） | `UI-01..03`、`GEOM-01..03`、`FONT-01..06`、`MODEL-01..04`、`HUD-01..02` |
| 保留待真机子项（1 项） | `HUD-03`（微信小游戏真机屏幕旋转与真实宿主 Canvas 2D 字形图集复测；无微信真机，未外推） |
| 锁定第三方源码 | `RmlUi 6.1` commit `58c751531f4c1a1eb2dc56f409b8e8a323a0c9ad`（`C:/AA/.temp/NovaEngine/deps/rmlui-58c75153`，`git status --short` 为空，**0 本地补丁**） |
| 写入隔离范围 | 仅 `engine/ui/` 与 `tests/ui/` |

## 2. 环境、构建开关与复现命令

- **主机工具链**：Windows x64，Python 3.11+，CMake `3.27.0-rc4`，Ninja，MinGW `g++.EXE (GCC) 15.1.0`，GNU `nm`，Emscripten `3.1.41 (71634e036d20209a5d81c2b2171e145b44de1e12)`，`emnm`，Node `v26.8.1`。
- **RmlUi 锁定零补丁选项**：`BUILD_SHARED_LIBS=OFF`、`RMLUI_FONT_ENGINE=none`、`RMLUI_SVG_PLUGIN=OFF`、`RMLUI_LOTTIE_PLUGIN=OFF`、`RMLUI_THIRDPARTY_CONTAINERS=OFF`、`RMLUI_CUSTOM_RTTI=ON`、`RMLUI_SAMPLES=OFF`、`RMLUI_LUA_BINDINGS=OFF`、`RMLUI_TRACY_PROFILING=OFF`、`RMLUI_PRECOMPILED_HEADERS=OFF`。
- **Nova 自有目标选项**：`nova_ui` 与 `nova_ui_tests` 均使用 `-std=c++20 -O2 -Wall -Wextra -Werror -fno-exceptions -fno-rtti -ffp-contract=off`，其中 `rmlui_core` 仅以 `PRIVATE` 链接至 `nova_ui`，公共头与测试消费端均无法包含 RmlUi 头。

### 复现命令（在 `C:/AA/tools/GameEngine` 执行）

```powershell
python -B tests/ui/verify.py --output C:/AA/.temp/NovaEngine/TASK-004-02/ui-20261215
python scripts/check_docs.py
python -B -m unittest discover -s scripts -p "test_*.py"
```

## 3. ADR-0012 公共头独立编译与双端依赖审计

| 检查项 | Windows x64 (`g++ 15.1.0`) | Emscripten wasm32 (`em++ 3.1.41` / Node `v26.8.1`) | 判定 |
| --- | --- | --- | --- |
| 公共头独立编译（`-H`，无 RmlUi 路径） | `glyph_atlas.hpp` / `ui.hpp` / `ui_dom.hpp` / `ui_system.hpp` 4/4 通过，零 RmlUi/STL 头泄漏 | `glyph_atlas.hpp` / `ui.hpp` / `ui_dom.hpp` / `ui_system.hpp` 4/4 通过，零 RmlUi/STL 头泄漏 | **PASS** |
| `CMakeCache.txt` 裁剪核对 | `RMLUI_FONT_ENGINE=none`, `SVG=OFF`, `LOTTIE=OFF`, `THIRDPARTY_CONTAINERS=OFF` | `RMLUI_FONT_ENGINE=none`, `SVG=OFF`, `LOTTIE=OFF`, `THIRDPARTY_CONTAINERS=OFF` | **PASS** |
| 链接图（`nova_ui_tests.map`）零禁用符号 | `20,188,411 B` 链接图零命中 `FT_Init_FreeType` / `freetype` / `lunasvg` / `rlottie` | `15,310,617 B` 链接图零命中 `FT_Init_FreeType` / `freetype` / `lunasvg` / `rlottie` | **PASS** |
| 静态库符号表（`librmlui.a`）零禁用符号 | `nm --defined-only` 共 `160,591` 行，零命中 FreeType / SVG / Lottie | `emnm --defined-only` 共 `61,757` 行，零命中 FreeType / SVG / Lottie | **PASS** |
| 仓库静态检查与脚本单测 | `python scripts/check_docs.py` 退出 0（零 ADR-0012 违规）；`scripts/test_*.py` **43/43 OK** | 同左 | **PASS** |
| 双端规范化输出一致性 | `18/18` 单元通过，`failures=0` | `18/18` 单元通过，`failures=0`，与 Native x64 **逐行 100% 一致** | **PASS** |

## 4. 逐项验收实测结果（18/18 通过）

| 子项 | 交付摘要 | 正例实测 | 反例与恢复实测 | 状态 |
| --- | --- | --- | --- | --- |
| `UI-01` | 初始化 RmlUi 上下文 | 按视口独立创建/销毁 `vp_main`（1280×720）与 `vp_minimap`（320×240）双 `Rml::Context`（`contexts=2`） | 对 `simple.rml` 注入打开失败返回 `IOError`；恢复后重试加载并布局成功（`retry_recovered=1`） | **PASS** |
| `UI-02` | 管理文档样式依赖 | 加载 `.rml` + `.rcss` 后首次 `UpdateContext` 前保持 `IsInputEnabled()==false`，点击拒收（`input_gated=1`）；首排后启用输入 | 加载含破坏语法 `broken.rcss` 的候选文档被 `CompileFailed` 拒绝，原有效文档与 `#title` 文本完好保留（`bad_rcss_preserved_old=1`） | **PASS** |
| `UI-03` | 重排与脏标记 | 同帧合并 Resize + 双 DataModel 字段变更 + 样式类修改，单次 `UpdateContext` 仅触发 1 次重排（`batched_relayout_delta=1`）；无变更重复调用零重排 | 关闭文档与销毁上下文后晚到点击/按键/更新全部安全拒绝并计数（`late_ignored=1`） | **PASS** |
| `GEOM-01` | 提交几何与纹理 | `NovaRmlRenderInterface` 逐字段转换为 20B `Vertex2D` 创建 `NullDevice` RHI 缓冲并提交至 `Graphics2D::DrawMesh`（`draws=4`, `g2d_meshes=5`, 含 `LoadTexture` 图像） | 越界与负索引被 `CompileGeometry` 拒绝；释放并复用同槽纹理后旧代际句柄被拒绝且零命中新纹理（`stale_rejected=1`） | **PASS** |
| `GEOM-02` | 映射裁剪和变换 | HiDPI `dpr=2.0` 下验证 `overflow:hidden` 裁剪替换语义（`scissor_sets=1`）及 `transform:translate` 设置与 `nullptr` 单位矩阵重置（`xform_sets=1`） | UI 渲染结束后 `Graphics2D::ClipStackDepth()==0`，紧随其后的世界 `DrawRect` 的 `clipStateId==0`（`world_clip_leak=0`） | **PASS** |
| `GEOM-03` | 管理缓存几何 | 文档关闭时在途 GPU 提交（未完成 `SubmissionToken`）的编译几何转入 `rhi::DeferredDeletionQueue` 延迟销毁；完成后精确回收（`deferred_reclaimed=8`） | 切换至新 `NullDevice`（新 `epoch`）并调用 `RebindDevice` 后缓存几何自动重建到新 epoch 缓冲（`epoch_rebuilt=2`） | **PASS** |
| `FONT-01` | 核对合成度量 | `NovaRmlFontEngine` 使用固定比例测得 `"得分 10"` 在 `1x=74px`、`2x=148px` | 拦截 `U+5206`（`'分'`）触发可见占位并记录独立缺字计数；恢复并刷新后递增 `GetVersion()` 恢复精确宽度（`missing_recovered=1`） | **PASS** |
| `FONT-02` | 桌面模拟字形 | `DesktopGlyphRasterizer` 验证人工生成的中英文和标点基线对齐（`baseline_cjk_latin_digits_punct=1`） | 模拟字体缺失（`SetFontMissing(true)`）安全返回缺字并回退占位，无崩溃 | **PASS** |
| `FONT-03` | 模拟 Canvas 字形 | `CanvasGlyphRasterizer(MiniGameCanvasAdapter, 2.0f)` 未设置宿主回调，合成位图与逻辑 advance 共享 2x 缩放（`canvas_2x_width=148`） | 注入宿主返回空位图/失败递增独立 `hostRasterizeFailureCount` 并回退占位，解除后重试成功（`host_fail_retry=1`） | **PASS** |
| `FONT-04` | 分配动态图集 | 2 页 `128×128` `R8Unorm` Shelf-Skyline + 1px Padding 装箱；脏矩形局部上传 `2,695 B < 16,384 B` 整页 | 双页均携带未完成 GPU 提交令牌时满载禁止淘汰在途页（`pagesEvicted==0`, `inflight_blocked=1`），返回占位且不破坏在途像素 | **PASS** |
| `FONT-05` | 淘汰旧页 | 轮换 6 屏不同中文字集（累计 > 2 页 `128×128`）触发空闲 LRU 页淘汰（`evicted=3`），递增 `pageGeneration` 与 RmlUi `GetVersion()`（`font_ver=4`）并触发文本几何重建 | 回到首屏文本后零永久缺字（`return_missing=0`），驻留页数保持 `<= 2` | **PASS** |
| `FONT-06` | 适配输入法与主题 | `#name_field` 聚焦后 `ImeSetComposition("wanjia")` 与已提交值 `"玩家"` 严格分离（`ime_separated=1`）；提交后合并为 `"玩家一"` | 注入损坏主题 RCSS 切换失败时完整保留输入框已提交值、预编辑文本与焦点（`failed_theme_preserved=1`）；合法暗色主题切换后继续保留 | **PASS** |
| `MODEL-01` | 反射字段绑定 | `Rml::DataModel` `"player"` 绑定 `score/hp/alive/score_label`，字段变更刷新 DOM 文本与 `data-if="!alive"` 显隐（`bound_refreshed=1`） | 写入未注册字段 `"mana_missing"` 明确返回 `ErrorCode::NotFound` 拒绝（`unregistered_rejected=1`） | **PASS** |
| `MODEL-02` | 映射上行事件 | 点击 `data-event-click="restart_game(42)"` 复制类型化参数（`Int64=42`）、`worldKey/targetTick/entityRef` 入 `Stage::First` 队列（`stage_first=1`） | 同步（tick 12）重复/重入触发两次点击去重后仅投递 1 次（`dedup_dropped=1`）；下一 tick 13 正常再次投递 | **PASS** |
| `MODEL-03` | 暴露脚本控件句柄 | 代际 `UiElementHandle` 查找 `#title` 并修改/回读文本成功（`handle_mutate=1`） | 关闭文档后所有旧元素句柄与文档句柄立即返回 `ErrorCode::StaleLease` 拒绝（`stale_after_close_rejected=1`） | **PASS** |
| `MODEL-04` | 枚举可观察 DOM | `CaptureDomSnapshot` 输出 `layout_ver=1`、可见节点（`visible=2`）、隐藏节点（`display:none` / `visibility:hidden`）与精确屏幕命中盒 | 点击 `visibility:hidden` 与 `display:none` 区域均被拒绝且零事件发出（`hidden_rejected=1`）；点击可见按钮正常触发 | **PASS** |
| `HUD-01` | 验证暂停菜单 | 中英混排 HUD 运行至 `pause_tick=60` 暂停，连续跑 `120` 个零步帧期间仿真严格冻结在 60、菜单内切换音效开关即时响应（`sfx_toggles=1`） | 点击“继续游戏”关闭暂停菜单后仿真精确从 `resumed_tick=61` 恢复 | **PASS** |
| `HUD-02` | 复核按键捕获 | 跨越暂停/恢复期间持续按住的方向键在恢复首步被抑制，直到松开再按下才产生新边沿（`key_release_required=1`） | 暂停模态开启期间点击模态遮罩空白区由 UI 拦截，零穿透至玩法层（`modal_click_through=0`） | **PASS** |

## 5. 明确未覆盖范围与诚实边界（`HUD-03`）

以下范围在本轮桌面/Node Headless 环境中**未覆盖**，不作外推：
- **`HUD-03`（微信真机复测图集与旋转）**：需要物理微信小游戏宿主设备验证真实屏幕方向旋转、高 DPI 真实 Canvas 2D 中文字形光栅化像素与旧布局释放防误触；当前环境无微信真机，已留待真机验收队列。
- **真实 GPU 像素回读**：本轮使用 `rhi::NullDevice` 与 `Graphics2D` 验证几何提交、裁剪栈零泄漏、延迟销毁与设备 epoch 重建，未覆盖 Vulkan 1.3 / WebGL2 帧缓冲逐像素回读。
