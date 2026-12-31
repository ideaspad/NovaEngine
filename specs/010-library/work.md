# LIB 执行子项与失败验收

[开发交接](plan.md) · [父包和前置](tasks.md) · [首项](contracts/first-consumer.md) · [传输样本](contracts/language-sample.md) · [资源样本](contracts/project-sample.md) · [功能组与具体设计](../coverage.md) · [验收场景](spec.md)

子项继承父包前置。组内默认互斥。07、13 在父包已保留范围内按下文分端登记。专用环境列为资源类别，开工前落实到具体设备、进程和输出目录。估算沿用[工作规则](../../docs/engineering/WORK.md)。初始状态没有任何实现或设备验收结论。

| 子项 | 交付 | 附加前置 | 正常用例 | 反例与恢复要求 | 规模 | 环境 | 状态 | 负责人 | 证据 |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| LBBASE-01 | 最小库与外部消费者 | - | 隔离安装前缀逐头编译，双实例独立启停 | 错版在实例分配前拒绝，提前释放保留所有权，旧令牌失效 | 2 | - | Done | lib26-lead | [本包证据](evidence/TASK-010-01.md) |
| LBBASE-02 | 跨包契约样本 | LBBASE-01 | 交付启动清理、帧凭据和批量互操作样本 | 篡改版本、尺寸或代次，在首次副作用前拒绝 | 2 | - | Done | lib26-lead | [本包证据](evidence/TASK-010-01.md) |
| LBFRAME-01 | 应用接管推进 | - | 两种 Host 调用次序一致，游戏可不推进 | 拒绝重入和重复收尾，开帧失败不消费输入 | 2 | - | Done | lib26-lead | [本包证据](evidence/TASK-010-02.md) |
| LBFRAME-02 | 输入与完成队列 | LBFRAME-01 | UI 与游戏路由分离，回调产生的新结果延后，恢复重置基线 | 失焦撤销旧输入，取消和迟到完成仅结算一次 | 2 | - | Done | lib26-lead | [本包证据](evidence/TASK-010-02.md) |
| LBFRAME-03 | 停止和部分失败 | LBFRAME-02,LBMOD-02 | 组合手写模块验证第二个准备失败及应用清理次数 | 抛错仍收尾，超时报告持有者，不重复外部副作用 | 2 | - | Done | lib26-lead | [本包证据](evidence/TASK-010-02.md) |
| LBMOD-01 | 生成装配表 | - | 共用类型身份，分目标注册，项目模块无需修改核心 | 缺提供者、重复提供者和链接环指出冲突来源 | 2 | - | Done | lib26-mod | [本包证据](evidence/TASK-010-03.md) |
| LBMOD-02 | 注册与实例分离 | LBMOD-01 | 按依赖准备两个实例，独立释放 | 等待环报告完整路径，准备失败无半实例暴露 | 2 | - | Done | lib26-mod | [本包证据](evidence/TASK-010-03.md) |
| LBTYPE-01 | 声明与生成 | - | 按手写扩展生成访问、资源校验与绑定，V03 本地回读 0.25 | 拒绝重复字段、复用退役号和缺实现，报告影响范围 | 2 | - | Done | lib26-metadata | [本包证据](evidence/TASK-010-04.md) |
| LBTYPE-02 | 独立 SDK | LBTYPE-01 | 隔离源码与私有头，逐头编译后用最小原生 SDK 链接运行 | 错签名或摘要拒绝，开发字段不进入发行接口 | 2 | - | Done | lib26-sdk | [本包证据](evidence/TASK-010-04.md) |
| LBWORLD-01 | 实体与组件寿命 | - | 冻结世界也能显式提交，卸载保留外部对象变换，多实例按身份移除 | 跨世界引用、旧组件和成环挂接拒绝 | 2 | - | Done | lib26-world | [本包证据](evidence/TASK-010-05.md) |
| LBWORLD-02 | 创建与覆盖 | LBWORLD-01 | 代码和解码结果走同一工厂，重复实例化可独立覆盖 | 最后字段错误无部分对象进入活动集合 | 2 | - | Done | lib26-prefab | [本包证据](evidence/TASK-010-05.md) |
| LBWORLD-03 | 直接批量与多视口 | LBWORLD-02 | 冻结战斗，预览推进一次，直提无实体，混排画序与提交记录相符 | 旧资源提交失败，双视口不重复推进 | 2 | - | Done | lib26-direct | [本包证据](evidence/TASK-010-05.md) |
| LBLANG-01 | C 边界与生成绑定 | - | 核对对齐、偏移、UTF-8 长度与错误映射 | 溢出、末项过期、输出不足拒绝整批且无越界 | 2 | - | Done | lib26-language | [本包证据](evidence/TASK-010-06.md) |
| LBLANG-02 | 首个 C# 应用 | LBLANG-01 | CoreCLR 进入 Frame，经 SDK 提交并有序退出 | 缺程序集或入口时报错，托管异常不穿越边界 | 3 | Windows-CoreCLR | Done | lib26-win | [本包证据](evidence/TASK-010-06.md) |
| LBLANG-03 | 退出与批处理成本 | LBLANG-02 | 测调用数、分配、复制及尾延迟，解绑后可重启 | 旧委托、取消结果与重入不得操作新实例 | 2 | Windows-CoreCLR | Done | lib26-bench | [本包证据](evidence/TASK-010-06.md) |
| LBPORT-01 | Windows 首接样本 | - | 原生 Host 进入 CoreCLR 并返回数组结果 | 缺组件不能换语言冒充成功 | 3 | Windows-CoreCLR | Done | lib26-win | [本包证据](evidence/TASK-010-07.md) |
| LBPORT-02 | 浏览器托管验证 · 移动实机 | - | 移动真浏览器与桌面共用同一制品，异步首帧与回调可用 | 阻塞页面、仅有模板或扩容后仍写旧视图均失败 | 3 | Web-managed | Done | lib27-coord | [本包证据](evidence/TASK-010-07.md) |
| LBPORT-03 | iOS 托管验证 | - | 真机运行裁剪后的应用入口并接回调 | 丢入口或只能在模拟器执行则保留阻塞 | 3 | iOS-managed | Planned | - | - |
| LBPORT-04 | Android 托管验证 | - | 真机完成加载、暂停与恢复 | 旧代回调进入新实例即失败 | 3 | Android-managed | Done | lib27-coord | [本包证据](evidence/TASK-010-07.md) |
| LBPORT-05 | 浏览器托管验证 · 桌面 | - | 在桌面浏览器实跑 07 同一 Web 清单，验异步帧、扩容前后向量与回调 | 旧视图失效，替换部署文件必须拒绝并还原复跑 | 2 | Web-desktop-managed | Done | lib27-coord | [本包证据](evidence/TASK-010-07.md) |
| LBASSET-01 | 身份与直接编辑 | - | 冷读样本工程，带侧车移动后同 GUID 和 Key 可解析 | 冷构建不发号，缺身份、重复或旧 Key 改绑拒绝 | 2 | - | Done | lib26-asset | [本包证据](evidence/TASK-010-08.md) |
| LBASSET-02 | 引用与退役 | LBASSET-01 | 成组复制只重映射组内关系，按字段查引用者 | 删子项仍被引用、退役号复用或合并冲突阻止发布 | 2 | - | Done | lib26-asset | [本包证据](evidence/TASK-010-08.md) |
| LBCOOK-01 | 工程与导入图 | - | 选模块，展开动态集合和启动强依赖闭包，移走按需包仍可解析启动项 | 缺类型、非法环或未声明目标定位源字段，不发布坏目录 | 2 | - | Done | lib26-lead | [本包证据](evidence/TASK-010-09.md) |
| LBCOOK-02 | 增量与目录读回 | LBCOOK-01 | 同源 Native 与 Web 冷构建和增量导出，读回分包目录与影响集 | 只变 GUID 不误用缓存，截断包不替换上次产物 | 2 | - | Done | lib26-lead | [本包证据](evidence/TASK-010-09.md) |
| LBCOOK-03 | 外部工程交付 | LBCOOK-02 | 隔离源码和缓存，仅用分发包及声明依赖逐头编译、链接、导出并读回 | 漏 Schema 工具、许可或隐含源码路径时拒绝，恢复依赖重跑 | 2 | - | Done | lib26-lead | [本包证据](evidence/TASK-010-09.md) |
| LBRES-01 | 请求与驻留 | - | 首包可用，按需分包，合并请求且独立取消 | 缺包、损坏和超预算可区分，失败后归还预算 | 2 | - | Done | lib26-lead | [本包证据](evidence/TASK-010-10.md) |
| LBRES-02 | 候选与帧生效 | LBRES-01 | 暂停泵送候选，冻结和离屏引用一起预检，按实际帧切版 | 末项失败保留活动版，切回同目录后仍拒旧批次 | 2 | - | Done | lib26-lead | [本包证据](evidence/TASK-010-10.md) |
| LBRES-03 | 设备与退役 | LBRES-02 | 等待完成和最后读者后回收，恢复后再次真实绘制 | 丢设备后旧回调只清理，恢复不重放游戏 | 3 | GPU-recovery | Done | lib26-lead | [本包证据](evidence/TASK-010-10.md) |
| LBDEV-01 | 公开查询 | - | 列出签名、约束、能力与可运行示例，复跑 V03 的授权读写 | 未注册与未就绪分列，缺失数据不能当零 | 2 | - | Done | lib26-session | [本包证据](evidence/TASK-010-11.md) |
| LBDEV-02 | 命令与回执 | LBDEV-01 | 同一实例单步一次应用帧，重复命令至多生效一次 | 错版、旧会话、失焦与停止不泄漏输入或恢复已停止应用 | 2 | - | Done | lib26-session | [本包证据](evidence/TASK-010-11.md) |
| LBTRACE-01 | 同帧截取和查询 | - | 按提交序号、冻结视口和来源映射定位对象、字段或标签 | 过期帧、透明叠加与缺映射不虚构唯一来源 | 3 | GPU-trace | Done | lib26-lead | [本包证据](evidence/TASK-010-12.md) |
| LBTRACE-02 | 修改到可见 | LBTRACE-01 | 经授权换图和实例覆盖分开验，回查原会话版本与实际使用帧 | 上传失败、只有构建日志或重启新进程不能报原局生效 | 3 | GPU-trace | Done | lib27-coord | [本包证据](evidence/TASK-010-12.md) |
| LBSHIP-01 | Windows 与 D3D12 | LBPORT-01 | 正式 SDK 接入 Win32，复跑输入、重建与成本 | 仅托管样本或无硬件呈现不通过 | 3 | Windows-CoreCLR | Done | lib27-coord | [本包证据](evidence/TASK-010-13.md) |
| LBSHIP-02 | iOS 与 Metal | LBPORT-03 | 按 ADR-0031 分验部署、签名、设备与呈现 | 调试新机结果不外推至低版本系统 | 3 | iOS-devices | Planned | - | - |
| LBSHIP-03 | Web 桌面实际运行 | LBPORT-05 | 正式 WASM 开发与发行制品在桌面浏览器实跑并冻结清单 | 模板、无头或软件后端不通过，丢上下文后必须恢复 | 3 | Web-desktop | Done | lib27-coord | [本包证据](evidence/TASK-010-13.md) |
| LBSHIP-04 | Android 与双后端 | LBPORT-04 | 真机分测 GLES3 与同一 Vulkan 包的 1.1 基础、1.3 增强 | 能力缺失明确拒绝，禁止切换 GLES 冒充 Vulkan | 3 | Android-devices | Blocked | lib27-coord | [本包证据](evidence/TASK-010-13.md) |
| LBSHIP-05 | Web 移动浏览器实机 | LBPORT-02,LBSHIP-03 | 使用桌面同一套 WASM 制品在 Android Chrome 与 iOS Safari 分列验收触摸、旋转、页面及上下文恢复 | 缺任一实机、换包或以桌面仿真代替均不通过 | 3 | Web-devices | Blocked | lib27-coord | [本包证据](evidence/TASK-010-13.md) |
| LBAUDIT-01 | 发行隔离 | - | 逐目标查链接、符号、资产清单与运行入口 | 控制端、开发映射或私有依赖残留均阻塞 | 2 | - | Planned | - | - |
| LBAUDIT-02 | 迁移与回归对照 | LBAUDIT-01 | 退役旧入口后重建，复跑受影响的 13 用例及逐端发行隔离，核对新制品摘要 | 缺消费者替代、失败输入或目标证据不得宣称迁完 | 2 | - | Planned | - | - |

