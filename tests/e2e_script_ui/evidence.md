# 跨子系统端到端集成验证：真实 daScript 0.6.6 + Reflection ClassDB + Localization + RmlUi 6.1 数据模型与会话中热重载（`tests/e2e_script_ui/`）

2026-12-15 · `e2e-suite-4` · 父仓库基线 `339b0396f23a4b65b6634369a35c7524168d9f9b`。对照 [C++ 编码规范](../../docs/engineering/CPP_STYLE.md)、[ADR-0012](../../docs/adr/0012-stl-boundary.md)、[真实 daScript 热重载证据](../reload_dascript/evidence.md)、[RmlUi UI 证据](../ui/evidence.md)、[反射证据](../../engine/reflection/evidence.md) 与 [本地化证据](../../engine/localization/evidence.md)。

- **写入范围**：严格限定在新建目录 `tests/e2e_script_ui/` 共 12 个文件（`CMakeLists.txt`、`e2e_script_host.hpp`、`e2e_script_host.cpp`、`test_e2e_script_ui.cpp`、`verify.py`、`evidence.md` 与 `scripts/` 下 6 份真实 `.das` 源码）；零改动目录外任何文件。
- **隔离构建目录**：全部临时构建、日志、链接图与 `summary.json` 位于仓库外 `C:/AA/.temp/NovaEngine/e2e-suite-4/`（`verify.py` 支持任意仓外 `--output <dir>` 隔离复跑）。

## 1. 复现命令与实测环境

在 `c:/AA/tools/GameEngine` 下执行（退出码均为 `0`）：

```powershell
python -B tests/e2e_script_ui/verify.py --output C:/AA/.temp/NovaEngine/e2e-suite-4
python -B scripts/check_docs.py
python -B -m unittest discover -s scripts -p "test_*.py"
```

| 组件 / 依赖 | 实测版本 / 锁定提交 |
| --- | --- |
| 工具链根目录 | `C:/AA/.temp/NovaEngine/TASK-008-03/toolchain`（`NOVA_TOOLCHAIN_ROOT`） |
| Native x64 编译器 | `g++.exe (GCC) 15.1.0` |
| Emscripten wasm32 编译器 | `emcc 3.1.41-git (71634e036d20209a5d81c2b2171e145b44de1e12)` + Node `v26.8.1` |
| 构建与脚本工具 | CMake `3.27.0-rc4` / Ninja / Python `3.11.0` |
| 真实 daScript 解释器 | `0.6.6`，锁定提交 `886801f9d006a878deb83de86f73f02545459338`（工作树干净，双端静态库 SHA-256 核验通过） |
| 真实 RmlUi 运行时 | `6.1`，锁定提交 `58c751531f4c1a1eb2dc56f409b8e8a323a0c9ad`（工作树干净，0 补丁，`FONT_ENGINE=none`/`SVG=OFF`/`LOTTIE=OFF`/`THIRDPARTY_CONTAINERS=OFF`） |

## 2. 架构与真实多子系统串联链路（零 Mock）

