# 从宿主源码到四端玩家包

[仓库目录](repository.md) · [双游戏工程](../../specs/012-game/contracts/dual-project.md) · [目录迁移](../../specs/012-game/contracts/layout.md) · [四端验收](../../specs/012-game/contracts/targets.md)

**从问题找入口。** 两款游戏都收不到恢复后的触摸，先查对应平台的宿主和输入分发。只有《星港》中文按钮点偏，先查[游戏的布局与命中](../../games/Starport/Scripts/Game.cs)。只有《星潮》换道时间异常，先看[模拟步进](../../games/Starfall/Scripts/Simulation.cs)。更换 SDK 后两款都缺启动文件，先查导出清单和工具包。宿主提供帧、输入与平台生命周期，游戏决定如何推进、是否接受操作及何时结算。

<a id="inputs"></a>
## 当前构建读哪些目录

以下按 LIB 的[导出清单](../../tools/project_builder/nova_builder/platform.py)核对。每个目标共用 `templates/library/shared/` 的七个源文件，包括[应用生命周期](../../templates/library/shared/application.cpp)、[内容装配](../../templates/library/shared/content.cpp)和[帧驱动](../../templates/library/shared/frame.cpp)。导出器将它们放到工具包的 `src/shared/`，再按目标选择下表三类输入。表中列的是工具包包含的候选源，编译时再按原生或托管入口选用。

| 目标 | 平台宿主 | 工程模板与启动文件 | 语言接入 | 玩家包 `app/` 下入口 |
| --- | --- | --- | --- | --- |
| Windows | [Win32 窗口](../../shells/windows_dx12/library/window.cpp)与[入口](../../shells/windows_dx12/library/main.cpp) | [CMake](../../templates/library/windows/CMakeLists.txt) 与 [Game.csproj](../../templates/library/windows/Game.csproj) | [CoreCLR 启动器](../../engine/modules/coreclr/coreclr_launcher.cpp) | `NovaGame.exe`，D3D12。托管档还要带游戏程序集和运行时 |
| Android | [共用宿主](../../shells/android/library/host.cpp)与[原生 Activity](../../shells/android/library/native_activity.cpp) | [CMake](../../templates/library/android/CMakeLists.txt) 与[清单](../../templates/library/android/AndroidManifest.xml) | [托管 Activity](../../engine/modules/managed/android/MainActivity.cs) 与[工程](../../engine/modules/managed/android/NovaAndroid.csproj) | `NovaGame.apk`，GLES3 与 Vulkan 分包核验 |
| iOS | [设备宿主](../../shells/ios/library/host.mm) | [CMake](../../templates/library/ios/CMakeLists.txt)、[Info.plist](../../templates/library/ios/Info.plist.in) 与[原生入口](../../templates/library/ios/native_main.mm) | [AppDelegate](../../engine/modules/managed/ios/AppDelegate.cs) 与[工程](../../engine/modules/managed/ios/NovaIos.csproj) | `NovaGame.ipa`，Metal。签名与运行另验 |
| Web | [浏览器宿主](../../shells/web/library/host.cpp) | [网页](../../templates/library/web/index.html)、[托管启动](../../templates/library/web/main.js)、[原生启动](../../templates/library/web/native.js)与 [CMake](../../templates/library/web/CMakeLists.txt) | [浏览器托管工程](../../engine/modules/managed/web/NovaBrowser.csproj)与[引导](../../engine/modules/managed/web/bootstrap.js) | `index.html`，WebGL2。发布同一完整站点，保留脚本、WASM 与内容 |

宿主与模板合并到工具包的 `src/<目标>/`，目标名依次为 `windows`、`android`、`ios`、`web`。语言接入文件在 Windows 进入 `src/coreclr/`，其余三端进入 `src/managed/`。这是工具包内部路径，游戏不直接引用。

