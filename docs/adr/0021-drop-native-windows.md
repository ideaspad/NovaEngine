# ADR-0021 彻底移出全部 Native Windows 运行与验证目标

状态：Superseded

决定依据：2026-12-16 项目负责人明确拍板（决策 2），在 [ADR-0020](0020-core-scope.md) 已移出小游戏、Windows 玩家发行包与自研动画的基础上，进一步彻底移出全部 Native Windows 运行与验证目标，将引擎运行目标彻底收敛为唯一正式游戏交付主线 **Web（WASM + WebGL2）** 与唯一原生开发验证目标 **Android Native**。详细迁移方案见 [RFC-0010](../rfc/0010-drop-native-windows.md)，任务范围映射见 [specs/retired-0021.md](../../specs/retired-0021.md)。**Wave 1–5 已于 2026-12-16 全部实施完成并验证（`Implemented & Verified`）。**

> **已取代声明（2026-12-17）**：本决定已由 [ADR-0024](0024-four-platform-delivery.md) 取代。现行正式游戏交付与开发验证目标为 **Windows、Android、iOS、Web（WASM + WebGL2）四平台**（当前不支持鸿蒙与小游戏）。以下保留 ADR-0021 原决定与历史 Wave 1–5 代码清理实施记录供追溯，后续恢复 Windows 运行壳/导出与构建门禁见 ADR-0024。

> **实施状态声明（`Implemented & Verified`）**：
> - **Wave 1（核心壳、Win32 字形与 Surface 清理，`#741` 独立复核 PASS）**：彻底删除 `shells/windows_vulkan/`、`engine/ui/win32_glyph.cpp`、`tests/ui/test_win32_glyph.cpp`、`engine/rendering/rhi/backends/vulkan/verify.{cpp,py}`、`engine/runtime_2d/tests/test_runtime_2d_vulkan.cpp`，清除核心代码中全部 Win32 Vulkan Surface / GDI / `windows_vulkan` 路径；在无 `w64devkit` 环境下通过 `engine/runtime_2d/verify.py`（6/6，Emscripten WASM + Chrome WebGL2）、`tests/ui/verify.py`（18/18）及 Android NDK `arm64-v8a`（`android-33`, Clang 19.0.1）交叉编译 `libnova_rhi_vulkan.a`（`[21/21]` 0 告警，完整保留 `vkCreateAndroidSurfaceKHR` 与 `#723` `uploadedRows` 分块上传修复）。
> - **Wave 2（根 CMake、CI 与终审门禁收敛，`#744` 独立复核 PASS）**：根 `CMakeLists.txt`、`CMakePresets.json`、`cmake/check_foundation_links.py`、`ci/{check_ctest,verify_clean_build,perf_baseline,perf_regression_gate}` 与 `tests/final-review/verify.py` 彻底退役 Native Windows / MinGW 路径（调用 `--native` / MinGW 均严格 fail-closed 拒载），收敛为纯 Emscripten WASM `30/30` CTest（`unit=19, purity=11`）+ Chrome WebGL2 + Android NDK，对齐纯核心引擎仓库定位（`ADR-0022`）。
> - **Wave 3（Sanitizer 与核心测试迁移，`#749` 完成）**：彻底删除 `tests/asan_native/` 及 10 份 Native/Win32 Vulkan 入口（8 份 `*_vulkan_main.cpp` + `tests/rhi/conformance_native.cpp` + `tests/bundle/native_main.cpp`），将磁盘全部 59 个含 Native/Win32 腿的核心测试目录收敛至纯 Emscripten WASM + Chrome WebGL2 + Android Native；`tests/sust01_container_san` 在无 MinGW 下通过 Emscripten WASM Release/ASan/UBSan/LSan 7 项 LIVE 负例探针与 `788/788` 零泄漏校验（`blockers=[]`）。
> - **Wave 4（工具链与原示例去 Win32 收口，`#733` 独立复核 PASS）**：完成 `tools/{asset_baker,qa_cli}/` 去 `windows_vulkan` / Native Runner 收敛（17/17 + 16/16 单测通过）；项目负责人随后按 [ADR-0022](0022-showcase-regression.md) 确立本仓为纯核心引擎仓库并移出仓内 `examples/` 与 Showcase 专项，工具链与核心测试保留。
> - **Wave 5（文档、规格、交接收口与全仓干净重建门禁）**：全仓文档 0 断链、`scripts` / `ci` / `tests/final-review` 单测与性能门禁自检全绿，无 `w64devkit` 下 `ci/verify_clean_build.py` 全项通过；`product_release_gate` 诚实保持 `BLOCKED`（0 个 L4/L5）。

## 决定与目标运行矩阵

延续 [ADR-0015](0015-offline-2d.md) 的离线二维范围、[ADR-0016](0016-drop-save.md) 的存档边界与 [ADR-0020](0020-core-scope.md) 的 25 保留领域 / 10 排除系统。彻底收敛引擎目标运行矩阵如下：

