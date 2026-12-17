# RFC-0010 彻底移出 Native Windows 运行与验证目标迁移计划

状态：Superseded（历史 Wave 1–5 已于 2026-12-16 实施归档；对应范围决定 [ADR-0021](../adr/0021-drop-native-windows.md) 已于 2026-12-17 由 [ADR-0024](../adr/0024-four-platform-delivery.md) 取代，Windows、Android、iOS、Web 均为正式游戏交付与开发验证目标）。

> **实施结论**：在并行缺陷修复任务 `fix-kernel-t09`（`#704`）、`fix-web-host-wire04`（`#708`）与 `fix-ui-vk-t02-bud03`（`#723`）全部独立复核 PASS 之后，ADR-0021 Wave 1–5 已全部落地并验证完成：全仓彻底移出 Native Windows 运行与验证目标，并按 [ADR-0022](../adr/0022-showcase-regression.md) 收敛为“纯核心引擎仓库 + Web 交付 + Android Native”定位。在剔除 `w64devkit/bin` 的无 MinGW 环境下，Emscripten WASM `30/30` CTest、Android NDK `arm64-v8a` Vulkan 静态库编译（`[21/21]`）、`SUST-01` WASM ASan/UBSan/LSan 7 项 LIVE 探针及全仓干净构建门禁全部通过；`product_release_gate` 保持 `BLOCKED`（0 个 L4/L5）。

## 动机、选择与代价

[ADR-0020](../adr/0020-core-scope.md) 移出 Windows 玩家发行包后，仓库仍同时维护 `shells/windows_vulkan/`、`engine/ui/win32_glyph.cpp`、Win32 Vulkan Surface、MinGW x64 30/30 CTest 与 Native Windows x64 ASan（在本地因缺少 `clang_rt.asan` 持续阻塞 `SUST-01`），导致每项功能与示例都要额外承担一套与最终 Web 游戏交付和 Android 原生真机均不重合的 Win32 壳与驱动维护成本。

- **采纳方案**：彻底移出全部 Native Windows 运行与验证目标，引擎运行目标收敛为 **Web（WASM + WebGL2）唯一交付主线 + Android Native 唯一原生开发验证目标**；Windows 宿主机仅作离线编译与工具机（Python CLI、Slang、Emscripten、Android NDK、daScript AOT 主机编译器）。
- **代价与缓解**：
  1. 失去桌面 Win32 Vulkan 与 WebGL2 的同机双 GPU 逐像素对照 → 缓解：保留独立 CPU 数学参考图（Oracle）、WebGL2 黄金帧及 Android 真机 GLES3 / Android Vulkan 验证；
  2. 失去 Windows x64 原生单测快速执行 → 缓解：Emscripten WASM `30/30` CTest（Node 运行器）与 WASM ASan/UBSan/LSan 承担核心正确性与内存安全门禁，Android NDK 承担原生 ABI 与真机验证；
  3. 离线工具机仍需运行 Python CLI 与主机编译工具 → 缓解：明确区分“引擎运行目标”与“开发宿主机离线工具”，工具链脚本不受影响。

## 分批实施与验证结果（Wave 1–5 全部完成）

完整逐文件删除/重构/保留基线记录于 `C:/AA/.temp/NovaEngine/adr0021_baseline/migration_map.json`。五个实施批次已全部完成：

