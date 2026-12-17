# 工业化 UI 窗口栈生命周期与交互状态机验证记录 (`tests/ui_window_stack/`)

本记录对应 `TASK-009-08 / C16-01`（`docs/ui.md` §3、§5.2，`DATA-04`、`FIX-05`、`REC-12`），涵盖 5 组正式窗口生命周期状态转移（空闲 → 准备 → 活动 → 关闭中 → 空闲 与 活动 → 活动）、C14-01 输入/按键/单捕获与绝对定位裁剪边界契约、C13-01/C15-01 多消费者受检语言事务与无失败提交、以及浅栈/满栈成本与默认 64 KiB WASM 栈验证。基于真实链接 **`nova_ui`（锁定无补丁 RmlUi 6.1）+ `nova_localization`** 的 Emscripten WASM32 三档（Release / ASan / UBSan）实测归档（按 ADR-0021 已退场 Native Windows MinGW）。

## 1. 变更范围与边界

| 项目 | 记录值 |
| --- | --- |
| 日期 / 隔离输出目录 | 2026-12-16 / `C:/AA/.temp/NovaEngine/c16-window-stack/ws` |
| 严格写入范围 | `engine/ui/window_stack/ui_window_stack.{hpp,cpp}`、`tests/ui_window_stack/{CMakeLists.txt,test_ui_window_stack.cpp,c16_suites.hpp,verify.py,evidence.md}` |
| 未触碰边界 | `engine/ui/{rmlui_bridge.cpp,ui_system.hpp,ui_dom.hpp,glyph_atlas.*,web_canvas_glyph.cpp}`、`engine/ui/internal/`、`engine/runtime_2d/*`、`engine/input/*`、`templates/web/*`、`specs/*`、`docs/HANDOFF.md` |
| 锁定第三方依赖 | `RmlUi 6.1` (`C:/AA/.temp/NovaEngine/deps/rmlui-58c75153`，零本地补丁；`RMLUI_FONT_ENGINE=none`, `SVG=OFF`, `LOTTIE=OFF`, `THIRDPARTY_CONTAINERS=OFF`, `BUILD_SHARED_LIBS=OFF`) |

## 2. 工具链环境与复现命令

- **工具链根**：`NOVA_TOOLCHAIN_ROOT=C:/AA/.temp/NovaEngine/TASK-008-03/toolchain`，已剥离 `w64devkit/bin` PATH，独立 `EM_CACHE=C:/AA/.temp/NovaEngine/c16-window-stack/em_cache`，Python 3.11 `-B`（`PYTHONDONTWRITEBYTECODE=1`，0 `__pycache__`）。
- **编译器与运行时**：Emscripten `emcc 3.1.41-git (71634e036d20209a5d81c2b2171e145b44de1e12)` + Node `v26.8.1`。
- **默认 WASM 栈**：已从 `tests/ui_window_stack/CMakeLists.txt` 移除 `-sSTACK_SIZE=1048576`，三档均在默认 **65,536 字节（64 KiB）** 栈下实测通过（Release 与 UBSan 同时开启 `-sSTACK_OVERFLOW_CHECK=2`）。
- **ADR-0012 与纯度**：自有目标采用 `-std=c++20 -Wall -Wextra -Werror -fno-exceptions -fno-rtti -ffp-contract=off`；`ui_window_stack.hpp`、`ui.hpp` 及测试驱动在无 RmlUi 路径下独立 `-fsyntax-only -H` 编译通过，0 RmlUi / 0 禁用 STL 泄漏。

### 复现命令（在仓库根目录执行）

```powershell
$env:PATH = (($env:PATH -split ';' | Where-Object { $_ -notmatch 'w64devkit[\\/]bin' }) -join ';')
$env:NOVA_TOOLCHAIN_ROOT = 'C:/AA/.temp/NovaEngine/TASK-008-03/toolchain'
$env:EM_CACHE = 'C:/AA/.temp/NovaEngine/c16-window-stack/em_cache'
$env:PYTHONDONTWRITEBYTECODE = '1'
python -B tests/ui_window_stack/verify.py --output C:/AA/.temp/NovaEngine/c16-window-stack/ws
python -B scripts/check_docs.py
python -B -m unittest discover -s scripts -p "test_*.py"
```

## 3. Emscripten WASM32 三档实测矩阵与跨档一致性审计