本套件在**同一可执行进程**内真正静态链接并串联以下引擎子系统：
1. **真实 daScript 0.6.6 编译器与虚拟机**：复用既有 [私有桥](../../engine/modules/dascript/reload/dascript_reload.cpp)（单独以隔离供应商标志编译为 `bridge.o`）与双端经校验的 `libnova_das_full.a`、`libnova_das_uriparser.a`；运行时从磁盘（Native）或 `--embed-file scripts@scripts`（wasm32）加载并现场编译 6 份真实 `.das` 文件。
2. **事务性热重载层（`nova_script_reload`）**：`ReloadSession`、`DependencyGraph`（模块 `1 -> 2` 依赖闭包覆盖 `kHudProgramId=11` 与 `kPeerProgramId=22`）、`CallLease` 排空、`BeginTick`/`EndTick` 边界约束、按 64 位 `stableFieldId` 迁移状态与旧回调订阅 ID 撤销。
3. **反射元数据中心（`nova_reflection`）**：注册 `EnumInfo`（`HudActionMode`: `PanicProbe=-1`/`Normal=1`/`Boost=2`）与 `TypeInfo`（`HudController`，含 6 项与 `.das` 字段 ID 精确对齐的 `PropertyInfo`、带枚举参数校验的 `MethodInfo::DispatchHudClick`（`VariantCall` + `PtrCall` 双路径）与 `SignalInfo::OnHudUpdated`），冻结 `ClassDB` 并导出规范化 API Schema JSON（`3,689 B`，FNV-1a64 `396cc0c2aa335480`）。上行 UI 事件经 `ClassDB` 校验枚举并驱动 `.das` 执行，下行状态经 `ClassDB` `PropertyInfo::getter` 读取并校验类型后投影至 UI。
4. **本地化运行时（`nova_localization`）**：`LocalizationServer` 加载 `en-US`（CSV）、`zh-Hans-CN`（CSV）、`ja-JP`（JSON）、`ar-SA`（JSON，RTL + BiDi 隔离符）与回退图（`zh-Hans-CN/ja-JP/ar-SA -> en-US`），通过真实 `UiLocaleConsumer : public ILocaleConsumer` 事务接入 UI 数据模型，并联动 `LocalePointerGate` 与偏好持久化校验和恢复。
5. **真实 RmlUi 6.1 UI 运行时与渲染管线（`nova_ui` + `nova_renderer_2d` + `nova_rhi`）**：绑定 `UiSystem`、`rhi::NullDevice`、`render::Graphics2D`、`DesktopGlyphRasterizer` 与 `DynamicGlyphAtlas`，驱动 `data-model="hud"`、`data-if="!alive"`、`data-event-click`、`UiDomSnapshot` 命中测试、同帧事件去重、输入框 `#note_input` 焦点与 IME 预编辑分离、主题 RCSS 切换、HiDPI 2x 缩放及 `DeferredDeletionQueue` 延迟回收。
6. **编译单元边界**：由于 `engine/scene/world/entity.hpp` 与 `engine/reflection/value/value_types.hpp` 分别定义了不同布局的 `nova::EntityRef`，本套件将 Reflection + ReloadSession + daScript 封装在纯 Foundation 接口 [e2e_script_host.hpp](e2e_script_host.hpp) 之后的独立翻译单元 [e2e_script_host.cpp](e2e_script_host.cpp)，而 [test_e2e_script_ui.cpp](test_e2e_script_ui.cpp) 仅包含 `e2e_script_host.hpp`、`ui.hpp`、`renderer2d.hpp`、`localization.hpp`；双端链接图与符号表验证零冲突。

## 3. 双端确定性实测与零泄漏总览

| 目标 | 编译器 / 宿主 | 总检查数 | 失败 | Foundation 泄漏 | 全局 FNV-1a64 指纹 | 产物大小 / SHA-256 | 链接图大小 |
| --- | --- | ---: | ---: | ---: | --- | --- | ---: |
| `native` (Windows x64) | `g++.exe (GCC) 15.1.0` | `486` | `0` | `0`（`active=0 bytes=0`） | `081c63e9eb7501cd` | `180,756,683 B`<br>`298a602ac671d9bead5553273796bbd2c86579af80a681b548c11e21f75c3c0e` | `239,214,904 B` |
| `wasm` (Emscripten wasm32) | `emcc 3.1.41-git` / Node `v26.8.1` | `486` | `0` | `0`（`active=0 bytes=0`） | `081c63e9eb7501cd` | `28,058,266 B`<br>`efaf77160113ec056698a2232e024e2cd9c7a373b28bd28a0e9932b61d7d1c61` | `68,684,212 B` |

**双端一致性**：Native x64 与 Emscripten wasm32 规范化标准输出 7 行逐字节 100% 一致（`parity=true`）。

## 4. 逐场景端到端覆盖明细（6/6 通过）

