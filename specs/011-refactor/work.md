# REF 可执行子项

[开始工作](plan.md) · [工作包](tasks.md) · [输入与验收](spec.md) · [主责范围](../coverage.md) · [契约](contracts/README.md)

每行继承父包依赖和责任角色。按[统一估算](../../docs/engineering/WORK.md)填写规模 1、2、3，单目标初估分别为 0.5–1、1–3、3–5 人日，不含设备等待、跨组复核与失败返工。超出范围时先继续拆项。环境列只标明需要单独排他的资源，实际机器与目录另登记。每行均要留下失败输入、修复及下一次操作，移交规则见[执行计划](plan.md)。

| 子项 | 交付 | 附加前置 | 正常用例 | 反例与恢复要求 | 规模 | 环境 | 状态 | 负责人 | 证据 |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| RFBASE-01 | 对照工程与输入 | - | 还原普通 Windows C# 工程，记录宿主、SDK、内容和运行成本 | 移除专用测试目录后仍能启动，缺运行条件单列 | 2 | - | Done | ref-game | [本包证据](evidence/TASK-011-01.md) |
| RFBASE-02 | 独立判定器 | RFBASE-01 | Circuit 同起点向右两步立即检查胜负，再撤销。双卡保存失败和成功回执 | 移动插座使箱位相同而结果相反，删掉业务断言必须使验证失败 | 2 | - | Done | ref-game | [本包证据](evidence/TASK-011-01.md) |
| RFTYPE-01 | 公开声明清单 | - | 将 Health、Halo 的字段号、名称、默认值、单位及权限导出给原生和 C# | 同名映射多号、退役号复用均拒绝，修复后重导出 | 2 | - | Done | ref-types | [本包证据](evidence/TASK-011-02.md) |
| RFTYPE-02 | 派生 Schema 和查询 | RFTYPE-01 | 检查器、补全与开发加载读同一份声明，旧名读入映射到原号 | 改名无映射拒绝，验证原始默认值 0.1 可写回，越界定位字段 | 2 | - | Done | ref-types | [本包证据](evidence/TASK-011-02.md) |
| RFTYPE-03 | 契约版本与裁剪 | RFTYPE-02 | 只导出选中模块，新项目组件从公开声明进入目录 | 缺提供方、签名变化或裁剪丢类型在实例化前报错，补回重试 | 2 | - | Done | ref-types | [本包证据](evidence/TASK-011-02.md) |
| RFDATA-01 | 解析与局部保存 | - | 严格 JSON 解析，索引有序节点、组件、发射器和源区间 | 重复键、未知字段、数值型 ID 拒绝，修复后保留未改文本 | 2 | - | Done | 0995209c-aea7-45f5-bca2-0816fc1192fe | [本包证据](evidence/TASK-011-03.md) |
| RFDATA-02 | 图引用与覆盖 | RFDATA-01 | 同模板两个放置点，移动和改名后按稳定 ID 覆盖右侧字段 | 环、退役切片、同层冲突或悬空放置阻止发布，修正重试 | 3 | - | Done | 0995209c-aea7-45f5-bca2-0816fc1192fe | [本包证据](evidence/TASK-011-03.md) |
| RFDATA-03 | V05 工程转换 | RFDATA-02 | 对副本转换并比对身份账、依赖、默认值和实例数量 | 旧字段号无映射停止并列出位置，旧工程可继续读取 | 2 | - | Done | 0995209c-aea7-45f5-bca2-0816fc1192fe | [本包证据](evidence/TASK-011-03.md) |
| RFLOAD-01 | 直读入口 | - | 从未打包工程用预编译开发宿主加载两份模板，记录文件读取和进程 | 断开构建工具和目录缓存仍能重载，首载缺引用给出源位置 | 3 | - | Done | 66117df4-d0dd-4b57-b98e-e08d4809bd2f | [本包证据](evidence/TASK-011-04.md) |
| RFLOAD-02 | 预览切换 | RFLOAD-01 | 保存普通字段只重建指定预览，跟踪保存至首个正确显示帧 | 半写文件或坏引用保留可操作旧视图，修复后仅发布一次 | 3 | - | Done | 66117df4-d0dd-4b57-b98e-e08d4809bd2f | [本包证据](evidence/TASK-011-04.md) |
| RFLOAD-03 | 交付一致性 | RFLOAD-02 | 独立打包，对比文件和包的身份、引用、数值、覆盖及实例化 | 篡改优化结果能定位输入，保留上个包再重试 | 2 | - | Done | 66117df4-d0dd-4b57-b98e-e08d4809bd2f | [本包证据](evidence/TASK-011-04.md) |
| RFCORE-01 | 原生最小闭包 | - | 仓外程序不链接 World、VM、UI、VFX 仍能画一个精灵并退出 | 故意加入隐式 Store 依赖时链接清单报警，移除后重验 | 2 | - | Done | 16179327-f25a-41e2-a7ec-63058f710127 | [本包证据](evidence/TASK-011-05.md) |
| RFCORE-02 | 批次和实体混排 | RFCORE-01 | 比较原生实体 A、直提 B、实体 C 的画序与资源占用 | 旧帧迟到或设备失效不能污染下一帧，恢复后重画 | 3 | - | Done | 16179327-f25a-41e2-a7ec-63058f710127 | [本包证据](evidence/TASK-011-05.md) |
| RFCORE-03 | 消除托管镜像前置 | RFCORE-02 | 同内容对比无对象直提、原生快照和混合提交的帧耗、调用与跟踪 | 漏画再恢复不能更改游戏状态，检查旧快照仍可读 | 2 | - | Done | 16179327-f25a-41e2-a7ec-63058f710127 | [本包证据](evidence/TASK-011-05.md) |
| RFSDK-01 | 组件与生命周期 | - | 首次激活、禁用再启用逐次核对回调。Destroy 当帧立即失活并退出查询，帧末提交移除 | 初始化失败不发布，回调抛错不重放业务，销毁后旧引用不可写 | 3 | - | Done | a4440453-13ed-4bad-9943-bd8dfd56afbf | [本包证据](evidence/TASK-011-06.md) |
| RFSDK-02 | 上下文和 Transform | RFSDK-01 | 分别驱动两个 World，保持世界变换换父，验证同型组件查询 | 跨 World、环、逆矩阵不存在、查询歧义均显式报告 | 2 | - | Done | a4440453-13ed-4bad-9943-bd8dfd56afbf | [本包证据](evidence/TASK-011-06.md) |
| RFSDK-03 | 可选框架消费者 | RFSDK-02 | 同一公开服务分别跑纯批次、C# 组件和混合工程 | 禁用框架仍可提交，私有入口依赖或每对象强制镜像判失败 | 2 | - | Done | a4440453-13ed-4bad-9943-bd8dfd56afbf | [本包证据](evidence/TASK-011-06.md) |
| RFSCENE-01 | 装入和实例化 | - | 主场景与附加场景各装一份房间。默认加载只替换主场景，附加场景与预览不变 | 第二组构造失败保留旧场景，修复后每个开关只控制本房间 | 3 | - | Done | a4440453-13ed-4bad-9943-bd8dfd56afbf | [本包证据](evidence/TASK-011-07.md) |
| RFSCENE-02 | 跨归属卸载 | RFSCENE-01 | 玩家跨归属跟随马车。分别显式销毁马车、卸载房间，均保留玩家世界变换及共享资源 | 同名重开后旧请求晚到不发布，取消与归还各一次 | 3 | - | Done | a4440453-13ed-4bad-9943-bd8dfd56afbf | [本包证据](evidence/TASK-011-07.md) |
| RFSCENE-03 | 运行时与定义分离 | RFSCENE-02 | 显式重建预览，活跃游戏保持状态，新实例读取新默认值 | 运行参数遮蔽改动时说明来源，不把瞬态数据写回模板 | 2 | - | Done | a4440453-13ed-4bad-9943-bd8dfd56afbf | [本包证据](evidence/TASK-011-07.md) |
| RFUI-01 | 布局与绑定 | - | 中文主题、字号、缩放及安全区变化后比较布局与点击区域 | 无效动作签名拒绝加载，恢复后保留可用焦点 | 3 | - | Done | 1d010cf2-ed16-4a36-8969-4cb46069fa10 | [本包证据](evidence/TASK-011-08.md) |
| RFUI-02 | 控件状态与列表 | RFUI-01 | 输入法组合、长列表复用、模态捕获和禁用态按顺序回放 | 旧图片晚到或关窗后释放不触发新项，恢复后点击一次 | 3 | - | Done | 1d010cf2-ed16-4a36-8969-4cb46069fa10 | [本包证据](evidence/TASK-011-08.md) |
| RFUI-03 | UI 实现对照 | RFUI-02 | 相同输入对照现有适配器和候选，归档来源、首帧和峰值 | 候选损失输入语义或超预算时保留基线并附失败用例 | 2 | - | Done | 1d010cf2-ed16-4a36-8969-4cb46069fa10 | [本包证据](evidence/TASK-011-08.md) |
| RFFX-01 | 发射器与时间 | - | 解析显式依赖，固定种子比较暂停、恢复、重画和多相机 | 依赖环或容量溢出按声明报告，修复后重试 | 3 | - | Done | 42d057e0-1bb6-4218-a7ec-8d82d281645e | [本包证据](evidence/TASK-011-09.md) |
| RFFX-02 | 共用快照合成 | RFFX-01,RFUI-01 | 用固定布局快照叠加底板、星光和中文前景，核对遮挡与命中 | 故意打乱插槽顺序可检出差异，恢复后只发射一次 | 3 | - | Done | 42d057e0-1bb6-4218-a7ec-8d82d281645e | [本包证据](evidence/TASK-011-09.md) |
| RFFX-03 | 效果实现对照 | RFFX-02 | 记录真实发射数、到期归零、合批和设备成本 | 质量降级超容差时拒绝切换，现有路径仍能回放 | 2 | - | Done | 42d057e0-1bb6-4218-a7ec-8d82d281645e | [本包证据](evidence/TASK-011-09.md) |
| RFOBS-01 | 能力目录和业务回执 | - | 从普通工程发现可用命令，重置、推进并查询业务状态 | 缺少业务回执标未知，模型测试不得报告设备命中 | 2 | - | Done | ref-observe | [本包证据](evidence/TASK-011-10.md) |
| RFOBS-02 | 实际坐标和同帧证据 | RFOBS-01 | 在 Windows 取得输入位置、命中对象、请求、画面贡献和读回 | 遮挡、视口变化和重挂载均使旧证据失去写入资格 | 3 | - | Done | ref-observe | [本包证据](evidence/TASK-011-10.md) |
| RFOBS-03 | 重试和取消 | RFOBS-02 | 同一命令重试只返回原回执，断线恢复后能查询进度 | 读回失败只补采画面，确认发奖次数不增加 | 2 | - | Done | ref-observe | [本包证据](evidence/TASK-011-10.md) |
| RFEDIT-01 | 只读影响分析 | - | 从原帧反查放置链、实际生效值、引用数和可写覆盖 | 禁止把动态工厂结果、共享模板或歧义目标当作局部字段 | 2 | - | Done | 70e2933d-6107-4a1d-b581-5ae72a0b7982 | [本包证据](evidence/TASK-011-11.md) |
| RFEDIT-02 | 隔离提案 | RFEDIT-01 | 把右侧 opacity 调为 0.5，比较字节范围、语义差异与预览 | 注入越界编辑、坏引用和运行覆盖，失败不动工作区 | 3 | - | Done | 70e2933d-6107-4a1d-b581-5ae72a0b7982 | [本包证据](evidence/TASK-011-11.md) |
| RFEDIT-03 | 并发合入 | RFEDIT-02 | 复核写集与读取过的依赖，合入后从磁盘再读 | 并发删除字段或同值换版使旧提案失效，重新定位后再验 | 2 | - | Done | 70e2933d-6107-4a1d-b581-5ae72a0b7982 | [本包证据](evidence/TASK-011-11.md) |
| RFBOOT-01 | 宿主与业务分离 | - | 固定 Windows 宿主、绑定和内容，随后独立生成规则 B | 缺依赖、坏签名及新字段要求均保留 A，合法版本再试 | 3 | - | Done | 13547f12-105f-45aa-b5f9-fff9cb0881f8 | [本包证据](evidence/TASK-011-12.md) |
| RFBOOT-02 | 启动恢复记录 | RFBOOT-01 | 切换前后分别测阈值，确认后离线重启继续用 B | 确认前各阶段中断后重启回到 A，坏版不循环尝试 | 3 | - | Done | 13547f12-105f-45aa-b5f9-fff9cb0881f8 | [本包证据](evidence/TASK-011-12.md) |
| RFPORT-01 | Windows 执行 | - | 独立游戏验证 A、B 的实际执行入口和版本 | 换配置或重编宿主不计，错误候选回退再试 | 2 | Windows-host | Done | 287080c4-3af8-4cf8-9e62-c15e49ac5b96 | [本包证据](evidence/TASK-011-13.md) |
| RFPORT-02 | Android 执行 | - | 签名实机核实相同宿主切换规则并离线启动 | 裁剪丢入口或更新中断时恢复，渠道条件单列 | 3 | Android-devices | Done | ref_android | [本包证据](evidence/TASK-011-13.md) |
| RFPORT-03 | iOS 执行 | - | 在 iPhone 与 iPad 证明固定宿主可以选择不同业务 | 整包 NativeAOT 重建不得计入，缺签名或渠道条件分列 | 3 | iOS-devices | Planned | - | - |
| RFPORT-04 | Web 执行 | - | 桌面和移动浏览器验证同一制品、缓存选择和重载 | 旧缓存混装时只启动完整旧组合，恢复后能重试 | 3 | Web-devices | Planned | - | - |
| RFPORT-05 | 四端发布条件 | RFPORT-01,RFPORT-02,RFPORT-03,RFPORT-04 | 逐目标记录分发渠道、复核依据、制品和恢复结论 | 缺许可或技术实测均保留缺口，禁止以配置替代逻辑更新 | 2 | - | Planned | - | - |
| RFFLOW-01 | 真实游戏组合 | - | 仓外工程使用公开入口装入两张同源卡片，改右侧并确认左侧和模板 | 失效覆盖、坏引用、合成遮挡分别定位，修复后原输入通过 | 3 | - | Done | d39060c2-a42d-4aa9-bb7a-06d1689cd43e | [本包证据](evidence/TASK-011-14.md) |
| RFFLOW-02 | 交互与表现 | RFFLOW-01 | 重放禁用、失败、成功，核对业务计数、十二颗星和到期回收 | 截帧失败后重试不重复发奖，错误断言必被独立检查捕获 | 3 | - | Done | d39060c2-a42d-4aa9-bb7a-06d1689cd43e | [本包证据](evidence/TASK-011-14.md) |
| RFFLOW-03 | 盲测与成本 | RFFLOW-02 | 保留原工具对照，用另一组任务比较耗时、上下文、重试和人工介入 | 出现错误成功或未授权写入即停止切换，保留样本复测 | 3 | - | Done | 1bc89d64-3e71-48d1-ad1f-04f800f0e8ad | [本包证据](evidence/TASK-011-14.md) |
| RFCUT-01 | 安装和模板接入 | - | 迁移一个样例，独立团队仅从安装包建工程，验证可省略框架 | 缺私有目录或离开源码树仍能启动，漏装组件有定位 | 3 | - | Planned | - | - |
| RFCUT-02 | 同批交付与剔除 | RFCUT-01 | 正式宿主复跑冷启、资源、合成和四端矩阵，复核渠道条件，反查开发入口 | 注入开发依赖可被识别，坏业务与内容分别回退 | 3 | - | Planned | - | - |
| RFCUT-03 | 退役和复验 | RFCUT-02 | 移除有替代证据的旧入口，干净重建并复跑受影响矩阵后切默认 | 复跑缺项则暂停切换，恢复整组源码与工具并保留失败输入 | 3 | - | Planned | - | - |