| 目标 | 编译器 / Sanitizer | WASM 栈字节 | 链接图大小 | `librmlui.a` 符号行（0 禁用项） | 用例与断言 | 堆分配 / 泄漏 | 规范总指纹 (`overall_fp`) | 判定 |
| --- | --- | ---: | ---: | --- | --- | --- | --- | --- |
| `wasm` | `em++ 3.1.41` (`-O2`, `STACK_OVERFLOW_CHECK=2`) | `65,536` | `15,207,777 B` | `61,757`（0 FreeType/SVG/Lottie） | `13/13`, `2,987` checks, `0` fail | `7166/7166`, `leaks=0` | `4e8ea2bea6afb5f2` | **PASS** |
| `wasm_asan` | `em++ 3.1.41` (`-fsanitize=address -fno-sanitize-recover=all -O1`) | `65,536` | `16,875,921 B` | `80,000`（0 FreeType/SVG/Lottie） | `13/13`, `2,987` checks, `0` fail | `7166/7166`, `leaks=0` | `4e8ea2bea6afb5f2` | **PASS** |
| `wasm_ubsan` | `em++ 3.1.41` (`-fsanitize=undefined -fno-sanitize=vptr -fno-sanitize-recover=all -O1`, `STACK_OVERFLOW_CHECK=2`) | `65,536` | `31,661,465 B` | `267,268`（0 FreeType/SVG/Lottie） | `13/13`, `2,987` checks, `0` fail | `7166/7166`, `leaks=0` | `4e8ea2bea6afb5f2` | **PASS** |

- **三档规范输出一致性**：`wasm == wasm_asan == wasm_ubsan` **100% 逐位一致**（`crossTargetParity=true`），既有 `WSTACK-01..09` 全部指纹与历史基线逐位一致。

## 4. 逐项实测结果（`WSTACK-01..13`，13/13 通过）

| 套件 | 覆盖场景与负例 | 关键实测指标 | 指纹 (`fp`) | 状态 |
| --- | --- | --- | --- | --- |
| `WSTACK-01` | 商业 4 层栈（`hud` → `inventory` → `item_detail` → `confirm_dialog` Modal）、`Exclusive` 隐显、中层关闭与旧句柄 `StaleLease`、重复/空 ID/缺失文件/坏 RCSS 负例 | `layers=4`, `middle_close=1`, `exclusive_hide_restore=1` | `35ba3eeb4ed3a423` | **PASS** |
| `WSTACK-02` | 焦点栈保存/恢复、模态下层禁窃取焦点、删除原焦点回退至首可聚焦节点与窗口根 | `saved_restore=1`, `destroyed_fallback_node=1`, `destroyed_fallback_root=1` | `97be00c0ad45945f` | **PASS** |
| `WSTACK-03` | Overlay 透传、Modal 指针/按键/返回防穿透、跨模态持键抑制、Push/失焦/拖离取消捕获 | `modal_penetration=0`, `key_penetration=0`, `back_penetration=0`, `capture_cancel=1` | `5e1d13043909b0c6` | **PASS** |
| `WSTACK-04` | 真实 `nova_localization` 热切语言与样式、第 4 窗缺档/第 3 窗坏 RCSS/第 2 消费者失败完整回滚 | `atomic_switch=2`, `rollback_doc=1`, `rollback_rcss=1`, `rollback_2nd_consumer=1` | `0362923ce0f354f5` | **PASS** |
| `WSTACK-05` | 连续 **50 轮** 4 层商业 UI 开关/渲染/提交围栏/样式热切（补齐 C15-01 换语后二次提交围栏） | `rounds=50`, `live_docs=0`, `active_geo=0`, `geo_compiled=1485 == geo_released=1485`, `heap_drift=0`, `heap_leaks=0` | `5fbc7d4999c24c79` | **PASS** |
| `WSTACK-06` | `DestroyContext` 销毁上下文后零 UAF（ASan 验证 `ClearWindowSlotToIdle` 安全守卫）；语言候选期间关窗先失效候选与 `Shutdown()` 零泄漏回收 | `stale_ctx_safe=1`, `pending_refresh_teardown=1`, `leaks=0` | `d25f2fdbab74ca67` | **PASS** |
| `WSTACK-07` | 逐窗口 DOM 快照（`CaptureWindowDomSnapshot`）与 `closeOnBackdropClick=true` 遮罩关窗零穿透 | `dom_snapshot_per_window=1`, `backdrop_dismiss_no_penetration=1` | `d132bf028e5029e2` | **PASS** |
| `WSTACK-08` | 同帧多文档新增字形触发 `ReleaseTexture` 延迟至 GPU 提交完成后安全回收 | `same_frame_tex_deferred=1`, `reclaimed=1`, `live_tex_shutdown=0`, `live_buf_shutdown=0` | `392209f14dea4c24` | **PASS** |
| `WSTACK-09` | 共享 `uiCtx` 上基础 HUD 与窗口栈共存、弹栈/中层关闭/非活动文档关闭句柄安全 | `shared_ctx_pop_restores_hud=1`, `non_active_close_preserves_top=1`, `stale_closed_rejected=1` | `ecfbbf8f33b47190` | **PASS** |
| `WSTACK-10` | **C16-01 状态机**：`空闲→准备→活动→关闭中→空闲`、准备候选零输入/保旧焦点、4 元组迟到回调拒载、关闭中保屏障/重复返回单消费、关闭中同名重开排队、超时/取消/正常仅一次清理、中层异步关闭不抢顶层焦点、满 32 层与满 16 待处理队列拒载保栈 | `state_machine=5`, `async_reopen=1`, `stale_reject=1`, `cap_guard=1` | `a71ca7b3d18ffe62` | **PASS** |
| `WSTACK-11` | **C14-01 输入与裁剪契约**：背景按下后弹窗不关遮罩、次键不关窗且不破主键捕获、单捕获期间第二指针禁接管、拖出移回永久撤单击、同深度关窗重开/旋转/换世界旧 Up 拒载与恢复首击单次、绝对定位越过裁剪右边界（`clipRight=240`）裁剪外既无 GPU Scissor 像素也无命中、自顶向下单次返回最多关一层 | `bg_modal=1`, `sec_btn=1`, `ptr2_block=1`, `drag_revoke=1`, `clip_right=1` | `616c276c7deadf46` | **PASS** |
| `WSTACK-12` | **C13/C15/C16 三消费者受检事务**：真实 `LocalizationServer` + C15 `UiLocaleConsumer` + C16 `UiWindowStackLocaleConsumer` + 第 3 消费者 `ValidateBeforeCommit` 拒载与 `3→2→1` 逆序回滚；无失败 `CommitValidatedLocaleRefreshNoFail`；`IsHitTarget` 拒发隐藏（非空矩形）与被遮挡候选按钮；滚动偏移与 IME 预编辑保留；切换中途关窗/失焦先失效候选并拒迟到提交 | `checked_3consumer=1`, `rollback_321=1`, `hit_reject=2`, `scroll_ime=1`, `mid_close_blur=1` | `ccfa6c3108215fc2` | **PASS** |
| `WSTACK-13` | **浅栈（4 层）与满栈（32 层）成本对照**：静止栈 200 帧路由零文档重建、零全树扫描、零屏障重算、零堆分配；排空后活跃文档/订阅/待处理请求/在途候选归零且窗口栈堆回到预热基线 | `steady_rebuilds=0`, `steady_scans=0`, `steady_allocs=0`, `peak_docs=32`, `peak_subs=32`, `drain_baseline=1` | `4671ff2f31b14e01` | **PASS** |