| 类别 | 目标 | 定位与职责 | 验收与门禁归属 |
| --- | --- | --- | --- |
| **正式游戏交付主线（唯一）** | **Web（WASM + WebGL2）** | 桌面浏览器与移动浏览器使用同一份 Web 制品，分开实测与留证 | 核心单测与内存消毒统一由 Emscripten WASM `30/30` CTest + WASM ASan/UBSan/LSan 承担；图形与端到端由 Chrome WebGL2 及移动浏览器真机承担 |
| **原生开发验证目标（唯一）** | **Android Native**（`shells/android/`） | 物理真机 Redmi K20 Pro（`4be26c9c`，Android 11，Adreno 640）承担原生核心、GLES3 / Android Vulkan、触控与生命周期验证 | 仅作原生开发验证壳，**不增加 Android 上架、渠道分发或商店合规要求**；保留 Android 端可用的 Vulkan / GLES3 RHI 核心实现 |
| **开发宿主机工具（非引擎运行平台）** | **Windows 宿主机离线工具机** | 仅运行离线编译、烘焙、代码生成、文档与打包工具：Python CLI、`tools/project_builder`、`tools/asset_baker`、`tools/binding_generator`、`tools/qa_cli`、Slang、Emscripten、Android NDK 与 daScript AOT 主机编译器 | 工具链脚本仍做 Python 单测；不再作为引擎运行时目标或游戏/渲染验证平台 |

## 彻底移出的 Native Windows 运行与验证范围

以下全部 Native Windows 运行与验证资产已按 [RFC-0010](../rfc/0010-drop-native-windows.md) Wave 1–5 彻底清理或迁移完成：

1. **Windows 图形与运行壳（W1 已删除）**：已删除 `shells/windows_vulkan/` 全部源码、CMake 与验证脚本及 `engine/rendering/rhi/backends/vulkan/verify.{cpp,py}`、`engine/runtime_2d/tests/test_runtime_2d_vulkan.cpp`；移出 `engine/rendering/rhi/backends/vulkan/` 中的 Win32 Surface / `VK_KHR_win32_surface` / `user32` 路径，保留 Android 端可用的 Vulkan 核心（经 Android NDK `arm64-v8a` `[21/21]` 验证）与 `engine/platform/vulkan_android/`、`engine/platform/gles3/`。
2. **Win32 系统字形适配器（W1 已删除）**：已删除 `engine/ui/win32_glyph.cpp`、`tests/ui/test_win32_glyph.cpp`、`NOVA_UI_WIN32_GDI` 与 `Win32GlyphRasterizer`；Web 端统一使用宿主 Canvas 2D 光栅化，无头与跨端单测使用确定性字形后端，Android 原生端使用平台字体桥。
3. **Native Windows x64 构建与 CTest 门禁（W2 已移出并 fail-closed）**：根工程 `CMakeLists.txt`、`CMakePresets.json`、`cmake/check_foundation_links.py`、`ci/check_ctest.py`、`ci/verify_clean_build.py` 及 `tests/final-review/verify.py` 已移出 `windows-x64-mingw` / `build-native-2d` / `novaengine-native` / Native Windows x64 CTest 门禁（对旧参数显式失败拒载），统一由 Emscripten WASM `30/30` CTest 与 Android NDK 构建承载。
4. **Windows 桌面 Vulkan 对照与 Native Windows ASan/UBSan 门禁（W3/W4 已完成）**：
   - 已删除 `tests/asan_native/` 并移出 `SUST-01` 对 Native Windows x64 ASan/UBSan 运行库（`clang_rt.asan`）的阻塞要求，`tests/sust01_container_san` 已在无 MinGW 下通过 Emscripten WASM Release/ASan/UBSan/LSan 7 项 LIVE 负例探针与 `788/788` 零泄漏校验（`blockers=[]`）；
   - 已删除全部 10 份核心测试 Native/Win32 Vulkan 入口（8 份 `*_vulkan_main.cpp` + `conformance_native.cpp` + `native_main.cpp`），并将全部现存核心测试目录与工具链（`tools/asset_baker`、`tools/qa_cli`）收敛至纯 `WASM + WebGL2` 主线与 Android Native，保留既有 CPU 数学参考图与 WebGL2 黄金帧核验。

## 保留项与不变约束

- **领域编号不变**：继续沿用 25 个现行保留领域（01–16、18–26，17 号空置）与 10 个排除系统；平台目标收缩不删减 PAL、RHI、Packaging 或 Testing & CI 领域。
- **零 STL 边界不变**：[ADR-0012](0012-stl-boundary.md) 与 [ADR-0013](0013-godot-foundation.md) 继续覆盖全部自有 C++ 代码（WASM 与 Android Native 均须通过 `check_docs.py` 与链接图符号审计）。
- **历史证据与诚实口径不变**：既有在 Windows/Vulkan 环境下产出的历史 `evidence.md` 作为对应历史修订的归档留证，不伪造新矩阵下的实跑通过，也不以桌面浏览器或 Android Native 成绩替代移动浏览器真机验收。

## 复审条件

仅在明确立项桌面原生发行产品并批准对应硬件执行器、窗口/字体适配及 CI 维护预算时，方可另开 RFC 评审恢复桌面原生运行目标，且必须先保证当前 Web（WASM + WebGL2）+ Android Native 基线不受回归影响。
