# ADR-0024 确立 Windows、Android、iOS、Web 四平台正式交付与开发验证目标

状态：Accepted

决定依据：2026-12-17 项目负责人明确指令：“Windows、Android、iOS、Web (WASM + WebGL2) 都是正式游戏交付和开发验证目标”，并于同日明确当前不支持鸿蒙（撤销 [ADR-0027](0027-five-platform-delivery.md)），维持本决定为现行四平台权威基线。

## 来源、替代关系与范围

- **替代关系**：
  - **取代 [ADR-0021](0021-drop-native-windows.md)**（`ADR-0021` 转为 `Superseded`，其历史 Wave 1–5 实施记录保留作追溯；关联历史迁移文档 [RFC-0010](../rfc/0010-drop-native-windows.md) 与 [specs/retired-0021.md](../../specs/retired-0021.md) 保留归档并指向本决定）。
  - **局部修订 [ADR-0020](0020-core-scope.md)** 的平台范围：保留 ADR-0020 确立的 **25 个核心领域**（领域 17 自研动画移出并保留空位）、**移出小游戏平台（微信/抖音）** 与离线二维核心定位；将平台交付边界从“Web 单主线 + Android 仅作开发验证 + Windows 玩家发行退场”正式确立为 **Windows、Android、iOS、Web（WASM + WebGL2）四平台均为正式游戏交付与开发验证目标**。
- **保持不变的既有决策**：
  - [ADR-0012](0012-stl-boundary.md)（自有 C++ 禁用 STL、第三方内部可用）与 [ADR-0013](0013-godot-foundation.md)（Foundation 迁自 Godot Core）覆盖全部四平台自有源码与测试；
  - [ADR-0015](0015-offline-2d.md)（离线二维定位）、[ADR-0016](0016-drop-save.md)（移出存档系统）、[ADR-0017](0017-game-boundary.md)（引擎与游戏分离）、[ADR-0018](0018-failure-recovery.md)（跨模块事务提交与失败恢复）、[ADR-0019](0019-production-gates.md)（任务、成熟度与发布判定分离）、[ADR-0022](0022-showcase-regression.md)（纯核心引擎仓库，不在仓内维护内置游戏与 Showcase）与 [ADR-0023](0023-drop-remote-ci-repro.md)（本地工程门禁范围）继续生效。

## 决定与四平台正式目标矩阵

NovaEngine 面向离线二维单机游戏，确立以下四个正式游戏交付与开发验证目标平台，各平台复用同一 C++20 核心引擎与离线工具链，通过 PAL、平台运行壳、RHI 后端与 Packaging 导出器分别交付并独立验证留证：

| 平台目标 | 定位 | 运行壳与构建入口（目标） | 图形后端与平台适配边界 | 验证与发布门禁归属 |
| --- | --- | --- | --- | --- |
| **Web（WASM + WebGL2）** | **正式游戏交付与开发验证目标** | `templates/web/`、`shells/web/`、Emscripten WASM | Canvas + WebGL2、rAF、Canvas 2D 字形、`fetch`/清单异步 VFS；桌面浏览器与移动浏览器使用同一 Web 制品分开验证 | Emscripten WASM `30/30` CTest、WASM ASan/UBSan/LSan、桌面与移动真机浏览器实测与预算门禁 |
| **Windows（Native）** | **正式游戏交付与开发验证目标**（同时承担开发宿主机离线工具运行） | `shells/windows_dx12/`（待新建）、`templates/windows/`（待重建）、Windows x64 MSVC C++20 原生工具链 | Win32 窗口表面、**Direct3D 12（DX12，DXGI Flip Model、DXIL；见 [ADR-0026](0026-native-graphics.md)）**、平台字形光栅化、键鼠/手柄输入、本地异步 VFS | Windows 原生核心单测/CTest、原生 Sanitizer/内存检测、D3D12 Debug Layer/GBV 画面与恢复验收、正式可运行包验收 |
| **Android（Native）** | **正式游戏交付与开发验证目标** | `shells/android/`、`templates/android/`、Android NDK（`arm64-v8a` 等目标 ABI） | `ANativeWindow` + GLES3 / Android Vulkan、`Choreographer`、触控/IME/安全区/前后台生命周期、平台字体桥、`AAssetManager` 异步 VFS | Android NDK 构建、物理真机 GLES3/Vulkan 图形与生命周期、正式可编译签名 APK/AAB 导出与长稳验收 |
| **iOS（Native）** | **正式游戏交付与开发验证目标** | `shells/ios/`（待新建）、`templates/ios/`、macOS + Xcode / Apple Clang 工具链 | UIKit + `CADisplayLink`、Metal（或经评估的 Vulkan/MoltenVK 方案，须另立架构评审冻结）、触控/IME/安全区/生命周期、CoreText 字体桥、App Bundle 异步 VFS、静态扩展注册 | macOS/Xcode 交叉构建、iOS 真机图形/触控/旋转/前后台/长稳与正式可签名 IPA 导出验收 |