| 批次 | 写入范围与实际清理对象 | 实际验收与复核结果 |
| --- | --- | --- |
| **W1：核心壳、Win32 字形与 Surface 清理** | 删除 `shells/windows_vulkan/`、`engine/ui/win32_glyph.cpp`、`tests/ui/test_win32_glyph.cpp`、`engine/rendering/rhi/backends/vulkan/verify.{cpp,py}`、`engine/runtime_2d/tests/test_runtime_2d_vulkan.cpp`；清理 `engine/ui/`、`engine/rendering/rhi/backends/vulkan/`、`engine/runtime_2d/`、`engine/asset/cook/` 中的 Win32 / `windows_vulkan` 路径 | **PASS（`#741` 独立复核）**：核心代码 0 Win32 残留、0 STL 违规；无 `w64devkit` 下 `engine/runtime_2d/verify.py` 6/6、`tests/ui/verify.py` 18/18 全绿；Android NDK `28.2.13676358`（`arm64-v8a`）编译 `libnova_rhi_vulkan.a`（`[21/21]` 0 告警，保留 `vkCreateAndroidSurfaceKHR` 与 `#723` `uploadedRows` 修复） |
| **W2：根 CMake、CI 与终审门禁收敛** | 更新 `CMakeLists.txt`、`CMakePresets.json`、`cmake/check_foundation_links.py`、`ci/{check_ctest,verify_clean_build,perf_baseline,perf_regression_gate}`、`scripts/test_ctest_discovery.py`、`tests/final-review/verify.py` 及单测 | **PASS（`#744` 独立复核）**：MinGW 配置/`--platform native`/`--native` 均 fail-closed 拒载；`ci` 16/16、`final-review` 28/28、`scripts` 60/60、性能门禁自检 14/14、`verify_clean_build.py` `wasm-2d` 30/30 CTest 与 `check_foundation_links --platform wasm` 全绿；`uncategorized=0` 且 `--gate-mode release` 保持 exit `2` |
| **W3：Sanitizer 与核心测试迁移（含 `SUST-01`）** | 删除 `tests/asan_native/`、8 份核心测试 `*_vulkan_main.cpp` 及 `tests/rhi/conformance_native.cpp`、`tests/bundle/native_main.cpp`；迁移全部 59 个含 Native/Win32 腿的核心测试目录至 Emscripten WASM + Chrome WebGL2 | **已完成（`#749`，独立复核跟进中）**：`tests/sust01_container_san` 无 MinGW 下通过 WASM Release/ASan/UBSan/LSan 7 项 LIVE 负例与 `788/788` 零泄漏（`blockers=[]`）；6 项核心代表性实跑（`sust01`/`ui_window_stack`/`render2d_gpu`/`soak_2d_lifecycle`/`check01`/`check02`）无 `w64devkit` 全绿，187 份 C/C++ 文件 0 STL 违规 |
| **W4：工具链与原示例去 Win32 收口** | 清理 `tools/{asset_baker,qa_cli}/` 的 `windows_vulkan` / Native Runner 路径；原示例在 `#733` 完成去 Win32 复核后，由项目负责人按 [ADR-0022](../adr/0022-showcase-regression.md) 移出仓内 `examples/` 与 Showcase 专项，确立纯核心引擎仓库定位 | **PASS（`#733` 独立复核）**：`tools/asset_baker` 17/17、`tools/qa_cli` 16/16 单测全绿（含 `windows_vulkan` / retired native runner 拒载）；离线 Slang、Emscripten、Android NDK 与 daScript AOT 主机编译器可用 |
| **W5：文档收口与全仓干净重建门禁** | 刷新 `README.md`、`CHANGELOG.md`、`docs/`、`specs/`，统一纯核心引擎定位与 ADR-0021 `Implemented & Verified` 状态，更新 `SUST-01` 与缺陷修复汇总，执行全仓门禁 | **已完成（待 `@verifier-3` 独立复核）**：`check_docs.py` exit `0`（0 断链）、`scripts` 60/60、`board.py` exit `0`、`ci` 16/16、`final-review` 28/28、性能门禁自检 14/14 及无 `w64devkit` 仓外 `verify_clean_build.py`（含 `check_docs=pass` + `wasm-2d=30/30` + `clean_after=True`）全绿 |

## 迁移失败与回退条件

- 若清理 Win32 Surface 时破坏 Android Vulkan（`engine/platform/vulkan_android/`）或 Android GLES3（`shells/android/`）真机编译/运行，立即停止该批合并并恢复 Vulkan 核心通用路径；
- 若移出 Native Windows CTest 后导致核心模块失去 ASan/UBSan 活性覆盖或 `check_ctest.py` 漏检，阻断合入直至 WASM ASan/UBSan/LSan 活性自检 LIVE 复核通过；
- 若误伤宿主机离线工具链（Python CLI、`nova_build.py`、Slang、Emscripten、Android NDK、daScript AOT 主机编译器），回退对应改动并补齐主机工具单测。