1. **安装库。** [桌面 SDK 构建器](../../tools/project_builder/build_desktop_sdk.py)面向 Windows 和 Web，默认不带 Halo。从 [`cmake/library/`](../../cmake/library/CMakeLists.txt) 单独构建 NovaRuntime，按目标组装模块、语言、World、资源与图形等前缀。Android 与 iOS 的 SDK 生产仍分别查 [Android 入口](../../tests/library/platform/android/build_sdk.py)和 [iOS 入口](../../tests/library/platform/ios/build_sdk.py)。根 [CMake 工程](../../CMakeLists.txt)也会按开关接入 `engine/platform/` 的[平台核心](../../engine/platform/core/CMakeLists.txt) 和旧运行时。核对实际目标的链接图，不能用根工程编译结果代替 SDK 安装。
2. **准备游戏。** [工程工具](../../tools/project_builder/nova_game.py)读取各自的清单和 `Scripts/`，在仓外生成供构建器消费的 `game/` 以及 `content/`。对两款游戏分别记录项目输入和内容摘要。玩家包构建的 `--project` 指向组装后的 `game/`，其中有 `Game.cs`、`project.cpp` 与 `project.h`。普通开发期改值与分端打包分开处理。
3. **导出并构建。** [平台工具](../../tools/project_builder/nova_platform.py)的 `export` 核对 `sdk.json`，连同目标宿主、模板和构建工具写出带 `kit.json` 的工具包。用该工具包的 `build` 分别构建两款游戏。先检查源、内容、语言、目标和版本，再写 `receipt.json` 并发布 `app/`。用 `verify` 和构建时保留的回执摘要复核。验包通过只说明制品符合记录。

**同机安装。** [Android 构建器](../../tools/project_builder/nova_builder/platform_android.py)的默认应用标识按语言选择。两款托管游戏需要共存时应明确指定各自的 `--application-id`，iOS 使用各自获准的 `--bundle-id` 和签发材料。更新同一游戏时保持原安装身份。[Android 托管工程](../../engine/modules/managed/android/NovaAndroid.csproj)读取互斥的 `Game.Landscape.cs` 与 `Game.Portrait.cs`。实际运行要分别核对星潮横屏换道、暂停恢复和星港竖屏切语、升降、喷焰，其他端也要独立核实方向与触摸坐标。

<a id="migration"></a>
## 目标归属与迁移顺序

下列 `hosts/` 路径是规划。迁移单位是一套可重新导出的目标，先用 Windows 做对照，再按各端条件独立复验。共享文件影响四端时，四端都列入复测范围。

| 顺序 | 目标归属 | 移动前后的检查 |
| --- | --- | --- |
| 1　固定输入 | 正式构建器归 `tools/project_builder/`，安装选择与交付契约归 `sdk/`，测试保留消费者和断言 | 先记录各端 `_COMMON`、`_SOURCES` 经 `_templates` 得到的逻辑路径、来源和摘要。分别核对开发档、发行档和无 VM 路径。移动 SDK 入口前检查 [Windows 打包约束](../../tools/project_builder/nova_builder/library_runtime.cmake)中的目录与单源目标校验 |
| 2　提取共享执行代码 | 将共享帧驱动、内容装配和应用生命周期归到 `hosts/shared/`。可复用平台抽象留在 `engine/platform/` | 同步更新导出表，首先保持工具包 `src/shared/` 和包含路径稳定。漏文件、重名、旧模板混用须在交付前检出。更换目录后以新摘要重建整批制品 |
| 3　逐端归位 | 进程入口、窗口和系统生命周期归 `hosts/windows/`、`hosts/android/`、`hosts/ios/`、`hosts/web/`。项目模板留在 `templates/`，原生语言适配留在 `engine/modules/` | 按文件职责拆分，例如 iOS 原生入口与托管 AppDelegate 各随宿主迁移，分别核验。对照逻辑路径、实际链接库、入口唯一性和运行结果。[无窗口宿主](../../shells/headless/CMakeLists.txt) 归 `hosts/headless/`，单独复测 `nova_headless` 与 `nova_headless_tests` |
| 4　退出旧入口 | 逐一交接旧壳、构建命令、调用方和测试注册 | 在干净目录只用本批输入重建。移除旧路径后仍能创建、运行和恢复两款游戏，原生消费者仍能独立运行。失败保留输入并恢复整套可用入口 |

**切换条件。** [LIB 工作表](../../specs/010-library/work.md)的 LBPORT、LBSHIP 和 LBAUDIT 仍分别核实托管接入、平台交付、发行隔离和退役后受影响的 TASK-010-13 用例。Web 的 LBSHIP-03 和 LBSHIP-05 须用同版制品，重建后按新摘要复测桌面与移动浏览器。[REF 工作表](../../specs/011-refactor/work.md)的 RFPORT 和 RFCUT 负责业务更新与默认入口切换。旧 iOS 构建器的 NativeAOT 分支只记录原路径，业务代码更新仍须在固定宿主上用安装后制作的候选验证冷启动选择与恢复。按[双游戏计划](../../specs/012-game/plan.md)分项目留存真实设备、渠道与独立复验记录。缺端、缺调用方或缺审批时保留对应缺口。