记录时把反例中的故障移除，验证下一次真实操作或重建后的明确状态。测试夹具和真实路径不可混记。主任务完成需包含独立消费者与原始证据，详见[完成条件](plan.md#交付和复核)。

## 分端写入范围

以下行只细分本包已登记的目录。每端的实现、测试和证据可独立推进，包级公共契约由集成负责人串行交接。设备栏是排期类别，实际预约还须按物理设备、进程和输出路径去重。某端缺条件时只阻塞该子项，父包保持 Active，不能提早关闭。原 LBSHIP-01 的 Android 验收移至 LBSHIP-04，Windows 保留原号。

| 分端子范围 | 并行子项 |
| --- | --- |
| tests/library/managed/windows/,probes/library_managed/windows/ | LBPORT-01 |
| tests/library/managed/web/,probes/library_managed/web/ | LBPORT-02 |
| tests/library/managed/ios/,probes/library_managed/ios/ | LBPORT-03 |
| tests/library/managed/android/,probes/library_managed/android/ | LBPORT-04 |
| tests/library/managed/desktop/ | LBPORT-05 |
| shells/windows_dx12/,templates/library/windows/,engine/modules/coreclr/,tests/library/platform/windows/,ci/library/windows/ | LBSHIP-01 |
| shells/ios/,templates/library/ios/,engine/modules/managed/ios/,tests/library/platform/ios/,ci/library/ios/ | LBSHIP-02 |
| shells/web/,templates/library/web/,engine/modules/managed/web/,tests/library/platform/web/,ci/library/web/ | LBSHIP-03 |
| shells/android/,templates/library/android/,engine/modules/managed/android/,tests/library/platform/android/,ci/library/android/ | LBSHIP-04 |
| tests/library/platform/mobile_web/,ci/library/mobile_web/ | LBSHIP-05 |

**2026-12-27 分端前置**　13 各行共用 06、10、12，再等本行列出的 07 结果。原 LBPORT-02 的手机预约和未完复核留在原号，桌面部分独立记为 LBPORT-05。原 LBSHIP-03 负责桌面与同版交付，移动复测单列 LBSHIP-05。两个阶段分别冻结各自的 Web 制品，任一阶段重建后必须按新摘要重验对应的桌面和移动记录。没有实机不占用设备或虚报通过。Windows、Web 共用的项目、构建入口与模板由 13 集成者另行逐路径登记，分端写者不交叉修改。

**07 和 13 的区别**　07 各端从 01 的只读传输向量开始，验证最小托管路径。13 逐端实现正式适配、必要的入口保留与裁剪、绑定和壳接入。在同一项目分别运行无 VM 原生对照和同源 C# 游戏，按[平台矩阵](../../docs/architecture/target/platforms.md)记录实际执行后端、发布制品、SDK 调用、输入、换装、恢复和成本。某端只完成原生路径或托管探针仍不通过。

**R01 集成整改**　[影响与迁移](contracts/integration-r01.md)涵盖本表各包的补充回归。既往验收状态仅对应原批次。

**R02 游戏集成**　[范围与迁移](contracts/integration-r02.md)覆盖 World、托管、表现、构建及设备验证。

**R03 通用工程**　[影响与验收](contracts/integration-r03.md)覆盖单包工具链和运行链复验。
