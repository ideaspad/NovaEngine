# PLAY 子项与失败验收

[执行安排](plan.md) · [验收场景](spec.md) · [工作包](tasks.md) · [执行子项](work.md) · [契约](contracts/README.md) · [数据与证据](data-model.md)

在项目根执行 `python -B scripts/board.py --phase PLAY`。本表 19 组共 75 项，继承父包前置。规模 1、2、3 采用[现有工作量规则](../../docs/engineering/WORK.md)。一项一个可复跑的输出，失败后恢复和下一步有效操作也要交证。17、18、19 依次见[目录](contracts/layout.md)、[工程](contracts/dual-project.md)与[后续迁移](contracts/layout.md#batches)。先查前置，再按[安装首件](contracts/first-run.md)接手。

| 子项 | 交付 | 附加前置 | 正常用例 | 反例与恢复要求 | 规模 | 环境 | 状态 | 负责人 | 证据 |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| PLCASE-01 | 冻结星潮和星港的独立起点 | - | 分别登记代码、素材来源、方向、工具、制品摘要和断网输入。核对两份工程可以分别复制 | 换名复制星辉、借另一款的文件或缺授权均不接收，修复后从干净目录重做 | 1 | - | Done | play-case_origin-1dc | [本包证据](evidence/TASK-012-01.md) |
| PLCASE-02 | 独立推演两款游戏操作表 | PLCASE-01 | 星潮列出八波所有换道结果和 5、6、7、8 颗路线，星港列五种尺寸的双语命中、下降和实际落稳 | 强行注分、旧帧命中、只靠 LAUNCH 判落地或混用测试答案均应检出，恢复原输入 | 2 | - | Done | play-case_flight-1dc | [本包证据](evidence/TASK-012-01.md) |
| PLCASE-03 | 双目录接收和复跑 | PLCASE-02 | 交未参与实现的人按版本复跑，锁定基准画面、首处分歧、输入顺序和人工成本 | 串用另一游戏的主题、版号或预期应失败，按各自材料分别修复重建 | 1 | - | Done | play-kit_play-1dc | [本包证据](evidence/TASK-012-01.md) |
| PLKIT-01 | 清点公开安装输入 | - | 列出公开头、库、宿主、工具和版本，按前缀收集，搬到含中文和空格的新路径 | 撤走任一声明组件须指出缺项，不从仓库或另一安装补齐，恢复后复核 | 2 | - | Done | play-kitreceipt-1dc | [本包证据](evidence/TASK-012-02.md) |
| PLKIT-02 | 公开调试与 Windows 导出 | PLKIT-01,LBSHIP-01,RFFLOW-01 | 从单一安装创建 C# 工程，提供窗口、断点和导出命令，分别加载星潮和星港 | 错档语言包、两个工程根、越界引用或交叉资源在启动前拒绝，修正后复验 | 3 | Windows-host | Done | 1bc89d64-3e71-48d1-ad1f-04f800f0e8ad | [本包证据](evidence/TASK-012-02.md) |
| PLKIT-03 | 独立原生出口与卸载 | PLKIT-02 | 同一安装物仅选公开原生服务，应用持有循环，绘一帧后退出，核对依赖闭包 | 移走 VM 与场景库仍能运行，强制带入则失败，修复重装再验 | 2 | Windows-host | Done | play-kit_native-1dc | [本包证据](evidence/TASK-012-02.md) |
| PLTYPE-01 | 重现示例摘要错配 | - | 复跑 E1，生成另一项目的目录、默认值、范围、权限及字段诊断 | 只换回旧读取库必须拒绝，恢复配套库且其余五个程序集摘要不变 | 2 | - | Done | s2-e1 | [本包证据](evidence/TASK-012-03.md) |
| PLTYPE-02 | 生成星潮 Thruster 的构造和赋值 | PLTYPE-01 | 一次代码构建生成 speed 类型表、绑定、构造、赋值和配套读取库，默认 15，权限可查 | 去掉 update 仍可读但拒写，漏掉工厂或类型冲突阻止发布，修复重建 | 3 | - | Done | s2-typebuild | [本包证据](evidence/TASK-012-03.md) |
| PLTYPE-03 | 星港独立声明和双案发行裁剪 | PLTYPE-02 | 用不同命名空间与资源键生成两款的读取能力，对照项目专用和通用读取器的构建、启动、分配与体积 | 混入另一库或裁掉必需组件必须定位，补回后两套项目与发行包分别可读 | 2 | - | Done | s2-typemetric | [本包证据](evidence/TASK-012-03.md) |
| PLFIRST-01 | 用同一安装物调试两份副本 | - | 接收者将两个原样工程复制到不同中文目录，各自到达入口断点，复跑星潮换道、星港起降与换语 | 移除必需工具应指出缺件且不借本仓，恢复后用原工程启动 | 2 | Windows-host | Done | play-clean-agent-1dc | [本包证据](evidence/TASK-012-04.md) |
| PLFIRST-02 | 新增真正被调用的业务文件 | PLFIRST-01 | 各自在 Scripts/Features/TrialChange.cs 写一项可见变化，分别命中断点，诊断与画面都来自本次构建 | 移除该文件出现 CS0103，不得回放旧画面报成功，补回后两款各自重建再验 | 3 | Windows-GPU | Done | 1bc89d64-3e71-48d1-ad1f-04f800f0e8ad | [本包证据](evidence/TASK-012-04.md) |
| PLFIRST-03 | 独立交付两个离线玩家包 | PLFIRST-02 | 分别导出，移走 SDK、源码、开发工具与缓存，核对两款的画面和输入，重验无 VM 的原生入口 | 互换收据或缺业务文件必须拒绝，旧包可用，补回后从新路径冷启 | 2 | Windows-offline-GPU | Review | 1bc89d64-3e71-48d1-ad1f-04f800f0e8ad | [本包证据](evidence/TASK-012-04.md) |
| PLEDIT-01 | 机库新增第三架与身份历史 | - | 一次提交第三架、稳定放置号、飞船引用和账本，重开后核对三架均继承模板 40，撤销退役原号 | 漏登记、重用退役号或中断写入不能发布半套状态，恢复后再放置 | 3 | - | Done | s2-transaction | [本包证据](evidence/TASK-012-05.md) |
| PLEDIT-02 | 指定飞船调速和中文按钮改宽 | PLEDIT-01 | 只改目标为 80，半秒位移 20、20、40，移到首位再撤销与恢复继承。星港中文地面宽 378 改 420 | 速度 -1 留在旧画面，改 60 得 30。点 1010 命中、1020 仍未命中，其他状态与实例不变 | 3 | - | Done | s2-placement | [本包证据](evidence/TASK-012-05.md) |
| PLEDIT-03 | 常用改值的增量校验 | PLEDIT-02 | 加 0、100、1000、4000 个无关模板，热改一个值，分别计 Python 和 C# 读取与解析，零无关定义重解析 | 换依赖、删索引、制造坏边，扩检或重建与完整校验同判，修好可继续编辑 | 3 | - | Done | s2-scale | [本包证据](evidence/TASK-012-05.md) |
| PLEDIT-04 | 消费端差分 | PLEDIT-03 | 同源直读与脱源包复核默认、覆盖、别名和无符号上下界，执行实际效果构造 | 负零、越界和错误词法在源字段提前拒绝，换回 0 两路均能发射 | 2 | - | Done | s2-parity | [本包证据](evidence/TASK-012-05.md) |
| PLLOOP-01 | 回调内投递与安全点 | - | 保留直接调用旧反例，改为投递，后续行为仍执行，立即与跨帧完成都在安全点发布 | 取消、乱序、模拟暂停、关闭并发时只结束一次，恢复后可再次请求 | 3 | - | Done | s2-typebuild | [本包证据](evidence/TASK-012-06.md) |
| PLLOOP-02 | 机库双装入与会话隔离 | PLLOOP-01 | 同源双装入互不串写，重挂和转移分开，星港两个实例的语言、升降和尾焰独立 | 验证失败保留机库，激活失败报已提交，旧图像及回包不得写新局，重开再验 | 2 | - | Done | s2-hangar | [本包证据](evidence/TASK-012-06.md) |
| PLLOOP-03 | 遍历成本显式化 | PLLOOP-02 | 按 128、512、1024 个对象求和，比较每轮取属性共 2n+1 次、一次捕获与缓存复用 | 让遍历间发生增删，旧视图不可误写新对象，刷新后计数与顺序正确 | 2 | - | Done | s2-indexcs | [本包证据](evidence/TASK-012-06.md) |
| PLLOOP-04 | 独立批次与缓冲寿命 | PLLOOP-03 | 同一画面比较原生、托管、混合与直绘，核对转换次数、在途字节和依赖 | 延后十帧完成通知并切换场景，队满须显式拒绝，恢复后画面正确并清空租约 | 3 | Windows-GPU | Done | s2-packtrim | [本包证据](evidence/TASK-012-06.md) |
| PLVIEW-01 | 锁定并修复标题重叠反例 | - | 重现 E4 原布局与 x=240 对照，只前移标题，验证右区由 191 个变化像素降到 0 | 故意恢复末尾补画须报冲突，重置后两处动作各触发一次 | 2 | Windows-GPU | Done | s2-e1 | [本包证据](evidence/TASK-012-07.md) |
| PLVIEW-02 | 星港换肤与同版命中 | PLVIEW-01 | 在五种尺寸实点双语和起降控件，皮肤按顺序提交绘制与裁剪，按确认展示版本逆序命中 | 提交失败保留仍有效布局，旧捕获过期拒绝，成功展示后新按钮可用 | 3 | Windows-GPU | Done | 1bc89d64-3e71-48d1-ad1f-04f800f0e8ad | [本包证据](evidence/TASK-012-07.md) |
| PLVIEW-03 | 中文多行与列表末尾 | PLVIEW-02 | 实绘八字两行和三行，触达第 4095 项，滚动复用后可聚焦正确业务键 | 重复尾键保留负例，迟到图片与按压不会误作用于复用项，修正尾键后再点一次 | 3 | Windows-GPU | Done | s2-typerun | [本包证据](evidence/TASK-012-07.md) |
| PLVIEW-04 | 星潮一次反馈与星港连续尾焰 | PLVIEW-03 | 固定事件、反馈开启且容量充足时发 12 颗，超过 500 毫秒归零。尾焰 120 Hz 连续 240 帧，后半段两侧逐帧达标 | 旧播放器报告无效，重绘和多视口不多推进，容量不足报丢弃，恢复后重播新事件 | 2 | Windows-GPU | Done | s2-vfxcs | [本包证据](evidence/TASK-012-07.md) |
| PLRACE-01 | 从星潮机库到战斗再返回 | PLFIRST-02 | 整合双项目同版候选，按真实输入进入 Flight 再回机库。原战斗 100 步每秒，不受预览调速影响 | 模板缺失时保留旧场景，激活后失败如实上报，修复后重进，迟到点击无效 | 2 | Windows-GPU | Done | 1bc89d64-3e71-48d1-ad1f-04f800f0e8ad | [本包证据](evidence/TASK-012-08.md) |
| PLRACE-02 | 八波换道和水晶边界 | PLRACE-01,PLSTATE-02 | 星潮接领取、账本回执和星光。分别操作 5、6、7、8 颗，25 秒存活且至少 6 颗获胜，A 胜局可领一次，暂停恢复正常 | 连续错四次提前死亡，5 颗有命仍判负。检测注分、重复处理、恢复时跳步，重试不继承 | 3 | Windows-GPU | Done | 1bc89d64-3e71-48d1-ad1f-04f800f0e8ad | [本包证据](evidence/TASK-012-08.md) |
| PLRACE-03 | 星港起降与切换语言 | PLRACE-02 | 星港接入随包 A，五种尺寸复跑地面、升空、换语、下降和反向，落稳后直接再起飞，记录位置、粒子和命中 | 文案提前变化不算落地，失焦旧按压不生效，重开与第二实例不串语言或粒子 | 3 | Windows-GPU | Done | 1bc89d64-3e71-48d1-ad1f-04f800f0e8ad | [本包证据](evidence/TASK-012-08.md) |
| PLTRACE-01 | 项目发现与原帧选择 | - | 视口和命令行列出相同能力、视口、来源、放置与活跃代次，未开放结果明确标记 | 两份装入或目标被遮挡时不猜首项，限定实例后可重新查询 | 2 | - | Done | s2-editcli | [本包证据](evidence/TASK-012-09.md) |
| PLTRACE-02 | 受限修改与撤销 | PLTRACE-01,PLEDIT-02 | 按声明和项目许可展示影响、重载与撤销，批准后提交，重读相同操作号 | 越权、同值换版、运行层遮蔽或并发移动均拒绝，重新定位和批准再操作 | 3 | - | Done | s2-transaction | [本包证据](evidence/TASK-012-09.md) |
| PLTRACE-03 | 从实点追到两种业务结果 | PLTRACE-02,TASK-012-08,TASK-012-10 | 分别按随包 A 的同次操作关联命中、受理和星潮入账与星光、星港切换语言与起飞轨迹，分清已发生、未发生和缺证 | 伪成功、旧帧补图、断线、记录覆盖均不得重放动作，按原回执复核 | 3 | Windows-GPU | Done | 1bc89d64-3e71-48d1-ad1f-04f800f0e8ad | [本包证据](evidence/TASK-012-09.md) |
| PLSTATE-01 | 星潮活动资格与持久化 | - | 按本地玩家与活动确定唯一资格，独立未领档分别验证胜且至少 6 或 8 颗，保持原胜负 | 请求超时不盲目重发，严格规则拒绝 6、7 颗后同档 8 颗仍可成功，重复回执不增发 | 2 | - | Done | s2-transaction | [本包证据](evidence/TASK-012-10.md) |
| PLSTATE-02 | 模拟结算的中断矩阵 | PLSTATE-01 | 在请求前后、结算前后、存档前后强停，逐次核对余额、已领与重试 | 回退存档和请求号不丢已领结果，损坏副本拒绝清档，修复后补查原记录 | 3 | - | Done | s2-indexpy | [本包证据](evidence/TASK-012-10.md) |
| PLSTATE-03 | 星港首降解锁和跨版本隔离 | PLSTATE-02 | 用独立状态夹具复核首次落稳后地面换语解锁、挂起保持、重开复位及星潮已领兼容，实际 B 留待安装后制作 | 空中与下降中换语不能抵扣，失效回包不能解锁新局或重复入账，修复后各自状态可读 | 2 | - | Done | s2-portplay | [本包证据](evidence/TASK-012-10.md) |
| PLRISK-01 | Windows 选择和保留已确认版 | RFPORT-01 | 冻结已装宿主后再交 B，实际执行、确认、离线重启，另在已有 B 时添加 C | 缺依赖和尝试写入失败分测，C 启动前确定失败保留可用 B，修正后重试 | 2 | Windows-host | Done | s4-risk | [本包证据](evidence/TASK-012-11.md) |
| PLRISK-02 | Web 事务和站点缓存 | - | 先复现 E7，由 RFPORT-04 提供修复候选，事务确定中止时同次复核 A，确认由游戏实例提交 | 空错误、提交未知、双页迟到和宿主缺件分测，补同摘要文件再离线验证 | 3 | Web-desktop | Done | 43270b9b-2e45-4cb6-9e2f-5c9d1dd924a3 | [本包证据](evidence/TASK-012-11.md) |
| PLRISK-03 | iOS 固定宿主可行性 | - | 与 LBPORT-03、RFPORT-03 对照，先核签名和裁剪，在原安装上执行新业务并离线重启 | 重装、预埋或只有模拟器无效，分别补 iPhone 与 iPad 的安装和恢复记录 | 3 | iOS-devices | Planned | - | - |
| PLRISK-04 | Android 独立替换 | RFPORT-02 | 对签名实机复核宿主摘要未变、裁剪后回调可达、冻结后制作的新业务生效 | 中断更新、破坏依赖时复核旧组合，再交修正版，用真实业务结果验收 | 2 | Android-devices | Done | abe0a1f2-5260-438b-94d2-94f0a0b152ad | [本包证据](evidence/TASK-012-11.md) |
| PLRISK-05 | 目标与渠道复核表 | - | 为各目标登记候选地区、渠道、提交责任、复核点及证据来源，明确技术与实际获取路径 | 缺设备、缺渠道依据与技术不可达分列，未定不得默认可发，补证后重评 | 1 | - | Planned | - | - |
| PLROUND-01 | 冻结两款游戏的开发与发行档 | PLRISK-01 | 分别锁定项目、声明、素材、框架、内容和业务 A，安装后重放水晶路线与起降换语 | 换声明、少业务模块或暗连源码树均须失败，恢复以后可脱源启动 | 2 | Windows-GPU | Done | 1bc89d64-3e71-48d1-ad1f-04f800f0e8ad | [本包证据](evidence/TASK-012-12.md) |
| PLROUND-02 | 两套独立后制业务更新 | PLROUND-01 | 先封存各自已安装 A，再分别制作 B。暂存仍 A，重启后星潮领取由 6 到 8，星港首降后须换语再起飞 | 中止确认分测回 A 与保留 B，已确认 B 再遇坏 C 仍可用，另一游戏与旧档不受影响 | 3 | Windows-GPU | Review | 34c66c61-a3e5-4957-9805-672358909789 | [本包证据](evidence/TASK-012-12.md) |
| PLROUND-03 | 玩家包隔离和首轮成本 | PLROUND-02,TASK-012-04 | 两作分别核对依赖、符号、端口和离线输入，同负载比较改值到正确展示、分配、内存、停顿和帧尾 | 注入开发控制作为负例必须检出，剔除后不可连接，换坏内容再恢复一次 | 2 | Windows-GPU | Planned | - | [首启对照](evidence/windows-95.md)与[本机启动与预算](evidence/windows-96.md) |
| PLHAND-01 | 陌生接收者从安装到改版 | - | 换机复跑双游戏首件，从画面选中目标飞船和中文地面按钮，限定范围调速或改宽、验证并撤销 | 仅靠原作者指导或手写映射才能完成要计接管，换机器改路径后再做 | 2 | Windows-GPU | Planned | - | - |
| PLHAND-02 | 同题的人工与 Agent 接手 | PLHAND-01 | 在同一版本和预算下分别完成两款游戏的另一项改版，交差异、授权与业务证据 | 无法限定共享来源到一局时应拒绝，另测可做题，保留误拒与重试全记录 | 3 | Windows-GPU | Planned | - | - |
| PLHAND-03 | 独立重放与修复去向 | PLHAND-02 | 另一位复核者独立应用变更并核对事实、成本和未变范围，原始失败不覆盖 | 混入改错飞船、只发星光未到账、按钮变宽却未命中或截图过期，均须报错并重测修复 | 2 | Windows-GPU | Planned | - | - |
| PLPORT-01 | Windows 正式目标对照 | LBSHIP-01,PLRISK-01 | 用 D3D12 实机复跑桌面候选和长稳，核对手柄、DPI、退出和实际后端 | 最小化与设备重建后旧输入取消，新点击只执行一次，软件后端不能签收 | 2 | Windows-GPU | Planned | - | [首启对照](evidence/windows-95.md)与[本机显示与长稳](evidence/windows-96.md) |
| PLPORT-02 | Android GLES3 | LBSHIP-04,PLRISK-04 | 两作签名安装、AAB 派生安装逐一复核，实测战斗与起降、更新、五次前后台与长稳 | 重建 Surface、旋转和强停后核对首次呈现与下一输入，升级失败可恢复 | 3 | Android-devices | Planned | - | - |
| PLPORT-03 | Android Vulkan | LBSHIP-04,PLRISK-04 | 同摘要跨设备验证 Vulkan 基础、增强档与实际协商，复测长稳和业务恢复 | 只缺增强能力应走基础，缺基础应拒绝，禁止转 GLES 伪通过，补齐真机复验 | 3 | Android-devices | Planned | - | - |
| PLPORT-04 | iPhone 与 iPad | LBSHIP-02,RFPORT-03,PLRISK-03 | 核对签名、Metal、裁剪和安装后才制作的 B，两类真机逐台复测长稳 | 部署下限与现代设备分列，升级未确认回旧版，重签整包不计入业务更新 | 3 | iOS-devices | Planned | - | - |
| PLPORT-05 | Web 桌面冻结站点 | LBSHIP-03,PLRISK-02 | 用正式桌面浏览器运行游戏、复核启动与离线恢复，冻结开发和发行两版各自清单 | 错缓存、双页写入和上下文丢失受控恢复，修改文件后须重封整批 | 3 | Web-desktop | Planned | - | - |
| PLPORT-06 | Web 移动 Chrome | PLPORT-05,LBSHIP-05,RFPORT-04 | Android Chrome 复用桌面同档原制品，复验旋转、触控、恢复和离线更新 | 禁止换包或 WebView 代验，页面隐藏后的旧点击不能落入新局，重新点击正常 | 3 | Android-devices | Planned | - | - |
| PLPORT-07 | Web 移动 Safari | PLPORT-05,LBSHIP-05,RFPORT-04 | iOS Safari 复用桌面同档原制品，复验可视区域、输入、缓存选择与长稳 | 模拟器无效，储存失效后不能混装，补齐同版站点后重新离线验证 | 3 | iOS-devices | Planned | - | - |
| PLSHIP-01 | 按安装交接重验 | RFCUT-01 | 用迁移交付的 SDK 重建两个工程，复验无框架原生、机库编辑与星港双语布局 | 手补 DLL、示例键或旧路径依赖须失败，按原包修复后重测 | 2 | - | Planned | - | - |
| PLSHIP-02 | 同批发行与渠道差异 | PLSHIP-01,RFCUT-02 | 逐端关联已签收的制品、规则选择、分发条件和独立复核，同版原证据只引用一次 | 换摘要、缺区域依据、缺权限或混入开发通道均须阻止放行，退回原包重验 | 2 | - | Planned | - | - |
| PLSHIP-03 | 切换后清洁重建 | PLSHIP-02,TASK-011-15 | 从退役后干净基线重建，核对 13 个受影响用例和两款游戏逐端同版复核索引 | 只变分类、漏旧链接或重用旧制品须拒绝，恢复成套入口后补测，禁止用进度代签 | 3 | - | Planned | - | - |
| PLVALUE-01 | 确定试点与比较条件 | - | 登记真实团队、目标设备、交付复核日、两次改版及不可妥协的结果，冻结分母 | 没有外部团队或渠道信息则列明缺口，禁止拿公开游戏自测补数 | 1 | - | Planned | - | - |
| PLVALUE-02 | 独立作者与 Web 样本 | PLVALUE-01,TASK-012-13 | 由外部作者从空目录原创，独立复核 GAME-01 及 GAME-02 两款离线 Web 工程的同版记录 | 仓内两款、既有换皮或内置计分不计，缺样本保持待验 | 2 | - | Planned | - | - |
| PLVALUE-03 | 陌生题与独立盲测 | PLVALUE-01,TASK-012-13 | 另行封题，按原协议保留新玩法、UI 与保状态改规则的人工和模型分母 | 全拒绝逐题判误拒，预制回放不算实测，泄题时另开批次且保留原分母 | 3 | - | Planned | - | - |
| PLVALUE-04 | 自研与替代方案复盘 | PLVALUE-02,PLVALUE-03 | 同等工具下比较首交与两次改版的成本，另列两种读取器对照和维护估算，提出投入建议 | 漏算培训、复核、移植或缺渠道时不裁决优势，补齐后再审投入 | 2 | - | Planned | - | - |
| PLTREE-01 | 目录边界与双游戏架构 | - | 列出全部业务根目录、现有主入口、目标职责、消费方和回退要求，区分源树与安装物 | 将未建目录写成运行入口、把两作带入默认出包或只有目标树时退回，恢复真实对照 | 2 | - | Done | 1bc89d64-3e71-48d1-ad1f-04f800f0e8ad | [本包证据](evidence/TASK-012-17.md) |
| PLTREE-02 | 从任务、项目和文档互查 | PLTREE-01 | 从首页、任务索引和文档总索引找到星潮和星港、工具与测试。看板可查新组，保留旧交接 | 只命中另一款游戏、历史 PLAY 编号混用或漏记旧入口须纠正，从三个起点重查 | 2 | - | Done | layout-board-1dc | [本包证据](evidence/TASK-012-17.md) |
| PLTREE-03 | 把入口文档纳入链接检查 | PLTREE-01 | 覆盖规定源码目录的各级 README，本地链接和围栏错误定位到原行，保留现有文档统计 | 断开链接、越界及未闭合围栏均报错，修复后检查通过，不把历史报告变成新规范 | 1 | - | Done | layout-pair-links-1dc | [本包证据](evidence/TASK-012-17.md) |
| PLTREE-04 | 守住目录表和产品依赖方向 | PLTREE-02,PLTREE-03 | 复核实有业务根、双工程入口和正式 CLI 与 SDK 的直接依赖，把检查纳入 scripts 测试 | 漏根、错链到另一工程或从测试和样例导入实现须检出，恢复后通过 | 1 | - | Done | 1bc89d64-3e71-48d1-ad1f-04f800f0e8ad | [本包证据](evidence/TASK-012-17.md) |
| PLPAIR-01 | 星潮独立工程 | - | 四份原业务脚本归 Scripts，保留两套 PNG、横屏和原逻辑。仓外编译并添加递归源 | 移除入口或 SDK 源须失败，恢复后编译，素材生成脚本不混入 | 2 | - | Done | layout-projects-1dc | [本包证据](evidence/TASK-012-18.md) |
| PLPAIR-02 | 星港独立工程 | - | 保留竖屏、原起降逻辑和两套字图，独立编译复制出的项目并核对嵌套源 | 新增无关资产脚本不应编入，移除入口阻止构建，恢复后通过 | 2 | - | Done | layout-projects-1dc | [本包证据](evidence/TASK-012-18.md) |
| PLPAIR-03 | 共用工程读取与准备 | PLPAIR-01,PLPAIR-02 | 在隔离工具树读两个工程，改名、搬迁与递归脚本均能经 inspect 和 prepare，IDE 源集合一致 | 越界、缺件、大小写、破损和中途改源须拒绝，不覆盖原输出，补正后可重试 | 3 | - | Done | layout-pair_cli-1dc | [本包证据](evidence/TASK-012-18.md) |
| PLPAIR-04 | 正式内容构建与兼容入口 | PLPAIR-03 | 对照两款游戏四端双档双主题共 32 份交付、组装源码、头与旧命令，复验 Relay 素材覆盖 | 调换槽序须被独立兼容检查检出，恢复后桥、两个主题与预览重新匹配 | 2 | - | Done | layout-content-1dc | [本包证据](evidence/TASK-012-18.md) |
| PLPAIR-05 | 桌面 SDK 正式生产入口 | - | 在没有 tests、samples、games 的源树构建 Windows 与 Web SDK，对照旧入口无 Halo 清单和文件 | 缺构建输入须失败，补回后干净复建，旧 Windows 默认保留 Halo | 2 | Windows-host | Done | layout-pair-sdk-1dc | [本包证据](evidence/TASK-012-18.md) |
| PLPAIR-06 | 双工程复建与默认 CPU 回归 | PLPAIR-04,PLPAIR-05 | 两作在仓外用同版 SDK 分别构建 Windows shipping 并验包，默认运行含两作的 18 步 CPU 回归 | 互换收据或缺必要结果不得通过。恢复各自清单后复验，不签收设备能力 | 2 | Windows-host | Done | layout-pair-ci-1dc | [本包证据](evidence/TASK-012-18.md) |
| PLLAYOUT-01 | 官方框架和绑定源码迁移 | TASK-012-03 | 按安装单元将绑定和场景表现移到 framework，保持公开安装名，以两作、原生和可选包复验 | 混入同名不同大小写文件、旧路径或其他 SDK 须失败，按批恢复后重建 | 3 | - | Planned | - | - |
| PLLAYOUT-02 | 宿主与模板拆分 | PLLAYOUT-01 | 从无窗口到四端逐批统一执行入口，分别验模板生成、窗口、输入、呈现、退出和更新 | 出现双循环、二次提交、恢复丢状态或漏编源码时回退该端，重新复测 | 3 | - | Planned | - | - |
| PLLAYOUT-03 | 统一工具和 SDK 交付定义 | PLLAYOUT-02 | 正式命令、库安装和打包配方由产品目录提供，无测试树可生成安装物并复跑双案 | 移走示例或旧测试夹具导致调用失败时恢复上一可用批次，消除隐式引用后重建 | 3 | - | Planned | - | - |
| PLLAYOUT-04 | 抽离可运行专项样例 | PLLAYOUT-03 | Circuit、Orbit、星辉只依赖公开工具，录制和答案留在验证侧，专项错误仍可观察 | 移走 tests 无法运行或 SDK 自动夹带样例就退回，补齐项目再测 | 2 | - | Planned | - | - |
| PLLAYOUT-05 | 按能力组织测试并核对旧调用者 | PLLAYOUT-04 | 按用例名、参数、反例和回放对照旧发现清单，复跑 Circuit 基线、A07 和宿主检查 | 替换一条用例却保持总数不变必须检出，恢复原输入或完成逐件交接后再验 | 3 | - | Planned | - | - |
| PLLAYOUT-06 | 引擎模块按依赖收束 | PLLAYOUT-05,TASK-012-12 | 划分服务、装配与开发桥，检查头文件、依赖、符号、原生、混合批次和两款游戏 | 隐式引入 VM、游戏、工具或第二份实现须失败，回退该模块并清洁重建 | 3 | - | Planned | - | - |
| PLLAYOUT-07 | 退出旧路径和转发 | PLLAYOUT-06,TASK-012-15 | 核实际调用者和退役签收，完成移除缓存与旧位置后的 SDK、双工程及无 VM 重建 | 旧消费者丢失或仍需旧路径时恢复本批转发，不重写历史证据，补验后再退役 | 2 | - | Planned | - | - |

<a id="targets"></a>
## 分端写入范围

以下三组按独立目录拆开，不同设备可以并行。首批目录与工具按[文件交接](contracts/layout.md#p0)保留独立结果。其余共用范围依次登记。资源名称是调度类别，实测前核对原任务和具体设备。原生、浏览器或宿主若共用机器、屏幕、GPU、测试账户或端口，按真实占用串行交还。证据页集中合并，分端写者各交材料。

| 分端子范围 | 对应子项 |
| --- | --- |
| tests/play/risks/windows/ | PLRISK-01 |
| tests/play/risks/web/ | PLRISK-02 |
| tests/play/risks/ios/ | PLRISK-03 |
| tests/play/risks/android/ | PLRISK-04 |
| tests/play/risks/scope/ | PLRISK-05 |
| tests/play/targets/windows/ | PLPORT-01 |
| tests/play/targets/android/gles/ | PLPORT-02 |
| tests/play/targets/android/vulkan/ | PLPORT-03 |
| tests/play/targets/ios/ | PLPORT-04 |
| tests/play/targets/web/desktop/ | PLPORT-05 |
| tests/play/targets/web/android/ | PLPORT-06 |
| tests/play/targets/web/ios/ | PLPORT-07 |
| tests/play/pilot/setup/ | PLVALUE-01 |
| tests/play/pilot/projects/ | PLVALUE-02 |
| tests/play/pilot/trials/ | PLVALUE-03 |
| tests/play/pilot/comparison/ | PLVALUE-04 |

**Windows 设备。** PLFIRST-03 的本机部分已交回，剩余为另一台离线机器的 GPU 验收，登记为 `Windows-offline-GPU`。本机 `Windows-GPU` 按每次实际认领独占，交回后再由下一组取用。

**分端前置。** PLRISK 只读原包提供的候选和样本。修复归当前平台包，早试与其正式签收可分开，不能用一端的成功替代另一端。未取得修复候选时先归还设备和端口，禁止占住实测资源等待原包。某一子项受阻时保持其余独立子项可调度。PLPORT 从 12 后按端承接原签收，移动 Web 继承桌面同批制品。失效或重新签发后，旧记录仅供定位，所有依赖该版本的结果按[矩阵](contracts/targets.md)复核。

**举证。** 每包启动时新建 `evidence/TASK-012-NN.md`。反例要记录投入的错误、期望拒绝点、保住的状态和修复后结果。按[数据与证据](data-model.md)逐行交独立复核。进入 Review、Blocked、Done 时使用本包证据链接，子项与父包分别判定。共享文档的交接遵循[协作规程](../../docs/engineering/COLLABORATION.md)。
