# 引擎源码导航

从[仓库总图](../docs/architecture/repository.md)定位职责，从下表定位现有源码。这里有 22 个一级目录，目录数与产品能力数、安装包数各自独立。目标是让 `engine/` 按领域承载可复用的 C++ 库和原生适配。当前部分目录还包含托管代码、生成器和早期运行时。

## 从两款游戏查起

- **星潮**的换道、波次和胜负条件在 [Simulation.cs](../games/Starfall/Scripts/Simulation.cs)。先验证确定性输入和业务结果，横屏坐标或显示偏差再查宿主、输入与绘制。
- **星港**的中英切换、升降和喷焰在 [Game.cs](../games/Starport/Scripts/Game.cs)。先沿 [Nova.UI.cs](../sdk/csharp/Nova.UI.cs) 和 [Nova.Vfx.cs](../sdk/csharp/Nova.Vfx.cs) 查布局、命中和粒子。现有文字用预绘字图。看到 UI 或 VFX API 时，先确认最终链接的原生目标。

两款工程各自持有规则、资源和入口，见[游戏目录](../games/README.md)。引擎接口以能力命名，避免按游戏名分支。

## 先确认用的是哪条构建路径

1. **安装库**从 [NovaRuntime 工程](../cmake/library/CMakeLists.txt)进入。[目标定义](../cmake/library/nova_runtime.cmake)将 [runtime.cpp](library/src/runtime.cpp) 编入 `Nova::Runtime`。[桌面 SDK 构建器](../tools/project_builder/build_desktop_sdk.py)还会分包组装其他库。沿链接依赖可从 `Nova::Graphics` 追到 `Nova::WorldResources`，再到 `Nova::Resources` 与 `Nova::World`，两者都依赖 `Nova::Runtime`。
2. **独立绘制路径**见 Windows x64 [NovaDirect](library/direct/CMakeLists.txt)。它要求资源包提供版本 1 的纹理接口，设置 `NOVA_RESOURCES_WORLD=OFF` 和 `NOVA_RESOURCES_SHIPPING_STRIP=ON`。桌面 SDK 的图形路径使用 `NOVA_RESOURCES_WORLD=ON`。[预览库](library/direct_preview/CMakeLists.txt)另有开发期入口。独立目标通过后仍须验证两款游戏实际使用的包。
3. **根工程**见 [CMakeLists.txt](../CMakeLists.txt)。即使关闭 `NOVA_BUILD_RUNTIME_2D`，无窗口或渲染配置仍会用到 `runtime_2d/presentation/` 下的契约、时间、质量与目标管理等实现。删除旧目录前要逐项核对源文件清单。

## 现有目录与共享关系

| 目录 | 职责和容易漏掉的消费者 |
| --- | --- |
| [foundation/](foundation/) · [kernel/](kernel/CMakeLists.txt) | 内存、容器、文本、数学与基础原语，内核与作业调度。图形库也直接编入基础库源码。 |
| [platform/](platform/core/CMakeLists.txt) · [library/](library/) | 平台抽象与设备适配，以及运行库的公共头、实现和独立绘制入口。窗口、进程启动和应用打包见[宿主布局](../docs/architecture/host-layout.md)。 |
| [scene/](scene/library/CMakeLists.txt) · [asset/](asset/library/CMakeLists.txt) | World、资源与可选的 WorldResources 分别导出。两边都从 `bridges/` 取实现。资源目录还有加工工具和[托管预览读取器](asset/preview/AssetReader.cs)。 |
| [rendering/](rendering/library/CMakeLists.txt) · [camera/](camera/2d/CMakeLists.txt) | 图形接口、后端、着色器、二维绘制与相机。Graphics 还使用资源库内部的纹理接口。 |
| [input/](input/CMakeLists.txt) · [localization/](localization/CMakeLists.txt) | 输入映射、路由和本地化能力。游戏自己的按键语义与文案留在工程内。 |
| [ui/](ui/library/CMakeLists.txt) · [vfx/](vfx/library/CMakeLists.txt) | 布局、控件和 CPU 粒子库。另查 [RmlUi 接入](ui/CMakeLists.txt)及计算路径。粒子库还编译上级目录的 [emitter.cpp](vfx/emitter.cpp)。 |
| [presentation/](presentation/tween/CMakeLists.txt) · [runtime_2d/](runtime_2d/) | 补间、旧二维运行时与仍被根工程选取的表现代码。 |
| [reflection/](reflection/package/CMakeLists.txt) · [extension/](extension/package/CMakeLists.txt) | 元数据、模块与可选服务。安装清单跨目录引用绑定生成器和 [注册生成器](bridges/registration/generate.py)。 |
| [scripting/](scripting/language/CMakeLists.txt) · [modules/](modules/) | 语言 ABI、CoreCLR、各端托管启动代码及早期语言模块。迁移时区分原生适配和可执行宿主。 |
| [bridges/](bridges/) · [packaging/](packaging/CMakeLists.txt) | 跨库适配与开发会话，以及运行时更新策略。导出工具入口在 [nova_platform.py](../tools/project_builder/nova_platform.py)。 |
| [diagnostics/](diagnostics/CMakeLists.txt) · [ai_probe/](ai_probe/CMakeLists.txt) | 诊断计数、跟踪与探针。检查发布包时同时核对[跟踪桥](bridges/trace/CMakeLists.txt)和开发会话的可达性。 |

## 迁移次序

按[目录迁移契约](../specs/012-game/contracts/layout.md)分批交接。即使只改 `asset/` 或 `library/` 的目录名，也要查找所有直接编译、包含、安装与导出它们的消费者。

1. 先让正式工具独立于测试工程，分别从仓外副本准备星潮与星港，记录各自的源清单、资源和目标配置。
2. 分离 `hosts/` 的可执行入口、`framework/` 的绑定和 C# 框架、`sdk/` 的交付定义。同步核对[运行库路径校验](../tools/project_builder/nova_builder/library_runtime.cmake)、安装清单、[导出器](../tools/project_builder/nova_builder/platform.py)和工程模板。
3. 按领域合并重复实现。逐个切换消费者，验证独立链接和两款游戏同端回归。按 [LBAUDIT](../specs/010-library/work.md) 验证发行隔离和退役后的 13 项复测，按 [RFCUT](../specs/011-refactor/work.md) 干净重建并复验受影响目标后再切默认入口。失败时保留输入，整批恢复源码、工具、构建和安装定义。

C++ 变更遵守[编码规范](../docs/engineering/CPP_STYLE.md)和 [ADR-0012](../docs/adr/0012-stl-boundary.md)。
