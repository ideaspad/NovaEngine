# 平台交付与最小验收矩阵

[架构总纲](../../architecture.md) · [ADR-0033](../../adr/0033-engine-library.md) · [实施规格](../../../specs/010-library/spec.md)

**业务逻辑更新另行验收。** [SPEC-011 冷启动契约](../../../specs/011-refactor/contracts/updates.md)固定宿主、SDK 与内容，要求四端在完整重启后执行单独交付的业务模块，并验证首启失败恢复。保留 SPEC-010 的整包与设备验收。旧 iOS NativeAOT 探针只验证对应入口和回调，重构时须独立验证业务模块装载。各端分别记录技术结果、设备证据和渠道准入。

Native 与 Web 同级。每一行都用外部工程从公开 SDK 构建和运行，检查启动、输入、应用更新、实际绘制、错误定位与退出清理。默认 Host 与项目自有 Host 遵守同一[应用帧约定](runtime.md)。以下是目标验收要求，旧入口供迁移核对，不代表新架构已通过。

## 同源同代，分端交付

冻结游戏源码、引擎与 SDK 版本、源资源身份、用例和构建配置。各端允许采用不同宿主、语言执行方式、烘焙格式与图形后端。逐目标记录标识代码与 ABI 的 BuildId、实际生效的运行目录 ContentRevision、工具链版本和各制品摘要。核对同代兼容性，不要求不同目标二进制相同。桌面与移动浏览器使用同一套 Web 制品，分设备留证。

| 交付环境 | 最小实测场景 | 现有入口 |
| --- | --- | --- |
| Windows x64 · D3D12 | 目标机运行可执行包，键鼠、失焦、最小化、窗口缩放与交换链恢复 | [Win32 壳](../../../shells/windows_dx12/windows_host.cpp) |
| Android arm64 · GLES3、Vulkan 1.1+ 分列 | 各档实机安装，触摸取消、切后台、方向变化、Surface 销毁重建 | [原生桥](../../../shells/android/game/game_bridge.cpp) |
| iOS · Metal | Xcode 构建并在设备安装，触摸、中断、挂起恢复、显示目标重新取得 | [iOS 壳](../../../shells/ios/ios_host.mm) |
| 桌面浏览器 · WASM + WebGL2 | 真实浏览器加载网页、胶水与 WASM，键鼠、页面隐藏恢复、上下文丢失重建 | [Web 入口](../../../templates/web/runtime2d_main.cpp.tmpl) |
| 移动浏览器 · WASM + WebGL2 | Android Chrome、iOS Safari 真机分列，触摸、旋转、页面切换与上下文恢复 | [浏览器宿主](../../../templates/web/runtime2d_host.js.tmpl) |

**Android Vulkan**　按 [ADR-0028](../../adr/0028-android-vulkan11.md) 以同一 Vulkan 包在 1.1 基础档与具备完整能力的 1.3 增强档真机执行。1.2 使用基础档。记录实际协商结果、设备、队列、表面、格式与扩展。条件不满足时明确拒绝，不得自动改跑 GLES3。GLES3 独立列证。

**iOS 原生基线**　按 [ADR-0031](../../adr/0031-ios-metal-baseline.md) 使用 Xcode 27+ 构建 iPhoneOS arm64 包，部署下限为 iOS 15.0 / iPadOS 15.0。Xcode 27 连接调试及模拟器从 iOS 17 起。15、16 两代实机分别通过兼容签名分发安装，分列设备端记录与缺测指标。另核 Apple3 功能集合准入及 MSL 2.4 基础库实际加载，系统可安装不保证设备符合图形要求。

## 逐端核对

[LBPORT](language.md#样本和正式接入的分工)只回答托管样本能否在目标上运行。LBSHIP 逐行复验不加载 VM 的原生 SDK 对照和真实托管 SDK，分别记录开发包、发行包与各端实际执行方式。在同一配置比较语言成本，设备或渲染档不同的结果分列。LBAUDIT 核对发行隔离，移除旧路径后再次构建并复跑受影响行。

- 输入用键鼠和触摸触发同一公开操作，记录坐标变换、按下、释放与取消。失焦解除按住状态，恢复重设计时基线。核对应用收到的事件和绘制结果。FrameId 只标识应用帧，游戏决定模拟步数，不要求各端业务轨迹相同。
- 显示表面不可用时继续处理平台事件，禁止向失效目标提交。区分仅重建表面与更换设备，废弃过期回读。恢复后核验资源重绑、首个成功呈现帧及退出释放。不能恢复时记录失败阶段和清理结果。提交成功不得代替呈现证据。
- 记录设备、系统、浏览器版本、GPU 与实际后端、分辨率、品质、缓存条件及负载。分列冷暖启动、包体与下载量、内存、GC、批量调用、CPU 与 GPU 帧耗。采不到的项目标明原因，沿用[性能预算](../../engineering/PERFORMANCE_BUDGET.md)的样本、统计口径和阈值。

## 旧验收的适用范围

[Builder](../../../tools/project_builder/nova_builder/pipeline.py) 的 `--compile-native` 当前只编译 Web。原生输入生成后仍须目标工具链编译、部署与运行。[Web 探针](../../../tests/web_host/verify.py)仅覆盖通用宿主。保留[既有回归](../../engineering/TESTING.md)及原失败记录，历史固定步指纹和 daScript 结果只证明对应配置。C# 首接 CoreCLR，Web 和移动端按[语言方案](language.md)单独验证执行路径，未验证不得宣称支持。

开发包与发行包分别留证。发行包复查开发写入口隔离。缺项、跳过、模拟器或软件图形结果不能填补实机证据，发布仍按[生产验证](../../engineering/PRODUCTION_VALIDATION.md)逐端判定。