| 场景 | 串联闭环与正反例实测 | 实测输出摘要 | 状态 |
| --- | --- | --- | --- |
| `E2E-01` | 注册 `ClassDB` 枚举/类型/6 属性/方法/信号并导出规范化 Schema JSON；编译加载真实 [hud_v1.das](scripts/hud_v1.das)（含 `1->2` 闭包）；构建 4 语种 CSV/JSON 本地化表与 `UiLocaleConsumer`；加载 RML + `light.rcss` 验证首排前输入门控、首排后 DOM 初始文本（`Nova HUD (1)` / `Score: 0 (0 clicks)`）与 `Graphics2D` 渲染（`ClipStackDepth()==0`）。 | `schema_hash=396cc0c2aa335480 schema_bytes=3689 props=6 draws=13` | **PASS** |
| `E2E-02` | RmlUi 点击 `#btn_click` 两次验证同步去重（`dedup=1`）；经 `ClassDB::CallVariantByName` 注入非法枚举 `999` 被 `InvalidArgument` 拦截且不触达脚本；合法 `HudActionMode::Normal` 经 `ClassDB` 派发至 `ReloadSession::DispatchCallback` 执行 `hud_v1.das`（`score=10, hp=85`）；通过 `ClassDB` 属性读取器投影、CLDR 复数格式化（`1 click`）并刷新 DOM；拒绝未注册 UI 字段 `missing_field`（`NotFound`）。 | `dedup=1 enum_rejected=1 v1_score=10 hp=85 signals=1` | **PASS** |
| `E2E-03` | 聚焦 `#note_input` 并开启 IME 预编辑 `"shuru"`（已提交值 `"玩家"`）；先后验证闭包坏签名 [hud_v4_bad_sig.das](scripts/hud_v4_bad_sig.das) 绑定回滚、取消待提交批次、`CallLease` 在途排空拒绝、待提交期写入阻断、tick 内提交拒绝与错误 tick 边界拒绝；在 tick 边界 2 原子提交 [hud_v2.das](scripts/hud_v2.das)（跨低 32 位相同 64 位字段 `4294967303` 与重排声明，迁移 `preserved=6 added=4`，撤销旧订阅 ID）；刷新 DataModel 后**确认 UI 焦点 `#note_input`、IME 预编辑 `"shuru"` 与已提交值 `"玩家"` 100% 保留**；新点击经 `InvokePtrCall` 执行 v2 逻辑 `score=10->35`。 | `reload=1->2 preserved=6 added=4 revoked=1 focus_preserved=1 ime_preserved=1 score=10->35` | **PASS** |
| `E2E-04` | 会话中注入 5 类真实故障并验证恢复且全程保焦：① 真实语法错误 [hud_v3_syntax.das](scripts/hud_v3_syntax.das) 报含路径与行号的 `CompileFailed`；② 类型不兼容 [hud_v5_incompat.das](scripts/hud_v5_incompat.das)（`Int64->Bool` 字段 7）触发多实例迁移原子回滚；③ 点击 `#btn_panic` 触发真实 daScript `panic("discard ui click draft")`，脏草稿（`+999`）被丢弃且重启上下文后下次点击恢复 `35->60`；④ 畸形主题 RCSS 被拒保 IME，随后提交 `"一号"` 成 `"玩家一号"` 并成功切换 `dark.rcss`；⑤ 注入 `UiLocaleConsumer` 失败回滚保按压与原语种，随后切换 `zh-Hans-CN`（校验 `LocalePointerGate` 取消旧按压、`en-US` 回退键与中文 DOM）、`ja-JP`、`ar-SA`（RTL）及偏好校验和篡改回退与恢复。 | `syntax_rej=1 incompat_rej=1 panic_rollback=1 locale_rollback=1 pref_restore=1 focus_preserved=1` | **PASS** |
| `E2E-05` | 通过 `HudActionMode::Boost` 将 HP 降至 `0` 验证 `data-if="!alive"` 显示 `GAME OVER`；保焦状态下执行二次热重载 `v2 ->` [hud_v6_heal.das](scripts/hud_v6_heal.das)（新增 `shield` 布尔字段，版本 `2->3`）；点击回血 `HP 0->25` 复活并隐藏 `GAME OVER`；切换 HiDPI `960x540@2x` 并提交真实 `rhi::CommandEncoder` 在途令牌；关闭文档后旧 `UiElementHandle` 返回 `StaleLease`，完成 GPU 提交后 `CollectDeferredDeletions` 回收 `26` 个延迟几何，析构后 `HeapAllocator` 零泄漏。 | `reload=2->3 alive=0->1 score=135 shield=1 hidpi=2x stale_rej=1 deferred_reclaimed=26` | **PASS** |
| `E2E-06` | 独立 `HeapAllocator` 作用域内连续执行 **12 轮**真实 `.das` 交替热重载（`v1/v2/v6_heal`，版本 `1->13`）+ 每轮真实 UI 点击经反射（交替 `VariantCall`/`PtrCall`）驱动脚本 + 4 语种轮换 + `Graphics2D` 渲染 + 延迟删除回收；每轮均验证焦点 `#note_input`、IME 预编辑 `"endure"` 与分数单调递增（`final_score=260`）；卸载后核算 `active=0 bytes=0`。 | `rounds=12 final_version=13 final_score=260 locale_switches=12 active=0 bytes=0` | **PASS** |

