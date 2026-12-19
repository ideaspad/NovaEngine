# N03 · iOS Metal 开发交接与任务表

从 [ADR-0031](../docs/adr/0031-ios-metal-baseline.md) 取部署要求，从 [RFC-0018](../docs/rfc/0018-metal-capabilities.md) 取设计，从 [N03 验收矩阵](../docs/engineering/RENDERING_ACCEPTANCE.md#ios-metal-兼容性)取通过条件。主责领域 07，协同 08、原生壳、导出与 VFX。沿用 [R32 N03、N04](r32-work.md)、[P18、P19](vfx-plan.md) 和 [P23–P25](presentation-work.md)，子项不增加历史任务分母。

## 1. 接手顺序

1. 集成负责人先领 N03-M00，核对当前 HEAD、差异、工具链和独占资源。按[协作规程](../docs/engineering/COLLABORATION.md)登记实际 owner、准确路径、设备与依赖。此表由集成负责人单写，其他人交回证据链接。表内路径只界定职责，不能代替写权。
2. M00 后，M01、M02、M03 可并行。M01 提供版本判定和失败输入，M02 提供设备报告与资源契约，M03 提供离线包和阶段映射。三者交回后先跑 M04，建立基础包对照。Mac 或真机缺失时保存阻塞项，继续独立主机用例和已具备前提的增强开发。
3. M05、M06、M07 依次交接 Metal 实现。M08 在 M02 交回后可独立评估，与其他项共用 `metal_device.mm` 时串行合入。M09 依赖相应功能与公共入口交回。M10 按实际启用集合冻结制品，未实现、未测或被拒绝的组合分列。

编写时基线为 `fc1ccd4` 加本次工作区文档。[N03 旧报告](../reports/ios-N03-device.md) 仅证明较早的 iPhone 12 开发包。按 [P25 报告](../tests/presentation/P25_audit_report.md) 对本次输入重新取证。**2026-12-19 同步至统一主线 `HEAD b0e0fe6`（承接 `70e1620 -> 7b0d803 -> 892476e -> b0e0fe6`，其中 `b0e0fe6` 仅修正 `tests/diagnostics/verify.py`，引擎/壳/工具代码与 `892476e` 完全一致）**：Windows 主机可执行契约已落地并经独立核验（`N03-M01` `bc605bb`、`N03-M02` `7555de6`、`N03-M03`/`M05` `9baacdc` + `c302808`、`N03-M06`–`M08` 主机契约 `bce7b3c` + `2531a7b`）；**零宣称 Mac/Xcode 27 编译或物理 iPhone/iPad/Safari 实测通过**，所有需要 macOS 26.6+ / Xcode 27+ / Apple 分发签名与物理 iOS 设备的项目保持 `Blocked` / `Planned`，完整 Mac 交接与回执规范见 [Mac / 真机 / 签名交接规范](../reports/handoff-mac-device-signing.md)。接手时重新查 `python -B scripts/agent_claims.py list --legacy` 与 Git 差异，已有写者的共享文件由原写者交接。

## 2. 任务表

下列状态均为本轮增量。每项交回时附基线、负责人、实际写集、命令、反例、原始输出、未测项与独立复核人。优先级表示先后顺序，可选增强不改变最低准入。Windows 主机契约仅覆盖离线模式与无 STL 状态机校验，**不计入** Mac/Xcode 27 或物理设备验收。

| 子项 / 状态 | 前置与单一写者范围 | 交付与验收编号 |
| --- | --- | --- |
| N03-M00 · Blocked | 集成负责人，本文与批次清单 | 冻结同版源码、依赖锁、游戏、输入、像素容差、预算、测试设备与档位。Windows 侧同版输入与交接规范已在 `892476e` 备齐（见 [handoff-mac-device-signing.md](../reports/handoff-mac-device-signing.md)），待 Mac/Xcode 27 宿主冻结控制端清单与设备矩阵。对应 A0 |
| N03-M01 · P0 Blocked（主机契约已合入 `bc605bb`） | M00，导出维护人。[工具链锁](../tools/project_builder/nova_builder/toolchain_lock.py)、[导出壳](../shells/ios/export_ios.py)、[归档模板](../templates/ios/Info.plist.tmpl)、对应测试 | Windows 主机契约已合入（ADR-0031 iOS/iPadOS `>=15.0` / `0x000F0000`、Xcode `>=27.0` 拒 Xcode 26、MSL `>=2.4` / `0x00020400`、`arm64-apple-ios<ver>`、`LC_BUILD_VERSION`/`DTXcode`/`UIDeviceFamily [1,2]`；`test_export_ios.py` 17 项与 `test_toolchain_lock.py` 14/14 主机通过，`physicalDeviceExecuted=False`）。**阻塞**：Mac/Xcode 27 实跑 `test_unsigned_device_archive`、`cmake -G Xcode`、`xcodebuild archive` 与 [CMake 入口](../shells/ios/CMakeLists.txt)/[诊断包](../shells/ios/device/prepare.py)真机归档核验。A0、A1 |
| N03-M02 · P0 Blocked（主机契约已合入 `7555de6`） | M00，Metal 设备维护人。[设备](../engine/rendering/rhi/backends/metal/metal_device.mm)、[私有契约](../engine/rendering/rhi/backends/metal/metal_contract.hpp)及同目录测试 | Windows 主机契约已合入（4 层能力模型、诚实 `UnopenedMetalCaps()` `isLiveHardwareReport=false`/`supportsAsyncReadback=false`、10 格式 × 8 用途表、创建前拒载、重建契约；`nova_metal_contract` CTest PASS）。**阻塞**：macOS/Xcode 27 Clang Objective-C++（`-fobjc-arc -fblocks -Wall -Wextra -Werror`）编译 `metal_device.mm` 与物理 Apple3..Apple9 `MTLDevice` 实查、Apple2 拒载及 Metal Validation Layer 零错误像素回读。A2、A3 |
| N03-M03 · P0 Blocked（主机契约已合入 `9baacdc` / `c302808`） | M00，Shader 维护人。[MSL 编译](../tools/shader_compiler/nova_shader/metal.py)、[库打包](../tools/shader_compiler/nova_shader/metal_bundle.py)、[预热](../tools/project_builder/nova_builder/prewarm_metal.py)、[运行时解码](../engine/rendering/shader/shader_metal_v2.inc)及对应测试 | Windows 主机契约已合入（对齐 iOS 15.0 / MSL 2.4、计算阶段 `4`/`Direct`、MTLB `NAME`/`TYPE` 校验与 Simulator `0x87` 拒载；实时 Slang->SPIR-V->MSL 2.4 覆盖内置着色器与 7 个 P19 计算内核，`test_metal*.py` 18 项与 C++ 解码 231/231 零泄漏）。**阻塞**：Mac 实跑 `xcrun --sdk iphoneos metal`/`metallib` 解除跳过 `test_linked_device_and_simulator_targets`、双次确定性 NVSH v2 摘要与真机错库拒载。A1、A3 |
| N03-M04 · P0 Blocked | M01–03，iOS 壳与设备验证人。`shells/ios/` 由 M01 交回，签名、设备和输出单独登记 | **阻塞于 Mac/Xcode 27、Apple 分发签名与物理 iPhone/iPad**：以默认基础路径签发同版基线正式 IPA + dSYM，分测 iOS 15.x 最低系统、iOS 17+ 调试机与 iPadOS 15+ iPad（并拒绝 Apple2），核验显示、真实触控、真实中文 IME 选词、5 次后台恢复首触、内存压力与退出清理。A0–A4 |
| N03-M05 · P1 Blocked（主机契约已合入 `9baacdc` / `c302808`） | M02、M03，P18 Shader 写者接管 M03 路径及[反射](../tools/shader_compiler/nova_shader/reflection.py) | Windows 主机契约已合入（`metal_bundle.py`、`metal.py`、`metal_contract.hpp` 扩展至 Compute 阶段 `TYPE=2`，覆盖 7 个 P19 计算内核与 `compute.slang` 槽位映射与越界反例）。**阻塞**：Mac 侧真实 Apple `metal`/`metallib` 计算库链接、真机 `MTLLibrary` 反射核验与 M06 真机接线。A5 |
| N03-M06 · P1 Blocked（主机状态机已合入 `bce7b3c` / `2531a7b`） | M02、M05，P18 设备写者接管 Metal 私有路径 | 零 STL 主机契约模块 [metal_compute_contract.hpp](../engine/rendering/rhi/backends/metal/metal_compute_contract.hpp) 已合入（`test_metal_compute_and_enhancements` 196/196 检查独立及合入 M02 全通）。**阻塞**：Mac 侧接入 Objective-C++ `metal_device.mm` 计算管线/绑定/调度编码器与物理 Apple GPU 65 项哨兵和像素回读。A5 |
| N03-M07 · P1 Blocked（主机契约已合入 `bce7b3c`） | M06，P18/P19 写者依次交接 Metal 后端与 `engine/vfx/compute/` | 直接/单间接契约与排空锁存验证状态机已归入 [metal_compute_contract.hpp](../engine/rendering/rhi/backends/metal/metal_compute_contract.hpp)。**阻塞**：物理 Apple GPU 实跑直接绘制与单条间接绘制像素一致性、越界间接范围拒载、P19 压紧 `birthSeq=[0,2,4,5]` 与[首次排空异步回执](../docs/architecture/presentation/particle-compute.md#L86)。A5、A6 |
| N03-M08 · P1/P2 Blocked（主机策略契约已合入 `bce7b3c`） | M02，按附件、纹理、绑定分开认领。先由 RenderCore 写者交[通道寿命](../engine/rendering/core/render_pipeline.cpp)，再交 Metal、Shader 写者 | 零 STL 策略契约 [metal_enhancement_policy.hpp](../engine/rendering/rhi/backends/metal/metal_enhancement_policy.hpp) 已合入（Memoryless、纹理数组、MSAA、Argument Buffers 默认关闭、逐项开关与拒载边界通过主机测试）。**阻塞**：物理 Apple GPU 逐项配对 A/B 正确性、资源退役、带宽/帧耗/热耗实测，无真机增益证据保持默认关闭。A7 |
| N03-M09 · P1 Planned | 对应后端与 P23、P24、[TD-025](../docs/engineering/TECH_DEBT.md) 交接。由正式入口维护人负责 `engine/runtime_2d/` 与项目构建器 | Windows 侧正式入口自动装配（TD-025/019/P24：`34dfe7d`、`06f660a`、`1b0e27a`、`4da7bee`）已落地；iOS Metal 正式 Player 从导出清单自动挂载目录、材质、Spine/Compute 能力并实测 `Auto`/`CpuOnly`/`ForceGpu`、重建与拒载待 M04/M07 Mac 真机联验。手工注册夹具只计模块结果。A6 |
| N03-M10 · Planned | M04 与本批启用项交回，P25 独立复核人，N04 集成人 | 重建本批同源制品并重跑 A0–A4 及对应增强行。粒子按 [V01、V07、V12、V17](../docs/engineering/PRESENTATION_ACCEPTANCE.md)交回，保留 V12 3×(30s+120s) 配对实验与 ≥30 分钟 iPhone/iPad 真机长稳。按 A8 与 [handoff-mac-device-signing.md](../reports/handoff-mac-device-signing.md) 交回回执、失败项、撤回结果与缺口。基础包、增强实验、正式发行分开判定 |

## 3. 可复跑入口

从 GameEngine 根目录执行。下列 PowerShell 示例在仓外建立独立的主机契约构建目录。已有测试只覆盖已有契约，各子项须添加矩阵中尚未覆盖的用例。

~~~powershell
python -B shells/ios/test_export_ios.py -v
python -B -m unittest discover -s tools/project_builder -p "test_toolchain_lock.py"
python -B -m unittest discover -s tools/shader_compiler -p "test_metal*.py" -v
python -B engine/rendering/rhi/backends/metal/tests/run_compute_contract_tests.py
$out = Join-Path $env:TEMP ("nova-n03-" + [guid]::NewGuid().ToString())
cmake -S engine/rendering/rhi/backends/metal/tests -B $out -G Ninja -DCMAKE_CXX_COMPILER=g++ -DCMAKE_BUILD_TYPE=Release
cmake --build $out
ctest --test-dir $out -R '^nova_metal_contract$' --no-tests=error --output-on-failure
python scripts/check_docs.py
python -B -m unittest discover -s scripts -p "test_*.py"
~~~

逐条核对退出码和跳过原因。Windows 主机只能验证契约和可执行的工具用例。Mac 按 [iOS 导出说明](../shells/ios/README.md)核对实装清单、签名身份与归档参数，重跑上面的 Apple 工具链用例、真机库和模拟器错库对照，执行 [N03 验收](../docs/engineering/RENDERING_ACCEPTANCE.md#ios-metal-兼容性)。记录实际运行命令和制品摘要，不在仓内存放证书、私钥、构建缓存或设备原始输出。

交付按[证据模板](../docs/templates/EVIDENCE.md)和[完成标准](../docs/engineering/DEFINITION_OF_DONE.md)记录。复测保留首次失败并追加同条件结果。公共契约有变化时先写影响与迁移方案，再由各后端消费者同版复核。未完成正式包实测时保留 N03 / N04 缺口。
