# M0 实施任务

[功能与技术章节](../coverage.md) · [工作包索引](../../docs/TASKS.md) · [执行规则](../../docs/engineering/WORK.md)

**BASE** 空壳基线（[TASK-001-00](../001-m0/tasks.md)） · **DAS** 脚本探针（[TASK-001-01](../001-m0/tasks.md)） · **RML** 界面探针（[TASK-001-02](../001-m0/tasks.md)） · **SH** Shader探针（[TASK-001-04](../001-m0/tasks.md)） · **JOIN** 同壳装配（[TASK-001-05](../001-m0/tasks.md)） · **SWAP** 同壳换题（[TASK-001-06](../001-m0/tasks.md)） · **COST** 成本取样（[TASK-001-07](../001-m0/tasks.md)） · **REST** 独立恢复器（[TASK-001-08](../001-m0/tasks.md)） · **BRIDGE** 迁移样例（[TASK-001-09](../001-m0/tasks.md)）

前置列补充所属工作包的依赖。量级为初估，工期与证据分开核对。每项同时执行所属 TEST 的适用断言。

已交回的 JOIN、SWAP 和 COST-01 使用桌面 Chrome 或离线压缩。移动浏览器的中文交互与切包由 [FINAL-02](../005-m4/work.md) 复验，驻留与逐次冷启动仍由 COST-02、03 取样。

> 下表是原始登记，供旧看板复现。当前 Web 方案按[迁移规划](../retired-0020.md)解释范围及前置关系。旧平台与动画条目仅留档。

