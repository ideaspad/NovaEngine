# CORE-19 公共头与依赖隔离证据记录

参照[证据模板](../../docs/templates/EVIDENCE.md)、[验收矩阵 CORE-19](../../docs/engineering/CORE_ACCEPTANCE.md#core-19)、[完成标准](../../docs/engineering/DEFINITION_OF_DONE.md)、[C++ 编码规范 §7](../../docs/engineering/CPP_STYLE.md)、[ADR-0012](../../docs/adr/0012-stl-boundary.md) 与[第三方边界](../../docs/third-party.md)。

## 1. 任务与预登记

| 项目 | 登记内容 |
| --- | --- |
| 归属 | 领域 26（Testing 与 CI）· 主责 `CORE-19` / `C26-01` / `TASK-009-11` · 关联 `C01-01`、`C21-01`、`ADR-0012`、`ADR-0013`、`ADR-0024`、`PRD-004`、`PRD-006`、`FR-002-03`、`TEST-002-03` · 登记号 `7ec40b9c-a2ca-406b-9d93-fde2418fe34c` · 前次记录 [tests/abi_compat/evidence.md](../../tests/abi_compat/evidence.md) |
| 验收范围 | **交付物**：[check_public_headers.py](../../tests/abi_compat/check_public_headers.py)、[test_check_public_headers.py](../../tests/abi_compat/test_check_public_headers.py)、本证据记录 `reports/core/CORE-19.md`（仅写入已认领的 `tests/abi_compat/` 与 `reports/core/CORE-19.md`；`ci/` 由历史 `high20-lead` 持有，仅只读运行未修改）。<br>**正式消费者**：独立零 STL 外部消费者（`minimal_headless_consumer.exe`、`minimal_core2d_consumer.exe`）、官方无头壳 `nova_headless.exe`、`nova_foundation_tests.exe`、`nova_abi_compat_tests.js`。<br>**目标等级**：CORE-19 工程回归与公共头/依赖隔离验收（不改变 25 领域 `L3` 与 `product_release_gate=BLOCKED`）。<br>**适用目标**：Windows x64 MSVC 19.44.35229（Release）、Emscripten 3.1.41 wasm32 / Node v26.13.0（Release + ASan + UBSan）、Python 3.14.6。<br>**排除范围**：Android/iOS 真机、硬件 GPU 后端实跑、操作系统动态库加载（`LoadLibrary`/`dlopen`）、独立作者盲测与产品放行审批。 |
| 预期 | **正常输入**：12 核心模块（`foundation`、`kernel`、`platform`、`scene`、`rendering/rhi`、`rendering/core`、`rendering/renderer_2d`、`rendering/shader`、`ui`、`vfx`、`diagnostics`、`runtime_2d`）及 2 个可选供应商桥模块（`modules/dascript`、`extension/spine`）全部 **214 份公共头**在无供应商包含路径下以 MSVC `/W4 /WX /GR- /EHs-c- /std:c++20 /permissive- /utf-8` 单头独编通过且 `/sourceDependencies` 0 STL/0 供应商/0 OS 头文件泄漏；最小消费者链接并运行通过，PE 导入表与 `.map` 0 窗口/GPU/UI/第三方库；`tests/abi_compat/verify.py` 三档 5/377 通过。<br>**失败/负例输入**：仓外合成含 `#include <vector>`、`std::string` 别名、`using namespace std;`、`std::unique_ptr`、非根 `engine/third_party/` 绕过、私有桥混用 `std::string` 以及编译器级 `<vector>` / `<windows.h>` 泄漏探针必须 100% 检出并拒载；ASan/UBSan 活体探针必须捕获越界读与有符号溢出。<br>**正例/恢复对照**：ADR-0012 允许的 `<cstdint>`、`<type_traits>`、`<utility>`、`<atomic>`、`<initializer_list>` 及根 `third_party/<pkg>/` 豁免下干净私有桥必须放行 0 违规；修正后有界拷贝通过 ASan 且 0 尾字节残留。 |
| 输入 | 基线修订 `bc8b5af`（`bc8b5af...`，工作树干净）；仓外输出根目录 `%TEMP%\nova-core-19\`；214 份公共头 + 25 份显式分离私有/后端头；9 项合成 STL/头泄漏负例与正例对照；`tests/abi_compat/` 全部 C99/C++20 用例。 |

---

## 2. 运行与复测总表

| 运行号 | 日期 / 执行者 | 构建与工具链 | 实际命令（仓外隔离） | 退出码 | 核心结果与原始材料 |
| --- | --- | --- | --- | ---: | --- |
| `core19-docs-01` | 2026-12-24 / `core-19` | Python 3.14.6（AMD64），基线 `bc8b5af` | `python -B scripts/check_docs.py` | `0` | `OK 211 documents, 7 PRDs, 32 ADRs, 7 specs, 45 requirements, 45 scenarios, 45 tasks, 12 experiments, 461 execution units`（0 断链、0 ADR-0012 STL 违规） |
| `core19-pyut-01` | 2026-12-24 / `core-19` | Python 3.14.6 | `python -B -m unittest discover -s scripts -p "test_*.py"`<br>`python -B -m unittest discover -s ci -p "test_*.py"`<br>`python -B -m unittest discover -s tests/abi_compat -p "test_*.py" -v` | `0` / `0` / `0` | `scripts` 122/122 OK（56.3s）；`ci` 45/45 OK（6.85s）；`tests/abi_compat` 新增 6/6 OK（0.015s） |
| `core19-abi-dotnet-fail` | 2026-12-24 / `core-19` | 默认 PATH 回落至 `.NET Emscripten 3.1.56` + CMake 4.5.1 + Ninja 1.13.2 + Node v26.13.0 | `python -B tests/abi_compat/verify.py --output %TEMP%\nova-core-19\abi_compat` | `1` | **保留首跑环境失败记录**：`wasm32_release` 5/377 PASS + 7/7 严格 C99 编译通过，但 `.NET` Emscripten 3.1.56 裁剪了 `system/lib/libc/musl` 与 `compiler-rt/lib/ubsan` 源码，导致 ASan/UBSan 探针与构建失败。 |
| `core19-abi-nv41-01` | 2026-12-24 / `core-19` | 官方隔离 SDK `C:\nv41sdk\env.ps1`（`emcc 3.1.41-git 71634e03`）+ CMake 4.5.1 + Ninja 1.13.2 + Node v26.13.0 | `. C:\nv41sdk\env.ps1; python -B tests/abi_compat/verify.py --output %TEMP%\nova-core-19\abi_compat_nv41` | `0` | **`RESULT PASS`**：7/7 严格 C99 编译通过；ASan LIVE 捕获 `heap-buffer-overflow`、UBSan LIVE 捕获 `signed integer overflow`；`wasm32_release` / `wasm32_asan` / `wasm32_ubsan` 三档均 **5 cases / 377 checks / 0 failures**，布局一致；摘要 `abi_compat_nv41\verification_summary.json` |
| `core19-empp-trace-01` | 2026-12-24 / `core-19` | `em++ 3.1.41-git`（`-std=c++20 -O2 -Wall -Wextra -Werror -fno-exceptions -fno-rtti -H`） | 对 `engine/runtime_2d/tests/purity_probe.cpp` 与 `engine/ui/ui.hpp` 无供应商路径执行 `-H` 追踪 | `0` / `0` | `runtime_2d/purity_probe.cpp`：444 追踪行、**0 禁用 STL/供应商/OS 头泄漏**；`engine/ui/ui.hpp`：386 追踪行、**0 RmlUi/STL 泄漏**；日志 `%TEMP%\nova-core-19\empp_header_trace\` |
| `core19-msvc-final-01` | 2026-12-24 / `core-19` | MSVC x64 `cl.exe 19.44.35229`（`D:\UnityBuildTools2022` `vcvars64.bat`）+ CMake 4.5.1 + Ninja 1.13.2 + `dumpbin` | `cmd /c '"D:\UnityBuildTools2022\VC\Auxiliary\Build\vcvars64.bat" >nul && python -B tests\abi_compat\check_public_headers.py --output "%TEMP%\nova-core-19\public_headers_final" --jobs 6'` | `0` | **`RESULT PASS`**（4 支柱全绿）：Pillar 1 **214/214** 公共头独编 0 泄漏（7.489s）；Pillar 2 98/98 构建 + 5 探针 + `check_foundation_links` + 2 外部最小消费者 + 3 产物 PE/MAP 审计全绿；Pillar 3 **9/9** 负例/正例控制通过；Pillar 4 **16/16** 桥接与溯源审计通过；摘要 `public_headers_final\core19_header_isolation_summary.json` |
| `core19-inv-01` | 2026-12-24 / `core-19` | Python 3.14.6（只读清单校验） | `python -B tests/final-review/verify.py --inventory-only --tier release --gate-mode engineering --output %TEMP%\nova-core-19\inventory_check` | `1` | 确认新增 `tests/abi_compat/check_public_headers.py` 与 `test_check_public_headers.py` **未增加任何 `uncategorized` 项**（唯一未分类项为基线 `bc8b5af` 既有 `tests/ai_probe/verify.py`，不在本任务写集内未修改）。 |

---

## 3. 四层分离核查结果（遵循 `CPP_STYLE.md §7` 与 `ADR-0012`）

### 3.1 公共头（Public Headers — 214/214 独编通过，0 泄漏）

在 **不传入任何供应商包含路径**（无 `RmlUi`、无 `daScript`、无 `Spine`、无 `VMA`、无 `Vulkan SDK`）的条件下，对每个公共 `.hpp` 生成仅含单行 `#include "<header>"` 的独立 `.cpp`，使用 MSVC x64 `/std:c++20 /permissive- /utf-8 /W4 /WX /GR- /EHs-c- /fp:precise /Zc:__cplusplus /sourceDependencies` 逐个编译并审计传递依赖闭包：

| 模块 | 公共头数 | MSVC 独编通过 | 传递头泄漏数 | 显式分离的私有/后端头（不作为公共契约暴露） |
| --- | ---: | ---: | ---: | --- |
| `engine/foundation` | 36 | 36/36 | 0 | 无 |
| `engine/kernel` | 3 | 3/3 | 0 | 无 |
| `engine/platform` | 5 | 5/5 | 0 | 无（`gles3_device.hpp` 与 `android_vulkan_surface.hpp` 亦无 GLES/Vulkan SDK 泄漏） |
| `engine/scene` | 16 | 16/16 | 0 | 无 |
| `engine/rendering/rhi` | 26 | 26/26 | 0 | 14 份 `backends/{d3d12,metal,null,vulkan,webgl2}/*.hpp`；另实测 `rhi.hpp` 在 `/DNOVA_SHIPPING=1` 下 `null_device_excluded=true`（exit 0） |
| `engine/rendering/core` | 7 | 7/7 | 0 | 无 |
| `engine/rendering/renderer_2d` | 18 | 18/18 | 0 | 无（含 `geometry/*.hpp` 6 份） |
| `engine/rendering/shader` | 10 | 10/10 | 0 | 无 |
| `engine/ui` | 5 | 5/5 | 0 | 4 份私有头：`rmlui_bridge_private.h`、`presentation_rmlui_element.h`、`internal/ui_window_stack_bridge.hpp`、`internal/win32_glyph.hpp`（严格零 RmlUi 泄漏至 `*.hpp`） |
| `engine/vfx` | 23 | 23/23 | 0 | 无（含 `data/`、`analytic/`、`compute/`） |
| `engine/diagnostics` | 7 | 7/7 | 0 | 无 |
| `engine/runtime_2d` | 49 | 49/49 | 0 | 6 份内部/生成头：`runtime_app_internal.hpp`、`internal/host_frame_wait.hpp`、`presentation/ui_slot/live_{ui,visual}_slot.hpp`、`shaders/generated/{vulkan,webgl2}/runtime2d_shaders.hpp` |
| `engine/modules/dascript`（可选脚本桥公共头） | 4 | 4/4 | 0 | 无（含 `dascript_language.hpp`、`dascript_diagnostics.hpp`、`dascript_runtime_lease.hpp`、`reload/dascript_reload.hpp`；0 `daScript/` SDK 泄漏） |
| `engine/extension/spine`（可选角色桥公共头） | 5 | 5/5 | 0 | 1 份私有头：`private/spine_vendor_42_admission.hpp`（0 `spine/spine.h` SDK 泄漏） |
| **合计（14 模块）** | **214** | **214/214** | **0** | **25 份私有/后端头已显式隔离** |

跨编译器对照：`em++ 3.1.41 -H` 追踪 `engine/runtime_2d/tests/purity_probe.cpp`（444 行、0 泄漏）与 `engine/ui/ui.hpp`（386 行、0 RmlUi/STL 泄漏）结果一致。

### 3.2 自有目标（Own Targets）

- `scripts/check_docs.py` 全仓扫描自有 C++/头文件及文档代码块：**0 项 ADR-0012 STL 违规**。
- MSVC x64 Release 根工程构建（`-DNOVA_BUILD_HEADLESS=ON -DNOVA_BUILD_RENDERING=ON -DNOVA_BUILD_UI=OFF -DNOVA_BUILD_DASCRIPT=OFF -DNOVA_ENABLE_SPINE=OFF -DNOVA_BUILD_RHI_BACKENDS=OFF`）98/98 编译步骤全部退出 0，所有自有静态库均通过 `nova_apply_own_target_options` 私有附加 `/W4 /WX /GR- /EHs-c- /permissive- /utf-8 /fp:precise /Zc:__cplusplus`（无 `INTERFACE_COMPILE_OPTIONS` 污染消费者）。
- 实跑 MSVC 核心单测与纯度探针全部退出 0：
  - `nova_foundation_tests.exe`：55 cases / 7,496 checks / 0 failures；`cmake/check_foundation_links.py --platform windows` 返回 `RESULT PASS`（399,987 B `.map` 检核通过，SHA-256 `9029ef836caac03a02fecdc1e1aa81ce146fde2cfd9199aaf466dce41d867cd0`）。
  - `nova_headless_tests.exe`：`PASS groups=17`（workers=0 与 workers=3 并行排空均通过）。
  - `nova_rhi_purity_probe.exe`、`nova_render_core_purity_probe.exe`、`nova_renderer_2d_purity_probe.exe`：3/3 exit 0。

### 3.3 私有桥接（Private Bridges — 隔离边界面检查 6/6 通过）

| 私有桥目标 | 配置文件 | 供应商依赖与隔离机制 | 实测结论 |
| --- | --- | --- | --- |
| `nova_ui` | [engine/ui/CMakeLists.txt](../../engine/ui/CMakeLists.txt) | `target_link_libraries(nova_ui ... PRIVATE rmlui_core)`；RmlUi 头严格锁于 `rmlui_bridge_private.h`、`presentation_rmlui_element.h`、`internal/` 与 `rmlui_*.cpp` | PASS（5/5 公共头无 RmlUi 路径可编） |
| `nova_dascript` | [engine/modules/dascript/CMakeLists.txt](../../engine/modules/dascript/CMakeLists.txt) | `target_link_libraries(nova_dascript PRIVATE $<LINK_ONLY:nova_das_full> $<LINK_ONLY:nova_das_uriparser>)`；`DASCRIPT_DIR/include` 仅 `SYSTEM PRIVATE` | PASS（4/4 公共头无 daScript 路径可编） |
| `nova_spine_bridge` | [engine/extension/spine/CMakeLists.txt](../../engine/extension/spine/CMakeLists.txt) | `NOVA_ENABLE_SPINE` 默认 `OFF`（零编译零符号）；启用时 `target_link_libraries(nova_spine_bridge PRIVATE nova_spine_vendor_42)`，`<spine/spine.h>` 仅限 `private/spine_vendor_42_bridge.cpp` | PASS（5/5 公共头无 Spine 路径可编） |
| `nova_rhi_vulkan` | [engine/rendering/rhi/backends/vulkan/CMakeLists.txt](../../engine/rendering/rhi/backends/vulkan/CMakeLists.txt) | `target_include_directories(nova_rhi_vulkan SYSTEM PRIVATE "${NOVA_VMA_INCLUDE}")`，仅 `vma.cpp` 与 `vulkan_device.cpp` 访问 Vulkan/VMA | PASS |
| `nova_rhi_d3d12` | [engine/rendering/rhi/backends/d3d12/CMakeLists.txt](../../engine/rendering/rhi/backends/d3d12/CMakeLists.txt) | `target_link_libraries(nova_rhi_d3d12 PUBLIC nova_rhi PRIVATE d3d12 dxgi user32)`，公共 `rhi` 头不暴露 COM/DXGI/D3D12 | PASS |
| `nova_runtime_2d_script_das` | [engine/runtime_2d/CMakeLists.txt](../../engine/runtime_2d/CMakeLists.txt) | 可选 `NOVA_RUNTIME_2D_ENABLE_DASCRIPT` 默认 `OFF`，daScript 隔离于单文件 `script_bridge_das.cpp` | PASS |

### 3.4 最终产物与最小消费者（Combined Artifacts — PE 导入表与 Linker Map 审计）

| 产物 | SHA-256 | 运行输出 | PE DLL 导入（`dumpbin /dependents`） | Linker `.map` 归档清单 | 违规/越界命中 |
| --- | --- | --- | --- | --- | ---: |
| `nova_headless.exe`（官方纯模拟无头壳） | `9afeb5eb9217518f95135db7c53d4049f7e4ed93a25fdca10eff9c2355ae565b` | 配套 `nova_headless_tests` `PASS groups=17` | `KERNEL32.dll`, `MSVCP140.dll`, `VCRUNTIME140.dll`, `VCRUNTIME140_1.dll`, `api-ms-win-crt-*.dll`（注：`MSVCP140.dll` 仅源于 `nova_jobs` 中 ADR-0012 显式允许的 `std::mutex`/`std::condition_variable` 原语） | `nova_headless_driver.lib`, `nova_jobs.lib`, `nova_kernel.lib`, `nova_platform_core.lib`, `msvcprt.lib`, `msvcrt.lib`, `vcruntime.lib`（108,572 B） | **0**（无 `USER32`/`GDI32`/`D3D12`/`DXGI`/`OPENGL32`/`RHI`/`Renderer2D`/`UI`/`VFX`/`RmlUi`/`daScript`/`Spine`） |
| `minimal_headless_consumer.exe`（外部零 STL 消费者：`foundation`+`platform`+`kernel`+`scene`+`diagnostics`） | `44f9027b6e5e9a0dc39cea77cbdd9100272d8bd7550f9ddf21747394f68bdfeb` | `MINIMAL_HEADLESS_CONSUMER PASS key=1` | `KERNEL32.dll`, `VCRUNTIME140.dll`, `api-ms-win-crt-*.dll`（**0 `MSVCP140.dll`**） | `nova_diagnostics.lib`, `nova_foundation.lib`, `nova_scene.lib`, `msvcrt.lib`, `vcruntime.lib`（78,895 B） | **0** |
| `minimal_core2d_consumer.exe`（外部零 STL 消费者：`foundation`+`rhi`+`render_core`+`renderer_2d`+`shader`+`vfx`+`diagnostics`） | `aae8e8402977a3c4b909ce8d74fcefb72854357c038a7f54b8c14f4771865df7` | `MINIMAL_CORE2D_CONSUMER PASS activeBytes=0`（0 泄漏） | `KERNEL32.dll`, `VCRUNTIME140.dll`, `api-ms-win-crt-*.dll`（**0 `MSVCP140.dll`**） | `nova_foundation.lib`, `nova_rhi.lib`, `nova_vfx.lib`, `msvcrt.lib`, `vcruntime.lib`（286,062 B，含 `shader_*.obj`） | **0**（无 `UI`/`RmlUi`/`daScript`/`Spine`/窗口/GPU 库） |
| `nova_abi_compat_tests.js`（WASM Release / ASan / UBSan 三档） | 见 `abi_compat_nv41\verification_summary.json` | 5 cases / 377 checks / 0 failures（三档输出逐行一致） | Emscripten wasm32 / Node，纯 C99 7/7 独立单元 + 零 STL C++20 宿主 | `build_wasm32_{release,asan,ubsan}/nova_abi_compat_tests.map` | **0** |

---

## 4. 负例 STL 检出与头文件泄漏活体自检（9/9 PASS）

全部负例与正例均在仓外 `%TEMP%\nova-core-19\public_headers_final\neg_stl_control\` 构造并实际执行：

| # | 用例名 | 预期 | 实测结果 | 实际捕获诊断摘录 |
| ---: | --- | :---: | :---: | --- |
| 1 | `check_docs_synthetic_hpp_vector`（合成 `.hpp` 含 `#include <vector>` + `std::vector<int>`） | 拒绝 | **PASS（拒绝）** | `engine/synthetic/bad_vector.hpp:2: STL forbidden by ADR-0012 (#include <vector>)`；`:3: ... (std::vector)` |
| 2 | `check_docs_synthetic_cpp_string`（合成 `.cpp` 含 `#include <string>` + `using AliasStr = std::string;`） | 拒绝 | **PASS（拒绝）** | `engine/synthetic/bad_string.cpp:1: STL forbidden by ADR-0012 (#include <string>)`；`:2: ... (std::string)` |
| 3 | `check_docs_synthetic_ns_unique_ptr`（`#include <memory>` + `using namespace std;` + `std::unique_ptr`） | 拒绝 | **PASS（拒绝）** | `:1: ... (#include <memory>)`；`:2: ... (std)`；`:3: ... (std::unique_ptr)` |
| 4 | `check_docs_positive_adr0012_primitives`（正例：`<atomic>`/`<cstdint>`/`<type_traits>`/`<utility>`/`<initializer_list>`） | 放行 | **PASS（放行）** | `0 violations` |
| 5 | `check_docs_tree_vendor_exempt_and_clean_bridge`（正例：根 `third_party/FakeVendor/` 用 `<vector>` + 干净桥仅含供应商头） | 放行 | **PASS（放行）** | `0 violations` |
| 6 | `check_docs_tree_leaky_bridge_and_nested_third_party`（负例：桥内混用 `std::string` + `engine/third_party/` 伪豁免目录） | 拒绝 | **PASS（拒绝）** | `engine/third_party/sneaky/bypass.hpp:2: ... (#include <vector>)`；`engine/ui/private/leaky_bridge.cpp:2: ... (std::string)` |
| 7 | `check_foundation_links_self_test`（`cmake/check_foundation_links.py` 传递 `<vector>` + `godot::Object` 耦合自检） | 自检通过 | **PASS（捕获）** | `checker self-test: synthetic transitive forbidden header and coupling token rejected` |
| 8 | `msvc_deps_reject_stl_vector`（MSVC `/sourceDependencies` 编译器级检测合成头 `#include <vector>`） | 拒绝 | **PASS（拒绝）** | `STL:vector`, `STL:xmemory`, `STL:tuple`（`cl_exit=0`, `leak_count=3`） |
| 9 | `msvc_deps_reject_os_windows_h`（MSVC `/sourceDependencies` 编译器级检测合成头 `#include <windows.h>`） | 拒绝 | **PASS（拒绝）** | `VENDOR_OR_OS:windows.h`, `wingdi.h`, `winuser.h`（`cl_exit=0`, `leak_count=3`） |

---

## 5. 第三方归属与溯源核查（10/10 通过）

核对 [THIRD_PARTY_NOTICES.md](../../THIRD_PARTY_NOTICES.md)、[engine/foundation/upstream/sources.json](../../engine/foundation/upstream/sources.json) 与 [probes/common/baseline.lock.json](../../probes/common/baseline.lock.json)：

| 第三方组件 | 锁定版本 / 提交 | SPDX 许可 | 隔离位置与溯源文件 |
| --- | --- | --- | --- |
| Godot Engine（Core 算法迁入） | `4.5.1-stable` (`f62fdbde15035c5576dad93e586201f4d41ef0cb`) | `MIT` | 源码迁入 `nova_foundation`（零 STL、零全局态），`sources.json` + `LICENSE-Godot.txt` SHA-256 已由 `check_foundation_links.py` 逐字节核对 |
| PCG32 | Melissa O'Neill (2014) | `Apache-2.0 OR MIT` | 独立重实现于 `engine/foundation/math/pcg32.hpp`，`THIRD_PARTY_NOTICES.md §1.1` 登记 |
| daScript (`daslang`) | `0.6.6` (`886801f9d006a878deb83de86f73f02545459338`) | `BSD-3-Clause`（含 6 项内嵌子依赖） | `baseline.lock.json` 锁定；`PRIVATE` 链接于 `nova_dascript` / `script_bridge_das.cpp` |
| RmlUi | `6.1` (`58c751531f4c1a1eb2dc56f409b8e8a323a0c9ad`) | `MIT` | `baseline.lock.json` 锁定；`PRIVATE` 链接于 `nova_ui`（禁 FreeType/SVG/Lottie/Lua/Tracy/第三方容器） |
| Vulkan Memory Allocator (VMA) | `3.0.1` (`2022-05-26`) | `MIT` | 仅 `SYSTEM PRIVATE` 编入 `nova_rhi_vulkan`（`vma.cpp`），纯模拟与 WebGL2 零引用 |
| Slang + Vulkan SDK 离线工具 | `2026.24` / `1.4.363.1` | `Apache-2.0 WITH LLVM-exception` 等 | 仅离线工具 `tools/shader_compiler`，`engine/` 与 `shells/` 零包含零链接 |
| PixiJS 测试纹理 | `279e1bbe570ed75f24371425715f4ec175f4f69f` | `MIT` | `tests/fixtures/pixijs/{UPSTREAM.json,LICENSE}`（仅测试夹具 4 张 PNG） |
| Spine Runtimes (`spine-cpp`) | `4.2` (`0cc0803ea7003a51a1939b87262c8bedb4986494`) | `LicenseRef-Esoteric-Spine-Runtimes-4.2` | 默认 `NOVA_ENABLE_SPINE=OFF` 零源码零符号；启用时 `PRIVATE` 链接于 `nova_spine_bridge` |

---

## 6. 十五项验收检查分项判定

| 检查号与目标 | 预期或断言引用 | 运行号、实测与原始材料 | 判定 | 缺口、负责人、复测条件 |
| --- | --- | --- | :---: | --- |
| 01 功能 | 12 核心模块 + 2 桥接模块公共头单头独编、无供应商路径、最小消费者链接运行 | `core19-msvc-final-01`（214/214 PASS）、`core19-empp-trace-01`、`core19-abi-nv41-01` | **通过** | — |
| 02 边界 | 公共头/私有桥/硬件后端/无头壳依赖方向与 `NOVA_SHIPPING=1` 剔除 `NullDevice` | `core19-msvc-final-01`（Pillar 1/2/4 全部 0 泄漏、16/16 桥接与溯源核查通过） | **通过** | — |
| 03 错误 | 合成 STL/OS/私有路径负例与 ABI 错配拒载返回明确诊断 | `core19-msvc-final-01` Pillar 3（9/9 控制通过）、`core19-abi-nv41-01`（`ABI-COMPAT-05` 拒载通过） | **通过** | — |
| 04 恢复 | 环境修复对照（.NET 3.1.56 缺源码失败 → `nv41sdk` 3.1.41 全通）、正例放行与有界拷贝修复验证 | `core19-abi-dotnet-fail` → `core19-abi-nv41-01`；Pillar 3 正例 0 违规 | **通过** | — |
| 05 生命周期 | 最小 2D 消费者创建/关闭 RHI/VFX/ShaderLibrary 后归零，C99 插件全生命周期与吊销 token | `core19-msvc-final-01`（`activeBytes=0`）、`core19-abi-nv41-01`（ASan 0 泄漏） | **通过** | — |
| 06 内存 | 最小消费者 0 活跃字节泄漏 + Emscripten WASM ASan/UBSan 活体自检与 0 OOB/0 泄漏 | `core19-msvc-final-01`（`activeBytes=0`）、`core19-abi-nv41-01`（ASan/UBSan LIVE PASS） | **通过** | 原生 Windows MSVC ASan 未在本专项重复执行（已有独立 `tests/asan_native/`），不外推 |
| 07 并发 | 无头线程原语隔离（`nova_headless_tests` 0 与 3 工人排空） | `core19-msvc-final-01`（`nova_headless_tests` `PASS groups=17`） | **通过** | 多线程确定性归并详测归 `CORE-15`/`CORE-16` |
| 08 性能 | 公共头/依赖隔离门禁不涉及运行时帧预算或包体基准 | 本专项为编译期/链接期隔离验证（Pillar 1 214 头 7.489s），性能指标归 `CORE-20` / `BUD-01..04` | **N/A** | 依据：`CORE-19` 聚焦公共头与依赖隔离；待独立复核人确认 N/A |
| 09 跨端 | MSVC x64（214 头 + 3 产物审计）与 Emscripten wasm32（`abi_compat` 三档 + `em++ -H` 追踪）分列验证 | `core19-msvc-final-01`、`core19-abi-nv41-01`、`core19-empp-trace-01` | **通过** | Android NDK / iOS Xcode 头独编与 Mach-O/ELF 符号审计未在本轮 Windows 主机运行，不外推 |
| 10 正式集成 | 正式无头壳 `nova_headless.exe` + 独立外部最小消费者消费正式公开头与静态库 | `core19-msvc-final-01` Pillar 2（`nova_headless.exe`、`minimal_headless_consumer.exe`、`minimal_core2d_consumer.exe`） | **通过** | 含真实 `RmlUi`/`daScript`/`Spine` 的完整 `Runtime2D` 组合制品隔离由 `engine/runtime_2d/verify.py` 另行覆盖 |
| 11 真实制品 | 真实编译产出的 PE 可执行文件、静态库、`.map`、WASM `.js`/`.wasm` 均记录命令、开关与 SHA-256 | `core19-msvc-final-01`、`core19-abi-nv41-01` | **通过** | — |
| 12 可观测性 | 全部运行产出结构化 JSON 摘要与独立日志文件，按运行号与仓外路径可回溯 | `%TEMP%\nova-core-19\{public_headers_final,abi_compat_nv41,empp_header_trace}` | **通过** | — |
| 13 自动化回归 | `check_docs.py`、`scripts` / `ci` / `tests/abi_compat` 单测、`abi_compat/verify.py` 与新增 `check_public_headers.py` | `core19-docs-01`、`core19-pyut-01`、`core19-abi-nv41-01`、`core19-msvc-final-01` | **通过** | 基线 `bc8b5af` 既有 `tests/ai_probe/verify.py` 在 `final-review --inventory-only` 报 1 项 `uncategorized`（超出本写集未改，交由集成负责人处理） |
| 14 兼容 | C99 ABI v1.0/v1.1/v1.2 布局冻结与跨小版本降级/拒载矩阵 | `core19-abi-nv41-01`（5 cases / 377 checks / 0 failures，三档一致） | **通过** | 未覆盖动态库 `LoadLibrary`/`dlopen` 路径 |
| 15 独立复核 | 待 `@rev-core-infra` 独立回读差异、复跑新增检查并确认 N/A 项 | 待复核 | **未测** | 负责人：`@rev-core-infra`；复测命令见第 7 节 |

---

## 7. 结论、缺口与独立复核命令

- **工程判定**：**PASS**（CORE-19 公共头独编、最小消费者链接、无头隔离、负例 STL/头泄漏检出、四层归属与第三方溯源全部实测通过；`15 独立复核` 保持 `未测` 待独立复核人签字）。
- **明确缺口（不外推）**：
  1. 本轮实测覆盖 Windows x64 MSVC 19.44 与 Emscripten 3.1.41 wasm32/Node；未在本机执行 Android NDK / iOS Xcode 跨平台头独编与 ELF/Mach-O 链接图复核。
  2. `tests/abi_compat/verify.py` 需要完整 Emscripten SDK（如 `C:\nv41sdk\env.ps1`）才能运行 ASan/UBSan 档；`.NET` 自带的 Emscripten 3.1.56 裁剪了 sysroot 源码，仅可跑 `wasm32_release`。
  3. 基线 `bc8b5af` 在 `tests/final-review/verify.py --inventory-only` 中存在既有 1 项未分类脚本 `tests/ai_probe/verify.py`（不属于本任务写集）；本任务新增的 `tests/abi_compat/check_public_headers.py` 与 `tests/abi_compat/test_check_public_headers.py` 经实测保持 `0` 新增未分类。

### 独立复核复现命令

```powershell
# 1. 文档、STL 门禁与全部相关 Python 单测
python -B scripts/check_docs.py
python -B -m unittest discover -s scripts -p "test_*.py"
python -B -m unittest discover -s tests/abi_compat -p "test_*.py" -v

# 2. CORE-19 MSVC x64 四支柱验证（214 公共头独编 + 最小消费者 + 无头隔离 + 9 项负例 STL 控制 + 16 项桥接溯源）
cmd /c '"D:\UnityBuildTools2022\VC\Auxiliary\Build\vcvars64.bat" >nul && python -B tests\abi_compat\check_public_headers.py --output "%TEMP%\nova-core-19-review\public_headers" --jobs 6'

# 3. C99 ABI 跨小版本 Emscripten WASM Release / ASan / UBSan 回归
. C:\nv41sdk\env.ps1
python -B tests/abi_compat/verify.py --output "$env:TEMP\nova-core-19-review\abi_compat"
```
