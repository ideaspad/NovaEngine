# N03 · iOS Metal 开发交接与任务表

从 [ADR-0031](../docs/adr/0031-ios-metal-baseline.md) 取部署要求，从 [RFC-0018](../docs/rfc/0018-metal-capabilities.md) 取设计，从 [N03 验收矩阵](../docs/engineering/RENDERING_ACCEPTANCE.md#ios-metal-兼容性)取通过条件。主责领域 07，协同 08、原生壳、导出与 VFX。沿用 [R32 N03、N04](r32-work.md)、[P18、P19](vfx-plan.md) 和 [P23–P25](presentation-work.md)，子项不增加历史任务分母。

## 1. 接手顺序

1. 集成负责人先领 N03-M00，核对当前 HEAD、差异、工具链和独占资源。按[协作规程](../docs/engineering/COLLABORATION.md)登记实际 owner、准确路径、设备与依赖。此表由集成负责人单写，其他人交回证据链接。表内路径只界定职责，不能代替写权。
2. M00 后，M01、M02、M03 可并行。M01 提供版本判定和失败输入，M02 提供设备报告与资源契约，M03 提供离线包和阶段映射。三者交回后先跑 M04，建立基础包对照。Mac 或真机缺失时保存阻塞项，继续独立主机用例和已具备前提的增强开发。
3. M05、M06、M07 依次交接 Metal 实现。M08 在 M02 交回后可独立评估，与其他项共用 `metal_device.mm` 时串行合入。M09 依赖相应功能与公共入口交回。M10 按实际启用集合冻结制品，未实现、未测或被拒绝的组合分列。

编写时基线为 `fc1ccd4` 加本次工作区文档。[N03 旧报告](../reports/ios-N03-device.md) 仅证明较早的 iPhone 12 开发包。按 [P25 报告](../tests/presentation/P25_audit_report.md) 对本次输入重新取证。编写时 PRES-WAVE1 与 PRES-WAVE1-DEPS 登记了公共设备、测试、Runtime2D、VFX 和表现测试等路径。接手时重新查 `python -B scripts/agent_claims.py list --legacy` 与 Git 差异，已有写者的共享文件由原写者交接。

## 2. 任务表

下列状态均为本轮增量。每项交回时附基线、负责人、实际写集、命令、反例、原始输出、未测项与独立复核人。优先级表示先后顺序，可选增强不改变最低准入。

| 子项 / 状态 | 前置与单一写者范围 | 交付与验收编号 |
| --- | --- | --- |
| N03-M00 · Planned | 集成负责人，本文与批次清单 | 冻结同版源码、依赖锁、游戏、输入、像素容差、预算、测试设备与档位。列出公共头和测试路径交接顺序。对应 A0 |
| N03-M01 · P0 Planned | M00，导出维护人。[工具链锁](../tools/project_builder/nova_builder/toolchain_lock.py)、[导出壳](../shells/ios/export_ios.py)、[归档模板](../templates/ios/Info.plist.tmpl)、对应测试 | 拒绝 13/14 和 Xcode 26。锁与实际工具各自核验版本、build、SDK、目标三元组、部署目标。核对 [CMake 入口](../shells/ios/CMakeLists.txt)、[诊断包](../shells/ios/device/prepare.py)及 IPA 内部结果。A0、A1 |
| N03-M02 · P0 Planned | M00，Metal 设备维护人。[设备](../engine/rendering/rhi/backends/metal/metal_device.mm)、[私有契约](../engine/rendering/rhi/backends/metal/metal_contract.hpp)及同目录测试 | 替换无来源的能力声明，分清家族保证、实查、实现上限与最终可用值。核对异步读回、格式用途、超限前拒绝、缺设备和重建。未实现能力保持关闭。A2、A3 |
| N03-M03 · P0 Planned | M00，Shader 维护人。[MSL 编译](../tools/shader_compiler/nova_shader/metal.py)、[库打包](../tools/shader_compiler/nova_shader/metal_bundle.py)、[预热](../tools/project_builder/nova_builder/prewarm_metal.py)、[运行时解码](../engine/rendering/shader/shader_metal_v2.inc)及对应测试 | 对齐 M01 的 15.0、MSL 2.4 和真机目标，核对实际 MTLB、入口、阶段、映射、版本和错库拒绝。交回计算资源映射设计。A1、A3 |
| N03-M04 · P0 Planned | M01–03，iOS 壳与设备验证人。`shells/ios/` 由 M01 交回，签名、设备和输出单独登记 | 以默认基础路径签发同版基线包，分测 iPhone、iPad、最低系统与较新 GPU，记录不可安装与能力拒绝。验证显示、恢复首触、输入法和压力。A0–A4 |
| N03-M05 · P1 Planned | M02、M03，P18 Shader 写者接管 M03 路径及[反射](../tools/shader_compiler/nova_shader/reflection.py) | [打包器](../tools/shader_compiler/nova_shader/metal_bundle.py)认识计算阶段，但 MSL 转换及 [ValidMapping](../engine/rendering/rhi/backends/metal/metal_contract.hpp) 仍限顶点和片元。交付 Kernel、存储读写、索引与越界反例，设备映射改动交 M06。A5 |
| N03-M06 · P1 Planned | M02、M05，P18 设备写者接管 Metal 私有路径 | 接通计算函数类型、管线、绑定、调度、编码器可见性与直接实例绘制，实跑哨兵与像素。复用已有 RHI 命令和完成前缀。A5 |
| N03-M07 · P1 Planned | M06，P18/P19 写者依次交接 Metal 后端与 `engine/vfx/compute/` | 先验直接绘制，再验单条间接与错误范围。接压紧结果、屏障和[首次排空异步回执](../docs/architecture/presentation/particle-compute.md#L86)。间接不可用时保留已验证的直接路径。A5、A6 |
| N03-M08 · P1/P2 Planned | M02，按附件、纹理、绑定分开认领。先由 RenderCore 写者交[通道寿命](../engine/rendering/core/render_pipeline.cpp)，再交 Metal、Shader 写者 | P1 分验 Memoryless、纹理数组、MSAA，P2 评估 Argument Buffers。每项单独提交开关条件、真实消费者和收益证据，允许有据保留基础实现。A7 |
| N03-M09 · P1 Planned | 对应后端与 P23、P24、[TD-025](../docs/engineering/TECH_DEBT.md) 交接。由正式入口维护人负责 `engine/runtime_2d/` 与项目构建器 | 从导出清单自动装配材质、能力和完整效果组，在正式 Player 验 Auto、CpuOnly、ForceGpu、重建与拒绝。手工注册夹具只计模块结果。A6 |
| N03-M10 · Planned | M04 与本批启用项交回，P25 独立复核人，N04 集成人 | 重建本批同源制品并重跑 A0–A4 及对应增强行。粒子按 [V01、V07、V12、V17](../docs/engineering/PRESENTATION_ACCEPTANCE.md)交回，保留 V12 配对实验。按 A8 交回证据、失败项、撤回结果与缺口。基础包、增强实验、正式发行分开判定 |

## 3. 可复跑入口

从 GameEngine 根目录执行。下列 PowerShell 示例在仓外建立独立的主机契约构建目录。已有测试只覆盖已有契约，各子项须添加矩阵中尚未覆盖的用例。

~~~powershell
python -B shells/ios/test_export_ios.py -v
python -B -m unittest discover -s tools/project_builder -p "test_toolchain_lock.py"
python -B -m unittest discover -s tools/shader_compiler -p "test_metal*.py" -v
$out = Join-Path $env:TEMP ("nova-n03-" + [guid]::NewGuid().ToString())
cmake -S engine/rendering/rhi/backends/metal/tests -B $out -G Ninja -DCMAKE_CXX_COMPILER=g++ -DCMAKE_BUILD_TYPE=Release
cmake --build $out
ctest --test-dir $out -R '^nova_metal_contract$' --no-tests=error --output-on-failure
python scripts/check_docs.py
python -B -m unittest discover -s scripts -p "test_*.py"
~~~

逐条核对退出码和跳过原因。Windows 主机只能验证契约和可执行的工具用例。Mac 按 [iOS 导出说明](../shells/ios/README.md)核对实装清单、签名身份与归档参数，重跑上面的 Apple 工具链用例、真机库和模拟器错库对照，执行 [N03 验收](../docs/engineering/RENDERING_ACCEPTANCE.md#ios-metal-兼容性)。记录实际运行命令和制品摘要，不在仓内存放证书、私钥、构建缓存或设备原始输出。

交付按[证据模板](../docs/templates/EVIDENCE.md)和[完成标准](../docs/engineering/DEFINITION_OF_DONE.md)记录。复测保留首次失败并追加同条件结果。公共契约有变化时先写影响与迁移方案，再由各后端消费者同版复核。未完成正式包实测时保留 N03 / N04 缺口。