| 子项 | 交付 | 前置 | 验收操作与预期 | 反例与恢复 | 量级 | 独占条件 | 状态 | 负责人 | 证据 |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| BASE-01 | 固定依赖锁与导出清单 | - | 双端导出及编译参数可追溯 | 替换提交后清单对比报差异 | 2 | - | 随包 | - | - |
| BASE-02 | 重建双端空壳 | - | 两个干净目录的二进制与轨迹一致 | 污染输出目录不能冒充新批次 | 2 | - | 随包 | - | - |
| BASE-03 | 统一回放驱动 | - | 按步比较 Windows 与 Node wasm32 输入日志 | 截断输入不能生成通过报告 | 2 | - | 随包 | - | - |
| DAS-01 | 对齐宿主绑定布局 | - | 两端打印相同字段偏移 | 错位字段启动前被拒 | 2 | - | Done | NovaLead-Script | [daScript 双端解释与 Nano 对照](../../probes/script/evidence.md) |
| DAS-02 | 双端解释执行 | DAS-01 | 同一输入逐步核对返回值 | 脚本异常后下一次调用可用 | 3 | - | Done | NovaLead-Script | [daScript 双端解释与 Nano 对照](../../probes/script/evidence.md) |
| DAS-03 | Standalone静态路径 | DAS-02 | 已知程序在无编译入口时运行 | 未知程序拒载后旧程序仍运行 | 3 | - | Done | NovaLead-Script | [daScript 双端解释与 Nano 对照](../../probes/script/evidence.md) |
| DAS-04 | Nano裁剪对照 | DAS-03 | 同题分别记录初始化和导入符号 | 缺绑定不能降级为默认值 | 3 | - | Done | NovaLead-Script | [daScript 双端解释与 Nano 对照](../../probes/script/evidence.md) |
| DAS-05 | 核算脚本增量 | DAS-04 | 保留每档原始和逐文件压缩字节 | 漏算胶水时清单校验失败 | 2 | - | Done | NovaLead-Script | [daScript 双端解释与 Nano 对照](../../probes/script/evidence.md) |
| RML-01 | 裁剪第三方依赖 | - | 双端链接图移除字体库和可选解码器 | 重开禁用依赖能检出 | 2 | - | Done | NovaLead-UI | [RmlUi 无 FreeType 双端探针](../../probes/ui/evidence.md) |
| RML-02 | 接入字体回调 | RML-01 | 中英文混排度量与像素对齐 | 缺字使用占位后可补绘 | 3 | - | Done | NovaLead-UI | [RmlUi 无 FreeType 双端探针](../../probes/ui/evidence.md) |
| RML-03 | 收集绘制命令 | RML-02 | 按钮几何和裁剪可复查 | 过期纹理不能命中新页 | 2 | - | Done | NovaLead-UI | [RmlUi 无 FreeType 双端探针](../../probes/ui/evidence.md) |
| RML-04 | 绑定点击与改分 | RML-03 | 点击一次仅重排一次 | 点击边缘外得分不变 | 2 | - | Done | NovaLead-UI | [RmlUi 无 FreeType 双端探针](../../probes/ui/evidence.md) |
| RML-05 | 对照打包成本 | RML-04 | 按同一空壳计算字节增量 | 基线指纹不同拒绝作差 | 2 | - | Done | NovaLead-UI | [RmlUi 无 FreeType 双端探针](../../probes/ui/evidence.md) |
| WX-01 | 编制真机探测清单 | - | 列版本与能力字段和采集入口 | 缺设备记录恢复条件 | 1 | - | Done | NovaLead-Platform | [原真机探测清单（已按 ADR-0020 退场归档）](../retired-0020.md) |
| WX-02 | 实测宿主与WASM | WX-01 | 记录基础库版本与实例化耗时 | 不支持时显式标记缺失 | 2 | 微信主机 | Blocked | NovaLead-Platform | [原宿主核查（已按 ADR-0020 退场归档）](../retired-0020.md) |
| WX-03 | 实测WebGL2与中文上传 | WX-02 | 记录首帧与字形读回 | 上下文重建后旧纹理失效 | 2 | 微信主机 | Planned | - | - |
| WX-04 | 探测堆增长与旧视图 | WX-03 | 跨增长重新取视图且值不变 | 分配失败不写旧区间 | 2 | 微信主机 | Planned | - | - |
| WX-05 | 复核触控及前后台 | WX-04 | 恢复后可再次点击 | 旧手势不重复派发 | 2 | 微信主机 | Planned | - | - |
| SH-01 | 登记工具链与验证层 | - | 记录 slangc、spirv-cross、spirv-val 版本与 Vulkan 验证层 | 缺失分项列出且不报通过 | 1 | - | Done | NovaLead-Graphics | [工具链与验证层审计](../../probes/shader/evidence.md) |
| SH-02 | 固定三类着色器输入 | SH-01 | Sprite、SDF、RmlUi 均含绑定和预期像素 | 相同槽位冲突可定位 | 2 | 着色器工具 | Done | Codex | [Slang/Vulkan/WebGL2 全链实测与独立复核](../../probes/shader/evidence.md) |
| SH-03 | 生成中间表示与反射表 | SH-02 | 校验产物及字段布局 | 修改布局能定位首个偏差 | 3 | 着色器工具 | Done | Codex | [Slang/Vulkan/WebGL2 全链实测与独立复核](../../probes/shader/evidence.md) |
| SH-04 | 转译WebGL2源码 | SH-03 | 与手写对照核绑定 | 不支持的采样模式拒绝 | 3 | 着色器工具 | Done | Codex | [Slang/Vulkan/WebGL2 全链实测与独立复核](../../probes/shader/evidence.md) |
| SH-05 | 双真实后端回读 | SH-04 | 比较三类图像、深度与纹理方向 | 错误注入触发验证日志 | 3 | 图形主机 | Done | Codex | [Slang/Vulkan/WebGL2 全链实测与独立复核](../../probes/shader/evidence.md) |
| JOIN-01 | 冻结共用绑定输入 | - | 四种组合可回溯同一依赖锁 | 混入另一批次被拒 | 2 | - | Done | Codex | [Chrome158 WebGL2十档合并壳实测](../../probes/combined/evidence.md) |
| JOIN-02 | 复测两档中文按钮 | JOIN-01 | 得分10且横坐标376 | 重复回调不二次加分 | 3 | - | Done | Codex | [Chrome158 WebGL2十档合并壳实测](../../probes/combined/evidence.md) |
| JOIN-03 | 验证后台恢复重开 | JOIN-02 | 重开复位到零分和360 | 恢复不消费旧触点 | 2 | - | Done | Codex | [Chrome158 WebGL2十档合并壳实测](../../probes/combined/evidence.md) |
| JOIN-04 | 封存仅含A的运行壳 | JOIN-03 | 记录所有可执行依赖摘要 | 发现预置B专用分支拒绝封存 | 2 | - | Done | Codex | [Chrome158 WebGL2十档合并壳实测](../../probes/combined/evidence.md) |
| SWAP-01 | 独立编写封存后新题 | - | 仅凭公开接口产生新分支 | 封存前生成的输入拒用 | 2 | - | Done | Codex | [Chrome158 WebGL2同壳换包实测](../../probes/new-game/evidence.md) |
| SWAP-02 | 回放A到B再到A | SWAP-01 | 双击窗口内正确加25分 | 超窗与同步重复点击不会误奖 | 3 | - | Done | Codex | [Chrome158 WebGL2同壳换包实测](../../probes/new-game/evidence.md) |
| SWAP-03 | 验静态拒载及坏绑定 | SWAP-02 | 两种拒载后A均可继续 | 切回不保留B待定输入 | 2 | - | Done | Codex | [Chrome158 WebGL2同壳换包实测](../../probes/new-game/evidence.md) |
| SWAP-04 | 核对首次真实反馈 | SWAP-03 | 记录B首次等待与切换峰值 | 胶水发生变化判同壳失败 | 2 | - | Done | Codex | [Chrome158 WebGL2同壳换包实测](../../probes/new-game/evidence.md) |
| COST-01 | 逐文件压缩对照 | - | 复算 WASM 总量并对照 ≤1200000 B | 漏项或重复归因阻止汇总 | 2 | - | Done | Codex | [Chrome158 WebGL2包体冷启与绘制成本审计](../../probes/cost/evidence.md) |
| COST-02 | 空场景驻留采样 | COST-01 | 采样 30 秒，最大增量 <40000000 B | 缺宿主计数不得填零 | 2 | 微信主机 | Planned | - | [Chrome 采样完成，逐次冷启未达标，微信待测](../../probes/cost/evidence.md) |
| COST-03 | 独立冷启动取样 | COST-02 | 20 次分别测到 A 的首个可见得分，每次 <1500 ms | 超限轮次保留且不剔除 | 2 | 微信主机 | Planned | - | [Chrome 采样完成，逐次冷启未达标，微信待测](../../probes/cost/evidence.md) |
| REST-01 | 封存序列化程序 | - | 绑定摘要和版本随产物记录 | 损坏载荷拒收 | 2 | - | Done | NovaLead-Restore | [序列化Program与零前端独立恢复端实测](../../probes/restore/evidence.md) |
| REST-02 | 隔离读取端 | REST-01 | 无源码恢复且编译入口计数为零 | 仍链接编译器时输出最短依赖链 | 3 | - | Done | NovaLead-Restore | [序列化Program与零前端独立恢复端实测](../../probes/restore/evidence.md) |
| REST-03 | 复核恢复后首步 | REST-02 | 首个绑定调用对照完整库 | 错摘要拒载后可重试原件 | 2 | - | Done | NovaLead-Restore | [序列化Program与零前端独立恢复端实测](../../probes/restore/evidence.md) |
| BRIDGE-01 | 核对样例来源及容量行为 | - | 锁定摘要且两端容量一致 | 二次幂溢出保持旧输出 | 2 | - | 随包 | - | - |
| BRIDGE-02 | 对照单所有者队列 | - | 绕回后读出顺序一致 | 整批超限后释放再试无重复 | 2 | - | 随包 | - | - |
| BRIDGE-03 | 验证供应商私有桥 | - | 锁定头在私有实现可用 | 自有禁用头注入触发失败 | 2 | - | 随包 | - | - |