## 5. 浅栈 vs 满栈成本实测（WASM Release `-O2`，Node v26.8.1）

| 指标 | 浅栈（4 层） | 满栈（32 层） | 说明 |
| --- | ---: | ---: | --- |
| 开窗与首次布局总耗时 | `10,109.70 µs`（`2,527.4 µs/层`） | `139,654.40 µs`（`4,364.2 µs/层`） | 含 RML 解析、样式绑定与布局 |
| 静止帧路由均值（Move + Key + HitTest） | `28.44 µs/帧` | `26.12 µs/帧` | 模态屏障缓存 O(1) 截断，满栈不退化 |
| 关窗与焦点恢复总耗时 | `1,314.60 µs`（`328.7 µs/层`） | `23,335.10 µs`（`729.2 µs/层`） | 逐层弹栈与焦点链恢复 |
| 静止 200 帧文档重建 / 全树扫描 / 屏障重算 / 堆分配 | `0 / 0 / 0 / 0` | `0 / 0 / 0 / 0` | 稳态零冗余开销 |
| 活跃文档 / 订阅 / 待处理 / 在途峰值 | `4 / 4 / 1 / 0` | `32 / 32 / 1 / 0` | `WSTACK-10` 另测 `pendingRequests=32` 满队列上限 |
| 排空后窗口栈堆字节（预热基线 → 排空后） | `94,080 B` → `94,080 B` | `94,080 B` → `94,080 B` | 精确回到预热基线，关闭后 `leaks=0` |

## 6. 诚实范围与 Sanitizer 边界说明

- **UBSan 编译期边界说明**：自有代码启用 `-fno-rtti` 而锁定第三方 `rmlui_core` 使用 RTTI，因此 `wasm_ubsan` 统一关闭 `-fno-sanitize=vptr`；锁定无补丁 RmlUi 6.1 `Variant.inl:59` 在 32 位 wasm32 上存在 4 字节对齐强转，仅对 `rmlui_core` 及 `rmlui_bridge.cpp` 精确加注 `-fno-sanitize=alignment`，`ui_window_stack.cpp`、`test_ui_window_stack.cpp`、`c16_suites.hpp`、`nova_localization` 与 `nova_foundation` 保持包含 `alignment` 在内的完整 UBSan 校验且 0 报错。
- **未覆盖范围**：本套件在 Headless `rhi::NullDevice` + `Graphics2D` 下验证，未覆盖移动浏览器真实触屏/多指/软键盘/前后台切换与 Android 真机端到端回归，以及 `Runtime2D` 正式装配联调（已交付 C22-03 接口与步骤清单）。