## 5. ADR-0012 零 STL、依赖审计与仓级门禁

- **源码静态审计**：`tests/e2e_script_ui/{e2e_script_host.hpp,e2e_script_host.cpp,test_e2e_script_ui.cpp}` 通过 `scripts/check_docs.py::cpp_violations`（0 违规），0 处 `std::`、0 处 `daScript/` 或 `RmlUi/` 包含；`e2e_script_host.hpp` 双端 `-H -fsyntax-only` 独立编译零供应商/STL 头泄漏。
- **编译与符号隔离**：`compile_commands.json` 核验自有测试翻译单元全部携带 `-fno-exceptions -fno-rtti` 且不含 `dascript-886801f9` / `rmlui-58c75153` 头路径；`nm -C` / `llvm-nm -C` 核验 `libnova_e2e_script_host.a` 与 `test_e2e_script_ui.cpp.obj` 零 `das::`、`Rml::` 及 STL 容器符号。
- **链接图与 ABI 导入**：双端 `nova_e2e_script_ui.map` 均确认真实链入 `libnova_das_full.a`、`compileDaScript`、`bridge.o`、`libnova_script_reload.a`、`libnova_reflection.a`、`libnova_localization.a`、`libnova_ui.a` 与 `librmlui`，且零命中 FreeType / LunaSVG / rlottie；Native PE 仅导入 `dbghelp.dll`、`KERNEL32.dll`、`msvcrt.dll`、`SHELL32.dll`（零 `libstdc++` 动态依赖）；WASM 仅导入 35 项 `env`/`wasi_snapshot_preview1` 函数。
- **仓级门禁**：`python -B scripts/check_docs.py` 与 `python -B -m unittest discover -s scripts -p "test_*.py"` 全部退出 `0`，仓库内零残余 `__pycache__`/`*.pyc`/`debug.log`。

## 6. 诚实边界声明

- 本套件采用 `rhi::NullDevice` + `render::Graphics2D` Headless 渲染与 Node wasm32 宿主，覆盖脚本解释器编译执行、反射派发、本地化与 RmlUi DOM/布局/几何提交全链路；未覆盖真机 Vulkan/WebGL2 帧缓冲像素回读与 daScript 发布态 AOT 编译。
- `HeapAllocator` 精确核算全部 Nova Foundation 托管内存（双端均 `active=0 bytes=0`）；第三方供应商（daScript / RmlUi）内部分配由各自生命周期接口（`das::Module::Shutdown()`、`Rml::Shutdown()`）释放，不计入 Foundation 统计。