## 同一子项的协作分工

父包和子项负责人承担交付，专人维护互斥的测试或实现文件。共同验收仍按原子项计数。具体清单以该行内的独立预约为准。

| 子项与协作编号 | 写入边界 | 串行交接 |
| --- | --- | --- |
| RFCORE-01-EXPORT、RFFLOW-01-EXPORT | 同一执行人串联维护 `engine/library/direct/` 和 `engine/library/direct_preview/` 两个既有 CMakeLists.txt 与对应的包配置模板。新增 `tests/refactor/native/test_desktop_targets.py` | 限定已有 Windows 桌面 x64 条件。保留系统、MSVC、架构、构建档与导入边界反例，独立重验，不调整旧审核工具 |
| RFCORE-01-SURFACE | `tests/refactor/native/test_sdk_surface.py` | 用现有审核器同时检验 9 个 LIB 包及 5 个 REF 扩展的公有头、包含关系和导出，防止重现仅核对旧清单的漏检 |
| RFCORE-01-EXPORT-QA | 仓外专用目录，仅复核已交付的 Direct 和安装前缀，不改既有构建或审计工具 | 扩充至 14 个包的导出检查，核对 Win32、MSVC 的真实目标限制、独立公有头及失败输入。先用副本验证消除误报的路径 |
| REF-HANDOFF | 集成负责人复领 README.md、docs/INDEX.md 和 docs/architecture/ 下的 agent-native.md、agent-validation.md | 对照已交还的 REF-DOC-INTEGRATION、REF-DOC-AGENT 和同一基线。只维护实现入口、证据与限制，保留旧阶段状态及独占交接 |
| REF-LOCAL-TESTS | 集成负责人维护 `tests/refactor/check.py` 和 `tests/refactor/test_check.py`，只运行登记的本地测试 | 同名模块分进程运行，报告通过、跳过与失败，不替代各包独立复核和实机验收 |
| REF-LOCAL-CAPTURES | 集成负责人维护 `tests/refactor/test_captures.py` 中的封存画面和逐帧计时复查 | 本机回归按调用者提供的输入与摘要离线复核，不启动设备或执行写操作 |
| REF-LOCAL-PORTS | 集成负责人维护 `tests/refactor/test_startup_captures.py` 的各端回执对照 | 只读采集归档。分别核对应用、离线准备和浏览器结果，不连接设备或推断渠道资格 |
| REF-LOCAL-INTERVALS | 集成负责人维护 `tests/refactor/frame_intervals.py` 的帧间隔分析 | 只读原始时间戳，区分帧内、帧外和文件缓冲分界，不调整正式采集门槛 |
| REF-LOCAL-VERSIONS | 集成负责人维护 `tests/refactor/frame_versions.py` 与 `tests/refactor/test_frame_versions.py` | 对两版完整录制的同一算法按实际相同工作量重算成本，保留各自尾部，不改原验收与默认值 |
| REF-TEST-TOOLS-PROBE | 集成负责人按次预约本机 GPU 与回环端口 | 只检查工具环境，结束后释放资源。保留工具错误与输入，不把试运行计为任务 |
| REF-TEST-TOOLS | 仅集成负责人使用按次隔离的仓外测试工具目录，登记来源、版本和摘要 | 不使用真实项目做在线推理，不接触封存题。公开材料仅用于核对环境。正式对照须通过前置且由独立验收方另行冻结 |
| REF-LOCAL-FIXTURE | 集成负责人维护 `tests/refactor/prepare_cards.py` | 在仓外调用现有声明导出和测试工程生成入口，允许本机回归从零准备，既有资产改值无需再执行 |
| RFCORE-01 与 RFCORE-01-LINK | 主责维护独立绘制入口、消费者、CMake、运行脚本。链接复核工具由 ref-link 在 `tests/refactor/native/` 单独维护 `link_audit.py` 与 `test_link_audit.py` | 核对链接命令、映射、导入，再由主责运行正反例，第三人独立验收 |
| RFCORE-01-SDK | `engine/library/direct/CMakeLists.txt` 和 `engine/library/direct/NovaDirectConfig.cmake.in` | 向主责交接安装路径、配置选项与独立目标 |
| RFCORE-01-INPUT | `tests/refactor/native/assets.py` 和 `tests/refactor/native/assets.hpp` | 提供 SDK 所需资源输入和读取接口，仅使用租约与公开标识 |
| RFCORE-02 主责 | 主责维护 `tests/refactor/native/mixed/` 下 main.cpp、CMakeLists.txt、run.py | 下列三人先交回各自文件，主责再验完整程序与受控失效 |
| RFCORE-02-SDK | 上述目录中 sdk.py | 安装原生所需公开目标，区分普通与注入档 |
| RFCORE-02-LINK | 上述目录中 link_audit.py、test_link_audit.py | 仅允许一份图形实现，验证两种链接顺序 |
| RFCORE-02-SCENE | 上述目录中 scene.hpp、scene.cpp | 构造 A 和 C 的实体、快照及退役对照 |
| RFCORE-03 主责 | `tests/refactor/native/compare/` 的 main.cpp、CMakeLists.txt、run.py | 同一业务输入分别验证直提、原生、混合、既有模板镜像，统一接入以下五组文件 |
| RFCORE-03-SDK | 上述目录 sdk.py | 安装两组 Shipping 目标和相同托管服务 |
| RFCORE-03-SCENE | 上述目录 scene.hpp、scene.cpp | 走原生快照并核对旧变换 |
| RFCORE-03-MANAGED | 上述目录 Managed.cs、Managed.csproj、managed.py、managed.hpp、managed.cpp | 同一游戏调用 NovaLangGame 并交回批次 |
| RFCORE-03-METRICS | 上述目录 metrics.py 和 test_metrics.py | 汇总逐帧耗时、复制字节和调用数 |
| RFCORE-03-ALLOC | 上述目录 alloc.cpp、alloc.py | 独立诊断精简路径工作数组，不改普通构建 |
| RFCORE-03-ORDER | 主责在上述 compare/order/ 维护 main.cpp、CMakeLists.txt、run.py，SDK 协作者 RFCORE-03-ORDER-SDK 只写 sdk.py | 逐项比对同色同图时的真实来源和画序 |
| RFCORE-03-SCRATCH | `engine/library/direct/` 私有实现及分配诊断 | 对照 03 的工作数组高水与复用，不改公共 ABI，重验独立安装程序 |
| RFDATA-01 主责 | `tools/asset_baker/nova_baker/structured_asset.py` 与 `tests/refactor/data/` 的结构样本和检查 | 用公开类型目录校验结构、默认值、权限、编号及局部编辑 |
| RFDATA-01-JSON | `tools/asset_baker/nova_baker/source_json.py` 与 `tests/refactor/data/test_source_json.py` | 严格词法、键值的 UTF-8 字节区间与保真替换，交由主责复验 |
| RFDATA-02 主责 | structured_graph.py 及其独立单测 | 解析放置、覆盖、同层冲突与完整引用链 |
| RFDATA-02-ID | asset_identity.py 与独立单测 | 解析身份历史、资源引用与切片并拒绝退役项 |
| RFDATA-02-FIXTURE | `tests/refactor/data/` 的 card_fixture.py 和 test_card_fixture.py | 共享双卡工程作为开发读取与发行比对输入 |
| RFDATA-03 主责 | `tools/asset_baker/nova_baker/` 的显式迁移与 `tests/refactor/data/` 对照 | 仅处理快照副本，不接入开发重载 |
| RFDATA-03-OLD | `tests/refactor/data/` 中 v05_source.py、test_v05_source.py | 原工程和目录读回，独立核对默认值、依赖和身份 |
| RFDATA-03-NATIVE | 同目录 run_v05_native.py | 不改旧原生程序，加载同一批旧 NBL1 做实例化对照 |
| RFLOAD-01 主责 | `engine/bridges/resources/PreviewLoader.cs` 和 `tests/refactor/load/` 中的 Host.cs、Host.csproj、CardGame.cs、run.py、test_load.py、README.md | 组合开发宿主，显式加载两张卡片，用公开游戏回调核对实际读入、错误和重试 |
| RFLOAD-01-STORE | `engine/asset/preview/` 中 SourceStore.cs、SourceIdentity.cs 与 `tests/refactor/load/identity/` | 读取稳定身份、资源、历史和依赖，限定工程根 |
| RFLOAD-01-GRAPH | 上述 preview 目录中 AssetReader.cs、AssetGraph.cs 与 `tests/refactor/load/graph/` | 保留放置链与有效值来源，对照已签收结构和覆盖解析 |
| RFLOAD-01-FIELD | 上述 preview 目录中 FieldCatalog.cs 与 `tests/refactor/load/fields/` | 按选定声明校验类型、默认值、读写范围与精度 |
| RFLOAD-01-PREP | 上述 load 目录中 prepare.py、test_prepare.py | 隔离编译，先准备工程，移走导出与构建工具再启动 |
| RFLOAD-02 主责 | PreviewLoader.cs、CardGame.cs 与 `tests/refactor/load/windows/` 的 Game.cs、Game.csproj、README.md | 局部切换、代次与状态保留。明确区分 UI 与 Scene 两个 17 的绑定 |
| RFLOAD-02-STORE | SourceStore.cs 和上述 identity 目录 Program.cs、test_identity.py | 受影响读集、迟到请求和提交复核 |
| RFLOAD-02-SURFACE | 上述 windows 目录的 preview_surface.hpp、preview_surface.cpp | 原图解码上传、设备回读、提交与退役 |
| RFLOAD-02-WIN | 同目录 native_main.cpp、preview_bridge.cpp、preview_bridge.hpp | 复用已验窗口，转发输入和真实游戏帧 |
| RFLOAD-02-BUILD | 同目录 build.py、test_build.py、CMakeLists.txt | 冻结程序与独立开发桥，重载不再构建 |
| RFLOAD-02-SOURCE | 同目录 inspect_frame.py、test_inspect_frame.py | 核对输入所用布局、绘制来源、帧和读回 |
| RFLOAD-02-DRIVE | 同目录 drive.py、test_drive.py | 操作时序、故障恢复、正确显示帧计时与反例 |
| RFLOAD-02-LAYOUT | 上述 preview 目录 FieldCatalog.cs、AssetReader.cs 和 `tests/refactor/load/fields/` 的 Fields.cs、run.py | 重用精确 binary32 换算，覆盖宽度中点的实际命中和下溢边界。主责在 CardGame.cs 消费同一结果 |
| RFLOAD-02-BURST | `tests/refactor/load/PreviewBurst.cs` | 用现有 VfxPool 按游戏事件、实例代次与种子对照成功、失败、时钟和源值重载 |
| REF-FORMAT-TYPES | `tests/refactor/types/consumer.cpp` | 按已签收内容核对词法单元，套用 .clang-format，重跑原声明消费者及受影响项 |
| REF-FORMAT-NATIVE | 仅 `engine/rendering/library/src/graphics.cpp` 的本次 SubmitDirect 返回语句，以及 `tests/refactor/native/` 的 assets.hpp、main.cpp、mixed/main.cpp、mixed/scene.hpp、mixed/scene.cpp、compare/managed.cpp、compare/scene.cpp | 与 RFSDK-03 串行交接，保留原有图形文件其他区域，独立测链接与帧，附原批次及复跑结果 |
| REF-OPEN-BRACE | 仅 `engine/rendering/library/src/graphics.cpp` 上述本轮 OpenDirect 和 Open 签名后的左花括号 | 把两条预处理分支共用的函数体放在条件之后，防止后续平台分支被格式工具错误识别。两种条件均保留同样语句，重跑 RFCORE 与 RFSDK 消费者 |
| REF-FORMAT-SESSION | `tests/refactor/session/` 的 recovery/capture.cpp、windows/capture.cpp、windows/hidden_window.cpp、windows/hidden_window.hpp、windows/native_main.cpp | 待 RFLOAD-02 冻结后，重新编译与采集受影响的会话和开发画面，不替换原始样本 |
| RFOBS-01 主责 | 主责维护 `engine/bridges/dev_session/` 的托管适配和 `tests/refactor/session/` 的开发项目，保留原普通样例 | 接入原版、移动插座版和无业务观测版 |
| RFOBS-01-CLI | `tools/qa_cli/nova_observe.py`、`tests/refactor/session/test_observe.py` | 独立校验会话、代次、帧和业务结果，命中与呈现缺证时为未知 |
| RFOBS-02 主责 | `engine/bridges/dev_session/WindowObservation.cs`、`tests/refactor/session/windows/` 下 CircuitObservation.cs、prepare_circuit.py、test_circuit.py、README.md | 开发副本观测命中，记录输入帧与业务帧 |
| RFOBS-02-WIN | 上述 windows 目录下的窗口、捕获、桌面入口和驱动 | 观察真实绘制与本机读回，不向其他窗口发消息 |
| RFOBS-02-BUILD | 上述 windows 目录下 build.py、materials.py、test_build.py | 单独构建带追踪的开发副本，封存原版摘要 |
| RFOBS-02-CLI | `tools/qa_cli/observe_frame.py` 和 `tests/refactor/session/test_observe_frame.py` | 关联前后帧并拒绝旧帧证据 |
| RFOBS-03 主责 | 开发桥 LocalSession.cs、CommandHistory.cs 及 `tests/refactor/session/recovery/` 的奖励游戏和主机 | 本机断线、同会话查询、取消及单次执行 |
| RFOBS-03-CLI | `tools/qa_cli/observe_request.py` 与 `tests/refactor/session/test_observe_request.py` | 验证读回失败后只重试画面 |
| RFOBS-03-WIN | 上述 recovery 目录的 native_main.cpp、capture.cpp 和 drive.py（RFOBS-03-WIN-DRIVE） | 真实 GPU 读回、重画与原帧关联 |
| RFOBS-03-BUILD | 同目录 build.py 和 test_build.py | 使用独立工具和普通项目副本 |
| RFLOAD-03 主责 | PreviewLoader.cs 与 `tests/refactor/load/pack/` 下 Game.cs、Game.csproj、README.md | 同一游戏按源和挂载包独立运行，固定事件、版本、拒绝与旧视图保留 |
| RFLOAD-03-PACK | `tools/asset_baker/nova_baker/ref_delivery.py` 与上述 pack 目录 test_ref_delivery.py | 两份隔离输入、启动与按需包、目录和外置索引 |
| RFLOAD-03-STORE | SourceStore.cs、同目录 PackReader.cs 及 pack/reader 下 Reader.csproj、Program.cs、test_reader.py | 挂载复核、启动与补齐、剥离开发侧读盘 |
| RFLOAD-03-WIN | pack 下 native_main.cpp | 固定输入和真实设备呈现，关闭开发控制 |
| RFLOAD-03-BUILD | pack 下 CMakeLists.txt、build.py 和 test_build.py | 双目标隔离构建与部署 |
| RFLOAD-03-DRIVE | pack 下 drive.py 和 test_drive.py | 同源与去源实际启动、时序和输入对照 |
| RFLOAD-03-SOURCE | pack 下 inspect_pack.py 和 test_inspect_pack.py | 独立复原包、来源和反例 |
| RFLOAD-03-SURFACE | pack 下 pixels.py 和 test_pixels.py | 逐帧读回及可见粒子贡献 |
| RFLOAD-03-BURST | 上述 load 目录 PreviewBurst.cs 的 partial 声明与 pack 下 EffectDraw.cs | 相同池绘制粒子，原测试保留 |
| RFLOAD-03-INSTALL | `engine/asset/preview/` 中 install.py、Nova.Assets.props 及 `tests/refactor/load/install/` 中 test_install.py、Reader.csproj、Program.cs | 独立可选的加载器安装，重定位后按项目使用声明，源和包分开编译，场景与表现通过公开程序集消费 |
| RFSDK-01 主责 | `sdk/scene/` 内框架与 props，`tests/refactor/scene/` 入口和说明 | 包可选导入，保留原 SDK |
| RFSDK-01-LIFE | `tests/refactor/scene/` 的 Lifecycle.cs、Faults.cs | 核对生命周期顺序、异常后继续工作 |
| RFSDK-01-INSTALL | `sdk/scene/install.py` 及安装测试 | 仓外安装、搬迁，缺依赖拒绝 |
| RFSDK-02 主责 | `sdk/scene/Nova.Scene.cs`、Nova.Scene.props 与 `tests/refactor/scene/` 中 run.py、README.md | 每个游戏实例的默认 World、层级激活与销毁，显式导入场景包的项目使用同版 NovaLanguage |
| RFSDK-02-GUIDE | 原作者 ref_scene 重新接手 `docs/rfc/0021-csharp-game-api.md`、`tests/refactor/scene/README.md` | 把示例对齐已发布的向量类型、暂停和清理语义，不改决策或 SDK |
| RFSDK-02-GUIDE-QA | managed_consumer 单独认领仓外目录和 CLR 时段 | 从文档直接取示例，使用同版公开程序集验证移动、暂停、恢复与帧末清理 |
| RFSDK-02-TRANSFORM | 上述 SDK 内 Nova.Transform.cs | 复用已安装的 Affine2D，处理层级、保世界变换和失效写入 |
| RFSDK-02-LIFE | 上述 scene 测试目录 Hierarchy.cs | 多游戏上下文、父子联动、同型组件和异常恢复 |
| RFSDK-02-MATRIX | 上述 scene 测试目录 Matrices.cs | 独立对照变换、奇异矩阵、深链和错误后的原状态 |
| RFSDK-02-LANGUAGE | 上述 scene 测试目录 language.py 和 test_install.py | 安装与移动同版公开 SDK，验证启用和省略框架的真实项目 |
| RFSDK-03 主责 | `tests/refactor/scene/consumer/` 的 Game.cs、README.md 和 run.py | 同一输入下纯批次、纯组件及混合程序，集成与同设备复跑 |
| RFSDK-03-LIFE | 同目录 Actors.cs | 组件与两个独立实例的状态断言 |
| RFSDK-03-LANGUAGE | 同目录 Managed.csproj、build.py 和 Entry.cs | 独立公开程序集引用，框架可省略且拒绝私有入口 |
| RFSDK-03-HOST | 同目录 host.py | 复用已签收的 RFCORE-03 公开直绘消费者与安装路径 |
| RFSDK-03-MATRIX | 同目录 pixels.py | 独立核对画面、状态、输入和错误样本 |
| RFSCENE-01 主责 | `sdk/scene/Nova.Scene.cs` 与 `tests/refactor/instances/` 下 run.py、README.md | 归属、装入主场景和附加场景、候选发布、Prefab 实例化与回调 |
| RFSCENE-01-ASSETS | 同 SDK 的 Nova.Transform.cs 与 assets/Nova.SceneAssets.cs | 内部候选挂接，以装载器公开图和完整放置链生成实例计划 |
| RFSCENE-01-INSTALL | 同 SDK 下 assets/install.py、assets/Nova.SceneAssets.props 与上述 instances 目录 build.py、Rooms.csproj | 只依赖公开安装包，独立可选适配器、项目声明与构建 |
| RFSCENE-01-GAME | instances 下 Program.cs、Devices.cs、Bindings.cs | 房间游戏声明和门的实例引用回填 |
| RFSCENE-01-FAULTS | instances 下 Failures.cs | 构造、回填、同步初始化、复核和发布后异常变体 |
| RFSCENE-01-FIXTURE | instances 下 fixture.py、test_fixture.py | 按现有工程协议创建嵌套真实源、调序、高位身份和错误输入 |
| RFSCENE-02 主责 | sdk/scene/Nova.Scene.cs 与 tests/refactor/instances/lifetime/ 下 run.py、README.md | 卸载、异步请求、主线程提交和取消 |
| RFSCENE-02-ASSETS | sdk/scene/assets/Nova.SceneAssets.cs | 共享、实例租约和最后归还 |
| RFSCENE-02-INSTALL | 上述 lifetime 下 build.py、Lifetime.csproj、Program.cs | 搬迁后消费公开程序集 |
| RFSCENE-02-GAME | 同目录 Ownership.cs | 跨归属位姿 |
| RFSCENE-02-FAULTS | 同目录 AsyncFaults.cs | 乱序与异常清理 |
| RFSCENE-02-FIXTURE | 同目录 Readers.cs、resources.py | 真实图片、版本与读者 |
| RFSCENE-03 主责 | `sdk/scene/assets/Nova.SceneAssets.cs` 和 `tests/refactor/instances/reload/` 的 run.py、README.md | 求值与来源，联跑三个场景样本 |
| RFSCENE-03-GENERATION | 仅 sdk/scene/Nova.Scene.cs。03 主责另登记 | 装入前后均无主场景时也可判旧票据，提供带线程与存活校验的只读主场景代次，基础包依赖不变 |
| RFSCENE-03-ASSETS | 同 assets 下 Nova.Preview.cs、Nova.SceneAssets.props、install.py | 显式准备、发布定义及有选择地重建实例 |
| RFSCENE-03-INSTALL | 上述 reload 下 build.py、Reload.csproj、Program.cs 和 instances/build.py、instances/run.py、instances/lifetime/run.py 的安装清单与输入摘要、instances/Rooms.csproj 的适配器声明引用 | 安装适配器，移位消费五个程序集，原两个用例识别新增文件 |
| RFSCENE-03-GAME | reload 下 Refresh.cs、Arguments.cs | 真实开关、运行参数、局部覆盖及预览隔离 |
| RFSCENE-03-FAULTS | reload 下 Rejected.cs | 坏候选、过期请求与修复 |
| RFSCENE-03-FIXTURE | reload 下 variants.py、test_variants.py | 只改 gate.speed，正常、调序及遮蔽，核实无瞬态回写 |
| RFUI-01 主责 | `engine/ui/library/` 的 public/nova/ui_layout.hpp、src/layout.cpp、src/session.cpp 和 `tests/refactor/ui/` 下 run.py、README.md | 调用方持有布局、展示回执、命中、失败后恢复 |
| RFUI-01-TEXT | 同 library 下 src/win32_text.cpp、public/nova/ui_win32_text.hpp 和上述 ui 测试 text.cpp | 可选 DirectWrite，中文测量与回退 |
| RFUI-01-SDK | `sdk/presentation/ui/` 的 Nova.Ui.cs、Nova.Ui.props 及 ui 测试 binding/ 下 Program.cs、Binding.csproj、run.py | 同一资产图、声明投影、动作与控制状态，批量调用窄接口 |
| RFUI-01-REUSE | `sdk/presentation/ui/Nova.Ui.cs`，原持有人交回后由集成负责人接续 | 在会话中复用同一只读资产图、同一根的源数据解码结果。仍逐帧解析动态绑定、样式、回执和命中 |
| RFUI-01-REUSE-TEST | `tests/refactor/ui/binding/Program.cs`，audit_ui | 跨图同根、同图换根、换动作与流式布局、失败恢复、快照留存和图的生存期。以移位安装版复测 |
| RFUI-01-INSTALL | 同 library 下 CMakeLists.txt、NovaUiLayoutConfig.cmake.in 及 ui 测试 CMakeLists.txt、install.py | CMake 分离安装、负链接、移动与重建 |
| RFUI-01-CASES | ui 测试 main.cpp、cases.hpp、oracle.py | 调用安装头校验布局、命中、状态与错误样本 |
| RFUI-01-BRIDGE | 同 library 下 src/binding.cpp、public/nova/ui_layout.h | 绑定 ABI 只交换明确定宽状态，复用同一份实现 |
| RFUI-01-PACKAGE | `sdk/presentation/ui/install.py` 与 ui 测试 binding/test_install.py | 可选 SDK 安装、与资产程序集组合、隔离后的消费和负例 |
| RFUI-02 主责 | `engine/ui/library/` 下 public/nova/ui_controls.hpp、src/controls.cpp 和 `tests/refactor/ui/controls/` 下 run.py、README.md | 同一个服务承载焦点、组合、捕获、滚动和复用 |
| RFUI-02-IME | 同 library 下 public/nova/ui_win32_ime.hpp、src/win32_ime.cpp 和上述 controls 下 windows.cpp、windows.py | 私有窗口的 IMM32 接口及软键盘请求 |
| RFUI-02-SDK | `sdk/presentation/ui/` 下 Nova.Ui.cs、Nova.Ui.Controls.cs、Nova.Ui.Controls.props、install_controls.py 与 controls/binding/ 下 Program.cs、Controls.csproj、run.py | 同程序集可选接入控件，复用原会话 |
| RFUI-02-INSTALL | 同 library 下 CMakeLists.txt、NovaUiLayoutConfig.cmake.in 与 controls 下 CMakeLists.txt、install.py | 可选目标、移位、纯布局与旧 ABI 对照 |
| RFUI-02-CASES | controls 下 main.cpp、cases.hpp、oracle.py、reference.py | 输入、滚动、复用和遮挡的独立判断，复跑原适配器 |
| RFUI-02-BRIDGE | 同 library 下 public/nova/ui_controls.h、src/binding.cpp、src/controls_binding.inl 和 controls 下 bridge.c | 控制状态批量绑定，关闭选项保留原九个导出 |
| RFUI-03 主责 | `tests/refactor/ui/compare/` 下 run.py、README.md、driver.cpp、compare.hpp | 控制输入、QPC 与内存采集、两进程交错调度 |
| RFUI-03-LEGACY | 同目录 legacy.cpp | 锁定版 RmlUi 与 DirectWrite 的矩形、动作与来源 |
| RFUI-03-CANDIDATE | 同目录 candidate.cpp | 搬迁控件与文字目标，同输入的可见版本、动作和来源 |
| RFUI-03-BUILD | 同目录 CMakeLists.txt、build.py | 独立 Release 程序、安装清单和体积 |
| RFUI-03-INPUT | 同目录 interaction.cpp、interaction.py | 私有窗口与输入法回放，实读和注入分开 |
| RFUI-03-ORACLE | 同目录 oracle.py、test_oracle.py、report.py | 按固定输入核正确性，报告对照与原始测量 |
| RFFX-01 主责 | `engine/vfx/library/` 下 public/nova/effects.h、src/effects.cpp 与 `tests/refactor/effects/` 的 README.md | 安装接口与计划、计时、事件、提交及故障回退 |
| RFFX-01-SIM | 同 library 下 src/simulation.hpp、src/simulation.cpp | 私有接入原生发射器与粒子系统，隔离各实例、按时钟推进 |
| RFFX-01-CLOCK | 仅 `engine/vfx/vfx_system.cpp`，由 SIM 单独登记，旧接口与默认行为不变 | 在私有模拟目标保留逐粒整数微秒，复制及换位删除同步，重验分段、边界、回收和原版对照 |
| RFFX-01-SDK | `sdk/presentation/vfx/` 下 Nova.Effects.cs、Nova.Effects.props、install.py | 独立可选批调用接口、声明图到原生计划、重定位 |
| RFFX-01-INSTALL | 同 library 下 CMakeLists.txt、NovaEffectsConfig.cmake.in 与上述 effects 测试 install.py、test_install.py | 安装、重定位、无关服务依赖检查及命令集成 |
| RFFX-01-NATIVE | effects 测试 native/ 下 CMakeLists.txt、consumer.cpp | 两视口共用只读快照，测试计时、发射、清零及重画 |
| RFFX-01-MANAGED | effects 测试 managed/ 下 Consumer.csproj、Program.cs、run.py | 从独立工程的真实资产到已安装原生服务 |
| RFFX-01-FAULTS | effects 测试 faults/ 下 CMakeLists.txt、main.cpp | 容量、依赖、失败后恢复和重复事件 |
| RFFX-02 主责 | `sdk/presentation/vfx/compose/` 的 Nova.Composition.cs 与 `tests/refactor/effects/compose/` 的 README.md | 按展示快照输出批次、来源、裁剪及回执 |
| RFFX-02-GLYPHS | `engine/rendering/glyphs/` 下 public/nova/glyphs.h、src/win32.cpp | DirectWrite 批量生成文字覆盖率 |
| RFFX-02-SDK | 上述 SDK compose/ 的 Nova.Glyphs.cs、Nova.Composition.props、install.py | 托管批量投影与移位安装 |
| RFFX-02-INSTALL | 同 glyphs 下 CMakeLists.txt、NovaGlyphsConfig.cmake.in，测试 compose/ 下 native.py、test_install.py | 装好文字和原生直绘服务，构建宿主 |
| RFFX-02-GPU | 测试 compose/gpu/ 的 CMakeLists.txt、host.cpp、host.h | 安装 SDK 的独立 D3D12 宿主与回读 |
| RFFX-02-GAME | 测试 compose/game/ 下 Consumer.csproj、Game.cs、Display.cs | 游戏绑定、故障、恢复和同布局命中 |
| RFFX-02-PIXELS | 测试 compose/ 下 pixels.py、test_pixels.py | 独立像素比对与首差定位 |
| RFFX-02-BUILD | 测试 compose/ 下 fixture.py、managed.py | 同源双卡、纹理、两种读法及普通托管工程 |
| RFFX-02-RUN | 测试 compose/ 下 run.py、test_run.py | 隔离安装，采集、验收和反例 |
| RFFX-03 主责 | `tests/refactor/effects/compare/` 下 README.md、protocol.py | 冻结样本、成本模式、质量要求与失败回退 |
| RFFX-03-LEGACY | 同目录 legacy/ 的 CMakeLists.txt、legacy.cpp、legacy.h | 原样编译旧 nova_vfx_cpu |
| RFFX-03-PLAY | 同目录 sample/ 的 Players.cs、Workload.cs | 两边同一资产、事件与逻辑步长 |
| RFFX-03-INSTALL | 同目录 build.py、direct.cmake、test_build.py | 隔离测试专用计时目标和正常 Direct 安装，正式库不改 |
| RFFX-03-GPU | 同目录 native/ 的 CMakeLists.txt、clock.cpp、clock.hpp、host.cpp、host.h | D3D12 查询跨度、未就绪和零读回成本模式 |
| RFFX-03-GAME | 同目录 sample/ 的 Consumer.csproj、Game.cs、Host.cs | 实际合成、提交和逐帧时间 |
| RFFX-03-METRICS | 同目录 metrics.py、test_metrics.py | 成对原值、统计、覆盖率与回收 |
| RFFX-03-BUILD | 同目录 managed.py、quality.py、test_quality.py | 游戏编译、控制画面、降质及恢复 |
| RFFX-03-RUN | 同目录 run.py、test_run.py、monitor.py | 归档机器、帧、运行命令和争用情况 |
| RFFX-02-REUSE | `sdk/presentation/vfx/compose/Nova.Composition.cs`，原持有人交回后由集成负责人接续 | 复用一次合成内的命令暂存区，公开只读快照自有存储。普通和异常路径均归还 |
| RFFX-02-REUSE-TEST | `tests/refactor/effects/compose/scratch/` 下的 C# 用例、工程和运行脚本，ref_determinism | 只经公开 API 覆盖空、扩容、异常、重入、并发、保留和重画。使用真实安装件 |
| RFFX-03-ALLOC | `tests/refactor/effects/compare/allocation/` 下的 C# 测量、工程、复跑与核验脚本和说明，ref_gpu | 对两版独立安装件复用原输入，分开统计每帧托管分配并逐帧比较命令、效果与布局 |
| RFFX-03-ALLOC-QA | 独立复核者只写另领仓外目录 | 复核原始命令、分配、画面、实机计时与验收边界，保留签收的旧档 |
| RFFLOW-02-REUSE | 双卡消费者只写另领仓外目录，review_consumers | 用重建 SDK 回放完整交互与两种试玩件，逐帧比较旧签收结果，禁止原位覆盖 |
| RFFLOW-02-REOPEN | 集成负责人在 `tests/refactor/consumer/game/` 内维护 Counter.csproj、Play.cs、Program.cs、Reopen.cs | 开发副本 F6 在固定工程重开全局预览，明确重置进度。原 F5、运行时和 Agent 权限不扩展 |
| RFFLOW-02-REOPEN-KEY | 同一消费者的 native/window.cpp，audit_ui | 只在源工程宿主识别 F6，保留当前窗口定向验证、重复键过滤与交付档边界 |
| RFFLOW-02-REOPEN-KEY-QA | audit_ui 另领纯窗口测试目录与独立非输入桌面 | 各自链接开发、交付档实际窗口目标文件。只向本测试窗口定向发送，复验标题、首键、连发过滤和隐藏窗口入口 |
| RFFLOW-02-REOPEN-EXERCISE | 同一消费者的 game/ReopenExercise.cs，audit_game | 只在开发版用固定输入驱动真实窗口和呈现。见证重开、拒绝、修复与旧局是否仍可操作 |
| RFFLOW-02-REOPEN-PROJECT | 同一消费者的 reopen/ 下 project.py 与 test_project.py，ref_agent | 在独立副本修改四种 JSON，约束每步实际写集、身份、有效值、错误样本与复原 |
| RFFLOW-02-REOPEN-EXAMPLES | 同目录 examples.py 和 test_examples.py，ref_agent | 从随包原工程导出七组可直接复制的普通 JSON，拒绝覆盖已有目录，只作人工练习。原始字节与实际回执核对 |
| RFFLOW-02-REOPEN-RUN | 同目录 run.py、test_run.py，ref_source | 固定安装和进程，按阶段保存，记录实际输入、源文件、输出及拒绝结果。可离线重放 |
| RFFLOW-02-REOPEN-CHECK | 同目录 verify.py、test_verify.py，ref_determinism | 逐阶段验证新旧对象、回执、真实命中、发奖、粒子和来源，不以重读成功替代显示证据 |
| RFFLOW-02-REOPEN-PIXELS | 同目录 pixels.py、test_pixels.py，ref_preview | 独立校验 GPU 读回，分别限制两张卡、文字、粒子及未改区域。保留错误字节和首差 |
| RFFLOW-02-REOPEN-GUIDE | 同一消费者的 README.md、portable/ 下 guide.txt 和 README.md，review_arch_ux | 说明 F5 的局部更新、F6 重开及复原，四种普通数据保存后不用构建 |
| RFFLOW-02-REOPEN-KIT | 同一消费者的 portable/ 下 portable.py、test_portable.py 和 guide-f5.txt，ref_scene | 按固定构建决定随包说明。只有开发档声明与实际入口一致才可选用 F6 说明，原 F5 构建仍能复现旧两份压缩包 |
| RFFLOW-02-REOPEN-PROTOCOL | 同一消费者的 reopen/README.md，集成负责人 | 固定交互与记录格式，提供实测及离线核对命令 |
| RFFLOW-02-REOPEN-LIVE | 集成负责人另领 Windows 主机、CoreCLR 和显卡时段 | 以已签收的离线试玩副本采集重开过程，关联同版交互与试玩档，独立复核源数据、回执、画面和七组练习 |
| RFFLOW-02-REOPEN-REBUILD | 原双卡构建负责人另领仓外目录与独占设备 | 全量重建，复测原交互、制品差异和带有两种重载操作的试玩包 |
| RFFLOW-02-REOPEN-QA | 独立复核者另领仓外目录及设备 | 重开与失败恢复的同机独立复测，确认无重新构建和包档越界 |
| RFFLOW-01-CS-EXPORT | `tests/refactor/consumer/sourcekit/export.py`，review_consumers | 从同一开发安装和逐件匹配的游戏源码重现一个独立的可编辑 C# 工程。禁止混用交付档、旧说明或旧程序 |
| RFFLOW-01-CS-MSBUILD | 同目录 files/ 下 Directory.Build.props.in、Directory.Build.targets.in、global.json.in、NuGet.Config.in、launchSettings.json.in，ref_scene | 通过安装 DLL 编译现有 Counter.csproj，支持原地启动、Debug 与 Release，不引用引擎源码或复制工程资产 |
| RFFLOW-01-CS-LESSON | 同目录 GUIDE.md，review_arch_ux | 随包说明游戏规则、启动、修改、恢复及资产开发和玩家更新边界 |
| RFFLOW-01-CS-GUARDS | 同目录 test_export.py，ref_agent | 覆盖打包、文件清单、输入变化、混用和恢复的离线检查 |
| RFFLOW-01-CS-DEMO | 同目录 lesson.py、test_lesson.py，audit_game | 仅在新练习副本应用指南中的两处编辑。额外顺序验证用独立测试副本，不把测量入口加到试玩件 |
| RFFLOW-01-CS | 同目录 README.md、replay.py、test_replay.py 及已有本机入口，集成负责人 | 对照解压后的工程重新编译与实操，原版、规则改动、顺序及修复，另验 JSON 修改不编译 |
| RFFLOW-01-CS-LIVE | 集成负责人另领 Windows、CLR、D3D12、GPU | 只用新解压件、隔离 .NET SDK、隐窗定向输入。核对开发运行、业务和画面 |
| RFFLOW-01-CS-STATE | 同目录 states.py、test_states.py，ref_determinism | 按实际输入和呈现回执检查五次启动、原始玩法、顺序修改与复原 |
| RFFLOW-01-CS-PIXELS | 同目录 pixels.py、test_pixels.py，ref_preview | 对照五份完整 RGBA 回读，核单卡失败、顺序发放、重复抑制及恢复 |
| RFFLOW-01-CS-QA | review_arch_tsx 独立仓外目录和另领设备 | 按随包说明从另一个位置启动，独立核同场景、规则修改、恢复与制品范围 |
| RFFLOW-01-CS-WINDOW | audit_ui 仅用新仓外目录、自有非输入桌面和另领设备 | 在独立副本实测普通 dotnet run 及离线试玩启动，不加回放参数。核窗口、F6 错误、修复后按键和正常退出，禁止占用用户桌面 |
| RFFLOW-02-WAKE-NATIVE | ref_gpu 接回 engine/rendering/rhi/backends/d3d12/d3d12_surface.inc、engine/rendering/library/src/d3d12.cpp、engine/library/direct_preview/ 下 CMakeLists.txt、preview.cpp、public/nova/direct_preview.hpp，tests/refactor/consumer/native/ 下 display.cpp、display.h | 只对 DirectPreview 构建把已提交的明确 DXGI_STATUS_OCCLUDED 与其它呈现失败分开，保留公开 ABI 和交付档行为 |
| RFFLOW-02-WAKE | 集成负责人在原 REOPEN 的 Reopen.cs，另领消费者 wake/ 下 README.md、test_recovery.py 和 recovery.cs | 普通试玩遮挡时冻结未发布候选，继续处理退出，恢复时不重发业务。复核中断、非遮挡、隐藏分支与连按 |
| RFFLOW-02-WAKE-REBUILD | review_consumers 另领仓外目录和独占资源 | 完整重建，回归历史同进程输入、交付档、开发试玩包及依赖 |
| RFFLOW-02-WAKE-DEVICE | audit_ui 另领临时私有非输入桌面与测试资源 | 独立检查无回放参数的两种启动、遮挡期间输入及退出。只向自己的窗口发消息 |
| RFFLOW-02-WAKE-QA | review_arch_tsx 另领仓外目录和独占资源 | 独立复核开发者工程、重开、过期候选和再次可见，不使用物理输入桌面 |
| RFFLOW-01-CS-RENEW | review_consumers 另领 sourcekit/export.py、test_export.py | 用新实测输入及稳定 DLL 成套锁定新版。保留旧验收工具的原件和旧拒绝项 |
| RFFLOW-02-WAKE-MANAGED | 集成负责人另领 Windows-CoreCLR | 在开发包新副本仅用可控的显示适配器检查游戏循环。按脚本改变回执和输入，验证悬挂按压、晚到点击和过期工程。先保留错误，再用新构建复测，不计入真实呈现 |
| RFFLOW-02-WAKE-VERIFY | 集成负责人另领 tests/refactor/consumer/wake/test_capture.py 并沿用公共检查入口 | 只读复核时序、消息、每张原图、测试副本与正式开发件的区别，拒绝旧版工程与新录制互配 |
| RFFLOW-02-WAKE-PIXELS | ref_preview 另领 tests/refactor/consumer/wake/ 下 graphics.py、test_graphics.py | 独立检查受控恢复时成功帧经原生隐窗提交的回执、定向输入和像素。脚本注入的等待与错误不算实际设备故障 |
| RFFLOW-01-CS-NEWLIVE、RFFLOW-02-WAKE-REAL | 集成负责人另领 Windows、CLR、D3D12、GPU | 以新源码包复测五种业务组合，再分开采集时序测试中的隐窗实帧与注入的错误 |
| RFFLOW-02-WAKE-LIVE | 集成负责人另领 Windows、CLR、D3D12、GPU | 实测重开及 C# 练习，复核新旧包相容性及真实画面 |
| RFFLOW-01-LAB | 集成负责人另领 tests/refactor/consumer/lab/ 下 Review.py、README.md 及现有集成入口 | 把同一批 Windows 开发件及已确认的双卡公开样本交给游戏团队。只读验收器分样本和新录制，逐帧对照原项目行为与画面。没有目标范围不能自动决定完成 |
| RFFLOW-01-LAB-PACK | review_consumers 另领同目录 package.py 和 test_package.py | 同版离线试玩、C# 工程、七组 JSON 和已确认的两个录制制成一份可搬迁练习。拒绝混版、成员变动和覆盖 |
| RFFLOW-01-LAB-HOW | review_arch_ux 另领同目录 Start.txt | 按人和 Agent 都能执行的次序说明重现、按预先目标判定、恢复、能力边界 |
| RFFLOW-01-LAB-CASES | ref_agent 另领同目录 test_review.py | 单独核对样本与新录制、坏回执、错误像素、错误层、伪造重报及拒绝时的输出 |
| RFFLOW-01-LAB-LIVE | 集成负责人和独立复核者分时各领独占资源和仓外新目录 | 从合包分别验证给人和给 Agent 的用法，对同一份新录制按两种要求验收。与原始实测及正式对照分列 |
| RFEDIT-01 主责 | `tools/qa_cli/inspect_impact.py` | 命令行及可用接口，复核请求、原帧、绑定、实例计数、读集、动态覆盖和可写范围 |
| RFEDIT-01-GRAPH | `tools/asset_baker/nova_baker/asset_impact.py` | 按声明与实际放置链给出静态影响、来源、有效值和可覆盖点 |
| RFEDIT-01-CASES | `tests/refactor/edits/` 的 run.py、test_impact.py、README.md | 历史帧、当前帧、工程无变化和拒绝路径 |
| RFEDIT-01-TRACE | 同目录 observation.py、test_observation.py | 核实原始帧，生成包括全部在用实例的可复核输入 |
| RFEDIT-01-LIVE | 同目录 current.py、test_current.py | 复用预编译 04 宿主采集尚无右侧覆盖的当前 A，与旧帧只读查询分开 |
| RFEDIT-02 主责 | `tools/qa_cli/preview_override.py` | 提案前后验活，只在隔离副本预览 |
| RFEDIT-02-GRAPH | `tools/asset_baker/nova_baker/placement_patch.py` | 单字段覆盖、字节差异、未授权变更拒绝 |
| RFEDIT-02-CASES | `tests/refactor/edits/` 下 run_proposal.py、test_proposal.py、proposal.md | 篡改、坏引用、遮蔽、失效和读写范围 |
| RFEDIT-02-TRACE | 同目录 compare_preview.py、test_compare_preview.py | 独立核对进程、时序、字节与画面 |
| RFEDIT-02-LIVE | 同目录 preview_pair.py、test_preview_pair.py | 实测 A 保持运行时在另一进程预览 B |
| RFEDIT-03 主责 | `tools/qa_cli/merge_override.py` | 现场提案、明确审批、一次应用、查询与磁盘复查 |
| RFEDIT-03-GRAPH | `tools/asset_baker/nova_baker/windows_commit.py` | Win32 文件身份、读集与锁、单文件替换、提交意向和恢复 |
| RFEDIT-03-CASES | `tests/refactor/edits/` 下 run_merge.py、test_merge.py、merge.md | 真实并发写入、重启、越权反例及恢复 |
| RFEDIT-03-TRACE | 同目录 verify_merge.py、test_verify_merge.py | 独立复核审批、时序、版本、源与三组画面 |
| RFEDIT-03-LIVE | 同目录 merge_live.py、test_merge_live.py | 只写外部测试工程，现场复验合入前、预览后和磁盘重新装入 |
| RFPORT-02-CLOCK | ref_android 接回 `tests/refactor/targets/android/test_phone.py` | Python 3.11 的 Windows 计时可能让模拟命令同刻返回。仅给模拟输入确定的时序，回放仍严格核实中断时限。不领设备 |
| RFFLOW-03-QPC | 集成负责人先在仓外封存第二批公开练习的输入和预期，另领 placement/ 下的采集时序与验证，沿用 run.py 及文档登记 | 先用 3.11.18 复现 Windows 单调计时与原生 QPC 的时间基准差异。只有本机公开练习使用全新副本，原盲测不重跑，历史档以原件验收。真实录制与离线模拟时钟分开 |
| RFFLOW-03-QPC-CALL | ref_apple 另领 trials/ 下 model.py、test_model.py | 公开模型练习的请求必须处在菜单与选择两条原生计时标记之间。仅当调用方明确启用本机呈现时钟时，服务在同一时钟上核剩余时限和请求耗时。原三参数协议、静态服务、已封存的正式对照与计分均保持原状 |
| RFFLOW-03-QPC-RUN | 集成负责人分时另领 Windows 宿主、CoreCLR、D3D12、GPU，使用模型时另领本机 48783 | 核对每次同一放置的观察、选择、预览、批准、冲突拒绝和新进程重读，保留失败。不能借用正式答卷或发布入口 |
| RFFLOW-03-QPC-QA | 独立检查者另领新仓外目录 | 复算公开三次放置的时间包含关系，对改动和伪造证据做反例，核对无模型与有模型计时 |
| RFFLOW-03-CLOCK-M | ref_apple 接回 `tests/refactor/acceptance/trials/test_model.py` | 为模拟请求提供有推进的计时输入，严格复核正耗时。真实测量保留精度和零值 |
| RFFLOW-03-CLOCK-L | ref_inspect 接回 `tests/refactor/acceptance/trials/test_loop.py` | 合成两次请求并核算剩余时限，保留超时和预算。不得等待系统时钟走动 |
| RFFLOW-03-CLOCK-A | audit_trace 另领 `tests/refactor/acceptance/trials/test_audit.py` | 公开合成研究校验统一模拟时间。锁定的执行、计量、审计代码及历史结果不变，不接触私卷 |
| REF-BASE-PY311 | 集成负责人另领 `tools/project_builder/nova_builder/pipeline.py` | 修复 3.11 无法导入打包工具导致的发布恢复组缺测。仅调整相同诊断的写法，保留脚本判定与发布流程 |
| RFPORT-02 真机 | `tests/refactor/targets/android/` 下 phone.py、test_phone.py、PHONE.md 与专用仓外目录 | 仅使用 22041216C，RFPORT-02 与 RFPORT-04-REDMI 串行实测。真机和端口已归还原任务，执行与回收分开存证 |
| RFPORT-04-REDMI | `tests/refactor/targets/web/` 下 mobile.py、verify_mobile.py、test_mobile.py、MOBILE.md 与专用仓外目录 | 桌面封存件在同一 Redmi 的临时测试源复验，收回端口与会话。保留 iOS Safari 的独立要求 |
| RFPORT-04-SHELL | `probes/refactor/targets/web/android/` 下 MainActivity.java、AndroidManifest.xml 和 `tests/refactor/targets/web/` 下 shell_apk.py、test_shell_apk.py、WEBVIEW.md | 独立随机包的系统 WebView 外壳，单一临时源与双窗口。本次时段已归还。单列 Chrome 与 Safari 缺口 |
| RFEDIT-03-REVISE | 原作者接回 `tools/qa_cli/` 下 placement_intent.py、preview_override.py，另加 `tests/refactor/edits/test_revise.py` | 见 [11 包补验](evidence/TASK-011-11.md)。分开校验源值精度与运行值，仅在项目明示后允许更新本放置已有覆盖。原有封存及权限保持 |
| RFEDIT-03-REVISE-LIVE | `tests/refactor/edits/` 下 revise_live.py、test_revise_live.py | 使用已有公开构建及同一个仓外登记工程，连续两次修改、隔离预览、审批与重读。原窗口和一次性提交机制不变 |
| RFEDIT-03-REVISE-GUIDE | 原作者接回 `tests/refactor/edits/` 下 proposal.md、merge.md | 更新两个复验入口的双序采集路径和独立摘要，保留原档出处和版本说明 |
| RFEDIT-03-REVISE-REGRESS | 集成负责人基于已登记的公开试验目录另领独占资源 | 两件工具更新后，以全新目录还原首次改值的对照、预览、并发、审批与故障回归。原件保留 |
| RFEDIT-03-REVISE-QA | 复核者只用仓外独立目录 | 复核原始变更与回执、像素、失败保留，再在独立副本按相同流程验证 |
| RFEDIT-03-INTENT | `tools/qa_cli/placement_intent.py`、`tests/refactor/edits/test_placement_intent.py` | 03 正式测量后的独立候选。只从当前帧列出可定位的实例字段，模型只提议目标和值。既有审批、重验和提交仍由宿主调用，封存程序不变 |
| RFFLOW-03-BOUNDARY-REGRESS | 同一作者接回 boundary.py | 仅固定 11 包两件工具修订后新采集的 RFEDIT-02 公开录制摘要。保留旧对照原件和对应版本，按原判据和用例复核 |
| RFFLOW-03-BOUNDARY | `tests/refactor/acceptance/placement/` 下 boundary.py、test_boundary.py | 公开双卡复现文件路径正确、版本正确仍能写错实例。实写仅限新建仓外临时副本，保留拒绝与恢复记录 |
| RFFLOW-03-SELECT | 同目录 select_intent.py、test_select_intent.py | 模型只见公开说明和实例候选，不能选路径、授权或自签完成。开发宿主直接提供实帧选项，不向游戏引入模型 |
| RFFLOW-03-LIVE | 同目录 live.py、test_live.py | 用新副本接入实际展示、独立审批与第三进程重读，保留错误决定和拒绝，分别运行确定性回归与额外公开练习 |
| RFFLOW-03-CHECK | 同目录 verify_intent.py、test_verify_intent.py | 跨查候选、原始回复、请求、授权、磁盘与画面，缺证据不得标记完成，独立验证不得采信自述 |
| RFFLOW-03-PUBLIC | 集成负责人维护同目录 README.md、run.py、test_public.py 及独立仓外工作目录 | 固定公开任务和实际新鲜度反例，接入本地推理和计量，正式试次保留不动。额外实测另领设备 |
| RFFLOW-03-CONTRAST-QA | 复核者另领仓外目录 | 独立预登记公开顺序对照，逐请求重算结果，在副本上检查证据损坏与错位 |
| RFFLOW-03-CONTRAST | 集成负责人另领同目录 contrast.py、test_contrast.py，使用独立新目录和单独的推理时段 | 交叉互换真实候选顺序，分别测试左、右、含糊、无此目标及要求保持原样。只读公开菜单，模型只做选择，不交预览、审批或写入。独立于原盲测 |
| RFFLOW-03-PUBLIC-QA | 另领仓外复核目录与设备 | 独立复跑、反例与原输出核对，不访问私卷。新练习不得用于追改正式成绩 |
| RFFLOW-03 集成 | `tests/refactor/acceptance/trials/` 内 protocol.md、README.md 和配置 preset.json，独立仓外运行与采集时段 | 定义共用动作、配对和独立判定方式。登记启动、预热、预算与结果，不读取盲测判据 |
| RFFLOW-03-DEMO | 同目录 public_demo.py、test_public_demo.py | 公开的短提示与明确字段提示，复核相同输入和工具下的真实请求及断言。不得加入封存分数 |
| RFFLOW-03-METER | 同目录 meter.py、test_meter.py | 由独立运行者将服务记录、预热和实际试次逐次对照，核请求及响应摘要，避免遗漏失败或重复计费 |
| RFFLOW-03-PREFLIGHT | 同目录 preflight.py、test_preflight.py | 固定公开预热、模型能力、动作格式与本地计量校验。单独保存，禁止并入正式样本 |
| RFFLOW-03-SET-LOG 与验证方实测时段 | 独立评卷方在新仓外目录单独收取正式记录，串行预约 Windows、CoreCLR、D3D12、GPU 与本机端口 | 执行方不接触判据。试次输入、回执与判分在独立区核算，公开部分限匿名汇总与整轮摘要 |
| RFFLOW-03-SET | 由独立验证人按原始封存材料在仓外冻结三个分片及试次输入。仓内限 trials/ 下 samples.py、test_samples.py | 不向运行方开放答案和拒绝映射。验证材料可以只读复制，输入工程不得夹带判据 |
| RFFLOW-03-SET-A、RFFLOW-03-SET-B、RFFLOW-03-SET-C | 三位独立作者各持新仓外目录，各自只接触四项封存任务 | 按原判据制作可还原输入、分离判定器和正反例，不编写公共工具或推理适配器 |
| RFFLOW-03-SET-QA、RFFLOW-03-SET-QA-X | 第四位独立复核人持单独仓外目录，按另行登记跨卷复验 | 对照原封存信息核对材料、真实动作、判定器和计量。运行前锁定，结果揭示前不告知题目内容 |
| RFFLOW-03-ENGINE | 同目录 model.py、test_model.py | 本机静态服务、只向已确认的回环发请求，限制输入与统计实际 token、缓存、时间和错误 |
| RFFLOW-03-LOOP | 同目录 loop.py、test_loop.py | 独立上下文按回应逐步调用登记动作，禁止读取工作区其他内容。分辨请求失败、超时、完成、受阻和主动求助 |
| RFFLOW-03-SCHEDULE | 同目录 schedule.py、test_schedule.py | 预先冻结 60 个配对、次序与种子，检查缺项、重复、实际顺序和配对同源 |
| RFFLOW-03-TOOLS | 同目录 tools.py、test_tools.py | 两组通用的操作目录和参数检查、版本与回执，读写限独立样本。禁止向模型交付判据或任意执行接口 |
| RFFLOW-03-FILES | 同目录 files.py、test_files.py | 普通文件发现、分段读取、局部编辑、前置拒绝与差异汇总 |
| RFFLOW-03-ASSETS | 同目录 assets.py、test_assets.py | 用已有真实公开实现提供字段、结构、来源和修改影响。未具备的能力明确返回不可用 |
| RFFLOW-03-RUNTIME | 同目录 runtime.py、test_runtime.py | 适配公开游戏会话、动作、版本、输入和推进，按证据记录真实调用及副作用 |
| RFFLOW-03-VISUAL | 同目录 visuals.py、test_visuals.py | 对照帧、允许的读回和界面来源，绑定版本并保留过期和缺失的作用边界 |
| RFFLOW-03-RUN | 同目录 study.py、test_study.py | 按序准备、计时、调用、归档、隔离后续复验。对已开始任务不盲重试，显式保留不完整记录 |
| RFFLOW-03-AUDIT | 同目录 audit.py、test_audit.py | 在独立副本复核输入和产物、每次模型计量、状态与成本，不以成功自述替代验收 |
| RFFLOW-03-STATS | 同目录 results.py、test_results.py | 固定分母、配对结果、独立通过与拒绝率、首试、成本、错误成功与默认工具裁定 |
| RFFLOW-03-QA | 独立验收人只用单独仓外目录 | 复核公共工具差异、试验执行与成本、样本遗漏或越界。与题目保管方和主持人分开 |
| RFEDIT-02-REGIONS | `tools/qa_cli/preview_regions.py` 与 `tests/refactor/edits/test_preview_regions.py` | 只读比较两个确定尺寸的 RGBA8 缓冲，报告指定区域、区域外和未变化的目标。保留原有预览与提交协议 |
| RFFLOW-02-KIT-SCOPE | `tests/refactor/consumer/portable/` 下 scope.py、test_scope.py、SCOPE.md | 复核两份独立固定的试玩实录，按项目给出的剑或剑加宝石范围分别报告，不从结果倒推授权 |
| RFFLOW-02-KIT-SCOPE-QA | 独立目录与 Windows 宿主、CoreCLR、GPU 时段 | 用原版离线包在全新副本做同批的首帧独立复测，验证越界拒绝与两个区域的对照 |
| RFFLOW-02-KIT-REVISE | 独立复核者另领仓外目录、Windows 宿主、CoreCLR 与 GPU | 全新离线包副本读取公开连续编辑后的资产，核对实际商店画面、未变对象和恢复。只读原件和已交付包 |
| RFFLOW-02-REGRESS | 原集成人单独领取仓外构建与采集目录，另领 Windows 宿主、CoreCLR 和 GPU | Direct 两包补充桌面系统条件后，从现行树重建、搬迁 SDK，回归双卡游戏、交互和交付帧。与原版逐帧对照，既有档与试玩包保留 |
| RFFLOW-02-KIT | `tests/refactor/consumer/portable/` 内的打包脚本、启动器、文本、说明和专项测试，另领仓外制品目录 | 从已经核验的开发副本生成精简和含本地运行时的 Windows 试玩包。保留原交付和正式对照输入，普通 JSON 保存无需打包 |
| RFFLOW-02-KIT-QA | 复核人单独领取仓外验证目录，实测另领设备 | 检查压缩包内容、可重建性、隔离路径与实际启动，对照已验收图像。仅限开发试玩，不能代替发行迁移 |
| RFFLOW-02-OWNER | 主责的独立仓外目录 | 转移重载磁盘上的临时运行，保留首轮，核对修正版压缩包与重新解压启动 |
| RFFLOW-02 主责 | 01 主责交还并重领 `tests/refactor/consumer/` 内 README.md、game/Program.cs、game/Counter.csproj，新增 interaction.md | 开发工程交互入口、协定、集成部署、试玩包，不增加正式交付工具入口 |
| RFFLOW-02-PLAY | 同目录 game/Play.cs、game/Showcase.cs，前一轮原作者交接 | 实际键鼠输入、业务和反馈复用、展示星光，保护中文字形和原 01 样本 |
| RFFLOW-02-LOOP | 同目录 game/Interaction.cs | 游戏交互、异步请求与响应、原回执重试、失败和恢复，显式同步工程热重载 |
| RFFLOW-02-FRAME | 同目录 game/InteractionFrame.cs | 从实际场景和效果取得连续帧、投影视图、短缓冲失败与原提交补采 |
| RFFLOW-02-VIEW | 同目录 game/SecondView.cs | 复用已提交画序与粒子快照的第二视口，记录两个区域和映射。只绘制，不推进游戏与模拟 |
| RFFLOW-02-RUN | 同目录 interact.py、test_interact.py | 私有工程、封包、窗口消息回放、验收和记录，单次设备预约。保留原有 01 的独立测量 |
| RFFLOW-02-SAVE | 同目录 save_cycle.py、test_save_cycle.py | 在指定握手时段将隔离工程的 Scene A 改为 B、注入错误、修复并恢复，审核输入闭包和写集 |
| RFFLOW-02-TRACE | `tests/refactor/acceptance/` 内 interactions.py、test_interactions.py | 独立判定同帧动作与业务、错误成功、按下跨版、回执重试、到期及各种反例 |
| RFFLOW-02-STARS | 同目录 stars.py、test_stars.py | 从实际粒子、时钟、图层、字形和像素验证发射、展示与回收，篡改反例 |
| RFFLOW-02-VIEWS | 同目录 viewports.py、test_viewports.py | 独立验证第二视口、画面补采、真实容量失败、错误输入及恢复 |
| RFFLOW-02-QA | 独立验收人只持有新仓外目录及单独预约时段 | 直接核查真实 SDK 运行与图像，重建后复跑，不参与功能编写 |
| REF-TEST-TOOLS-CUDA | 单独的仓外 CUDA 工具目录，运行时另领 GPU 与回环端口 | 与 CPU 采用相同冻结权重，不加载正式任务和项目数据 |
| REF-TEST-TOOLS-CPU | 独立仓外工具及本机进程 | 使用公开样本核对 CPU 版推理工具，禁止运行盲测题或读取工程 |
| RFFLOW-01-QA | 仅独立验收人持有新仓外目录和另行预约的 Windows 与 GPU 时段 | 从公开入口重新编译，复验双顺序、去源包、实帧及 A 与 B 的试玩差别 |
| RFFLOW-01 主责 | `tests/refactor/consumer/` 下 README.md、contract.md、game/Program.cs、game/Counter.csproj | 项目主循环、仓外运行入口和交付说明，先约定各模块的调用与验收数据 |
| RFFLOW-01-SDK | 同目录 sdk.py、test_sdk.py | 搬迁后的 C# 组件、UI、特效及源与包两种公开 SDK，应用只引用 DLL |
| RFFLOW-01-NATIVE | 同目录 native.py、test_native.py、native/CMakeLists.txt | 安装 Direct、可选源图显示、布局、字形、效果库，分开编译开发和交付两份展示端 |
| RFFLOW-01-DISPLAY | 同目录 native/display.cpp、native/display.h、game/Display.cs | 使用安装版绘制入口，配合窗口取原图和提交、展示、读回各自的回执 |
| RFFLOW-01-WINDOW | 同目录 native/window.hpp、native/window.cpp | 项目窗口、鼠标消息、键盘、可见与独立采集两种模式。消息仅发到本程序自己创建的窗口 |
| RFFLOW-01-IMAGE | 同目录 native/decode.cpp、native/decode.hpp、game/PngSource.cs | 从项目读取集取得源 PNG，在开发侧按真实切片解码并核实身份。交付端不链接读取入口 |
| RFFLOW-01-GAME | 同目录 game/Cards.cs、game/Shop.cs | 游戏侧加载、World 与 Scene 实例、两把剑的有效值和来源 |
| RFFLOW-01-VIEW | 同目录 game/Panel.cs、game/Paint.cs | 以公开 UI 和效果库按身份投影、合成、命中和反查 |
| RFFLOW-01-DATA | 同目录 project.py、test_project.py | 编辑工程和纹理，错误、调序及去源交付样例，核对源字节 |
| RFFLOW-01-EDIT | 同目录 edit.py、test_edit.py | 从画面定位、比对覆盖目标、隔离候选和过期拒绝 |
| RFFLOW-01-RUN | 同目录 run.py、test_run.py | 统一准备、采集及离线重验，记录实际依赖、时序和产物 |
| RFFLOW-01-TRACE | `tests/refactor/acceptance/` 下 source.py、test_source.py | 按存档独立核对身份、读集、来源、单点改动、反例与恢复 |
| RFFLOW-01-PIXEL | 同目录 visual.py、test_visual.py | 按真实图像、批次、字形与布局验画面、合成反例和恢复 |
| RFFLOW-01-PREVIEW | `engine/library/direct_preview/` 下 CMakeLists.txt、NovaDirectPreviewConfig.cmake.in、public/nova/direct_preview.hpp、preview.cpp、preview_internal.hpp、README.md | 按公共边界提供选装的内存图像开发显示服务。同批构建、独立安装，原 Direct 和发行 ABI 不变 |
| RFFLOW-01-PREVIEW-TEST | `tests/refactor/consumer/preview/` 下 CMakeLists.txt、probe.cpp、check.py、test_check.py | 安装移位后单独测试临时图像、纹理代次、旧句柄、错误输入、独立读回和回收。与游戏分时持有同一 GPU |
| RFFLOW-01-PLAY | `tests/refactor/consumer/` 下 game/Play.cs、game/Showcase.cs | 仓外游戏可见模式，真实源工程、业务、窗口、输入、文字、数据重载及玩家反馈。另验同一模式的隐藏窗口。验收帧不加装饰 |
| RFPORT-02-RID | `probes/refactor/targets/android/` 的 MainActivity.cs、Entry.cs（另预留过 PlatformTarget.cs，实际交由共用宿主判断）和 `tests/refactor/targets/android/` 的 build.py、device.py、test_android.py | 手机启动实际运行时标识核对及精确绑定。复用原作者的隔离构建资源，保留初次失败。禁止放松验签与目标检查 |
| RFPORT-02-TARGET | `probes/refactor/startup/Host/VerifiedPackage.cs` 由 12 包交接给 ref_android | 补验物理目标与运行时标识。原有宿主验签路径、其余平台的精确绑定保持不变，另复跑受影响的 Windows 与 Apple 目标准备 |
| RFPORT-02-TRIM | `probes/refactor/targets/android/NovaAndroid.csproj` 和已登记的分端构建检查 | 根据动态加载时实际用到的 .NET 程序集检查裁剪结果，保留缺失依赖的失败样本。改包后从 A 重新开始整轮 |
| RFPORT-01-REGRESS、RFPORT-03-REGRESS | 分端复核只用独立的仓外路径及单独预约的机器 | 在共用平台判定修改后复跑 Windows 游戏与 Apple 目标准备，保留原交付 |
| RFPORT-02-PREP | 仅在 Android 分端目录制作隔离 APK、装载与回放工具，离线构建 | ref_android 不持有移动设备。真机项待 LBSHIP-04 交接 |
| RFPORT-04-CACHE | 原作者仅接回 `probes/refactor/targets/web/worker.js`，另领独立工具副本、桌面和回环时段 | 丢失或错误的固定宿主缓存只能用同源原版补齐。验证错误和恢复，另签新包实测开窗及冷启动，保留所有先前档 |
| RFPORT-04-CACHE-LOGIC | 原作者单领 `tests/refactor/targets/web/test_cache_faults.cjs` | 将独立故障检查改为可在干净工程对当前 worker 运行的本地用例，不依赖仓外录制，不涉及设备或网络 |
| RFPORT-04-CACHE-TEST | `tests/refactor/targets/web/` 下 cache_probe.py、cache_probe.js、test_cache_probe.py、CACHE.md，另领桌面和回环时段 | 在隔离浏览器配置实际重放旧站点及更新的同批站点。对照丢项、服务器不一致、恢复和再次从缓存读取，用固定摘要离线复验 |
| RFPORT-04-CACHE-QA | 仅仓外独立目录与桌面、回环时段 | 用相同签发目录重验整个启动，在原始回执和独立副本上复核缓存丢失后的结果 |
| RFPORT-04-GESTURE | 原作者接回 Web 的 boot.js、测试目录 run.py，另预留的 verify.py 要保持原文以复验移动端旧档。新增 test_activation.py 与 ACTIVATION.md。独立仓外工具目录和桌面配置 | 保留 run07。新候选在 B3 展示后显式激活第二个窗口，默认拦截策略下实测，保留失败并复验整个状态机。仅沿用桌面预约，不涉及移动设备 |
| RFPORT-04-GESTURE-QA | 仓外独立验证目录和桌面浏览器时段 | 核实已签发的同批站点、首帧和并发窗口时序、拒旧与恢复。真实鼠标、浏览器自动化测试输入和模拟事件分开 |
| RFPORT-04-DESKTOP | 仅在 Web 分端目录制作固定宿主和缓存测试，用单独桌面浏览器配置回放 | ref-inspect 不持有移动设备。移动端待 LBSHIP-05 与相应手机交接 |
| RFPORT-03-PORTABLE、RFPORT-03-PORTABLE-HOST | 集成负责人分领仓外制包目录和 Windows 托管宿主，独立复核只读 | 从空目录重建 Windows 主机，核对可选 UIKit 引用编译、示例重放与候选交接。旧业务 DLL、私钥、工具链与真机验收均不入包 |
| RFPORT-03-PORTABLE-DIST | 集成负责人另领 `tests/refactor/targets/ios/handoff/` 的 pack.py、Check.py.in、Start.md.in | 用独立取得的 result.json 摘要核对源码和 Windows 录制。保持同一份声明与原版检查器。不得接入日常资产修改或正式模板 |
| RFPORT-03-PORTABLE-TEST | ref_apple 另领同目录 verify.py 和仓外复核目录 | 只离线重建及检查源码 ZIP。验证原件和错配反例。未启动设备，不能据此标记 RFPORT-03 完成 |
| RFPORT-03-TRANSFER | 同一 iOS 测试目录新增 transfer.py、test_transfer.py、TRANSFER.md，仅离线校验 | 依据已封存的计划逐件核对待拷贝或回读的业务交接目录。对漏文件、层级错误、额外文件、替换与恢复逐项验证。不得据此签收设备或渠道 |
| RFPORT-03-PREP | 仅在下表 iOS 目录准备独立目标、装载入口、宿主与回执检查。按本机 .NET 环境单独登记 | 无设备的准备不计 RFPORT-03 的执行。真机、签名和构建环境齐备后再领用该子项并重验 |

## 分端写入范围

13 包使用隔离宿主和测试目录。每一端独立领用，跨端共用的执行接口由 RFBOOT 交付。共用机器、签名条件和移动浏览器真机仍需分别预约。RFPORT-05 只汇总本次证据，不替各端签收。

| 分端子范围 | 对应子项 |
| --- | --- |
| probes/refactor/targets/windows/,tests/refactor/targets/windows/ | RFPORT-01 |
| probes/refactor/targets/android/,tests/refactor/targets/android/,probes/refactor/startup/Host/VerifiedPackage.cs | RFPORT-02 |
| probes/refactor/targets/ios/,tests/refactor/targets/ios/ | RFPORT-03 |
| probes/refactor/targets/web/,tests/refactor/targets/web/ | RFPORT-04 |
| tests/refactor/targets/channels/ | RFPORT-05 |