- **无头与纯模拟对照（辅助验证）**：Headless 与 Node/WASM 继续作为跨平台确定性回放、依赖纯度与自动化单测辅助工具，不替代四平台真实图形与真机验收。
- **不纳入当前范围的平台**：微信/抖音等小游戏平台保持退出状态（[ADR-0020](0020-core-scope.md)）；鸿蒙（HarmonyOS NEXT / `ohos`）经同日决定不纳入当前支持范围（见已撤销的 [ADR-0027](0027-five-platform-delivery.md)），未来有需求时可通过 PAL、运行壳与 Packaging 独立接入。10 个明确排除系统（含存档系统与领域 17 自研动画）及 25 个保留领域编号保持不变。

## 当前实现现状与诚实缺口（严禁外推或虚报通过）

本次落地仅完成**决策确立与全仓文档整改**，未恢复已删源码、未改动 C++/CMake/CI/构建器实现，亦未改变 `product_release_gate = BLOCKED` 结论。四平台当前真实代码与验证缺口如下：

1. **Web（WASM + WebGL2）**：核心运行壳、`templates/web/`、`nova_build.py --compile-native`、Emscripten `30/30` CTest 与 `14/14` 性能基线已存在；仍待补齐 Google Chrome Android、iOS Safari 真机验证、30 分钟物理真机长稳及独立作者盲测。
2. **Android（Native）**：仓库现存 `shells/android/`、`engine/platform/gles3/`、`engine/platform/vulkan_android/`、`engine/rendering/rhi/backends/vulkan/` 及历史 GLES3 开发壳真机实测；升格为正式游戏交付目标后，需将 `tools/project_builder` 的 `android` 目标从当前模板/ELF 头样本与拒载编译升级为真实可编译签名交付包（APK/AAB），并补齐正式游戏工程在真机上的 GLES3/Vulkan、字体、前后台与 30 分钟长稳验证。
3. **Windows（Native）**：因历史 [ADR-0021](0021-drop-native-windows.md) Wave 1–4 实施清理，原 `shells/windows_vulkan/`、`engine/ui/win32_glyph.cpp`、Win32 Vulkan Surface、`templates/windows/`、`tests/asan_native/` 及 CMake/CI 中的 Native Windows 路径已被删除或置为 fail-closed 拒载；依 2026-12-17 确立的 [ADR-0026](0026-native-graphics.md) 与 [RFC-0014](../rfc/0014-native-graphics.md)，Windows 原生路径按 **Win32 + Direct3D 12（DX12）** 重建（新建 `engine/rendering/rhi/backends/d3d12/`、`shells/windows_dx12/`、`engine/ui/win32_glyph.cpp`、`templates/windows/`、`tests/rhi_d3d12/`、`tests/asan_native/` 及 `project_builder` `windows/D3D12` 正式交付导出），不再恢复 Win32 Vulkan。
4. **iOS（Native）**：当前仓库仅存 `tools/project_builder` 候选模板框架且 `--compile-native` 仍拒载，尚无 `shells/ios/` 原生运行壳、Metal（或 MoltenVK）正式图形后端与 macOS/Xcode 真机流水线；后续须另开 RFC 确定 iOS 图形后端（Metal vs MoltenVK）、工具链基线与真机签发流程。

## 验收与合规约束

- **跨平台不得互相替代**：任一平台（桌面 Web、移动 Web、Windows、Android、iOS）的构建、功能、图形、恢复、内存或性能证据均须按目标与制品摘要独立留证，严禁以桌面或单一平台成绩替代其他平台验收。
- **诚实保留历史基线**：历史 `evidence.md` 及基于 `ADR-0020`/`ADR-0021` 产出的报告保留原修订、环境与平台限定，不因本决策追溯篡改历史记录，亦不将缺证平台记为通过或 N/A。
- **后续实施前置**：修改 `CMakeLists.txt`、`ci/check_ctest.py`、`tools/project_builder`、运行壳源码或恢复 Windows/新建 iOS 后端时，须另立实施计划与兼容迁移步骤，确保现有 Web（WASM + WebGL2）与 Android NDK 基线不回归。

## 重审条件

- 若新增或退出正式交付平台，或变更已确立的 Windows 图形后端（[ADR-0026](0026-native-graphics.md) Direct3D 12）或冻结 iOS 图形后端（Metal 对比 MoltenVK）真机评审结论时，另开 RFC 与新 ADR 评审；关联验证见 [platform.md](../platform.md)、[packaging.md](../packaging.md)、[TESTING.md](../engineering/TESTING.md) 与 [PRODUCTION_VALIDATION.md](../engineering/PRODUCTION_VALIDATION.md)。
