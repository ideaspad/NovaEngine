# M4 实施任务

[功能与技术章节](../coverage.md) · [工作包索引](../../docs/TASKS.md) · [执行规则](../../docs/engineering/WORK.md)

**PROBE** 本地探针（[TASK-005-02](../005-m4/tasks.md)） · **BLIND** 独立盲测（[TASK-005-02](../005-m4/tasks.md)） · **RELOAD** 事务热更（[TASK-005-03](../005-m4/tasks.md)） · **HOT** 热更回归（[TASK-005-03](../005-m4/tasks.md)） · **LANG** 语言资产（[TASK-005-04](../005-m4/tasks.md)） · **LOC** 语言切换（[TASK-005-04](../005-m4/tasks.md)） · **COOK** 资产导入（[TASK-005-07](../005-m4/tasks.md)） · **FX** 二维特效（[TASK-005-08](../005-m4/tasks.md)） · **DIAG** 性能诊断（[TASK-005-09](../005-m4/tasks.md)） · **PKG** 项目构建（[TASK-005-10](../005-m4/tasks.md)） · **EXPORT** 平台导出（[TASK-005-10](../005-m4/tasks.md)） · **REL** 发布边界（[TASK-005-10](../005-m4/tasks.md)） · **QA** 端到端工具（[TASK-005-11](../005-m4/tasks.md)） · **BENCH** 性能对照（[TASK-006-01](../006-m5/tasks.md)） · **FINAL** 二维真机复核（[TASK-006-02](../006-m5/tasks.md)）

前置列补充所属工作包的依赖。量级为初估，工期与证据分开核对。每项同时执行所属 TEST 的适用断言。

> 下表保留原批次的调度状态。标注重验的行仍需当前工程的实测记录，历史 Done 仅供追溯。当前 Web 方案按[迁移规划](../retired-0020.md)解释范围及前置关系。旧平台与动画条目仅留档。

| 子项 | 交付 | 前置 | 验收操作与预期 | 反例与恢复 | 量级 | 独占条件 | 状态 | 负责人 | 证据 |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| PROBE-01 | 注册本地会话与能力 | CROSS-04 | 仅本地开发档启用 | 重置后旧请求拒绝 | 2 | - | Done | Codex | [本地Probe与离线盲测实测](../../tests/blind/evidence.md) |
| PROBE-02 | 编译检查 | PROBE-01 | 定位文件与行号 | 失败不改已运行代码 | 2 | - | Done | Codex | [本地Probe与离线盲测实测](../../tests/blind/evidence.md) |
| PROBE-03 | 指定步数执行 | PROBE-02 | 精确到目标固定步 | 越界请求拒绝 | 2 | - | Done | Codex | [本地Probe与离线盲测实测](../../tests/blind/evidence.md) |
| PROBE-04 | 检查对象与DOM | PROBE-03 | 关联世界与布局版本 | 销毁节点不能复用旧结果 | 2 | - | Done | Codex | [本地Probe与离线盲测实测](../../tests/blind/evidence.md) |
| PROBE-05 | 同源注入输入 | PROBE-04 | 动作走正式路由 | 重复请求号不二次执行 | 2 | - | Done | Codex | [本地Probe与离线盲测实测](../../tests/blind/evidence.md) |
| PROBE-06 | 验证软件离屏截帧协议 | PROBE-05 | 返回软件像素与帧号并标记来源 | 请求 GPU 而无后端时明确拒绝 | 2 | - | Done | Codex | [离屏证据，真实截帧见 PROBE-08](../../tests/authoring/evidence.md) |
| PROBE-07 | 提交热更新请求 | PROBE-06 | 区分受理与完成 | 过期会话不得发布 | 2 | - | Done | Codex | [本地Probe与离线盲测实测](../../tests/blind/evidence.md) |
| PROBE-08 | 正式游戏请求真实 GPU 截帧 | PROBE-06 | 同一会话将输入序号、模拟步、DOM、实际提交帧号与回读像素关联 | 软件帧、旧设备代次、缺读回或跨局拼接均不可放行 | 3 | GPU | Done | Codex | [正式游戏双硬件GPU截帧互证实测](../../tests/probe08_gpu/evidence.md) |
| BLIND-01 | 生成玩法接口文档 | PROBE-07 | 公开签名与绑定一致 | 私有字段不导出 | 2 | - | Done | Codex | [本地Probe与离线盲测实测](../../tests/blind/evidence.md) |
| BLIND-02 | 独立封题 | BLIND-01 | 参考解和隐藏断言分离 | 题面泄漏单列 | 2 | - | Done | Codex | [本地Probe与离线盲测实测](../../tests/blind/evidence.md) |
| BLIND-03 | 汇总盲测回合 | BLIND-02,PROBE-08 | 状态布局与像素互证 | 失败和人工介入不删分母 | 3 | - | Blocked | Codex | [离线7轮盲测与待真实大模型在线盲测](../../tests/blind/evidence.md) |
| RELOAD-01 | 识别变更闭包 | PROBE-07 | 关联程序同批处理 | 缺依赖不启动交换 | 2 | - | Done | DSH | [事务热更双端72项实测](../../tests/reload/evidence.md) |
| RELOAD-02 | 按稳定字段交接同代状态 | RELOAD-01 | 契约允许的新增脚本字段填入默认值 | 字段身份或类型错配拒绝 | 2 | - | Done | DSH | [事务热更双端72项实测](../../tests/reload/evidence.md) |
| RELOAD-03 | 原子替换多程序绑定 | RELOAD-02 | 旧调用排空后发布 | 末项失败整批撤销 | 3 | - | Done | DSH | [事务热更双端72项实测](../../tests/reload/evidence.md) |
| HOT-01 | 核验热更得分交接 | RELOAD-03 | 10分后改规则再点得30 | 失败分支仍只加10 | 2 | - | Done | DSH | [事务热更双端72项实测](../../tests/reload/evidence.md) |
| HOT-02 | 注入旧回调 | HOT-01 | 切换后新事件只到新实例 | 取消候选不改变旧程序 | 2 | - | Done | DSH | [事务热更双端72项实测](../../tests/reload/evidence.md) |
| LANG-01 | 生成字符串表 | HUD-02 | 稳定键映射可复查 | 重复译文键定位源行 | 2 | - | Done | DSH | [本地化与CLDR复数双端711项实测](../../engine/localization/evidence.md) |
| LANG-02 | 编译消息格式 | LANG-01 | 命名参数转义及复数正确 | 缺参数可诊断 | 2 | - | Done | DSH | [本地化与CLDR复数双端711项实测](../../engine/localization/evidence.md) |
| LANG-03 | 解析语言回退图 | LANG-02 | 按标签稳定选取语言 | 循环引用拒绝 | 2 | - | Done | DSH | [本地化与CLDR复数双端711项实测](../../engine/localization/evidence.md) |
| LOC-01 | 发布不可变语言快照 | LANG-03 | 文本与布局同版 | 绑定失败恢复旧界面 | 3 | - | Done | DSH | [本地化与CLDR复数双端711项实测](../../engine/localization/evidence.md) |
| LOC-02 | 取消旧语言捕获 | LOC-01 | 旋转切换后可再次点击 | 原位置松开不触发新按钮 | 2 | - | Done | DSH | [本地化与CLDR复数双端711项实测](../../engine/localization/evidence.md) |
| LOC-03 | 测试复杂排版 | LOC-02 | 伪本地化标记越界 | 缺整形能力不能声明支持 | 2 | - | Done | DSH | [本地化与CLDR复数双端711项实测](../../engine/localization/evidence.md) |
| LOC-04 | 验证语言偏好持久化 | LOC-03 | 重启读取有效选择 | 损坏偏好回退可用语言 | 2 | - | Done | DSH | [本地化与CLDR复数双端711项实测](../../engine/localization/evidence.md) |
| ANIM-01 | 分离三时钟 | PLAY-05 | 暂停后界面动画继续 | 模拟时钟不前进 | 2 | - | Done | Codex | [已按 ADR-0020 退场归档](../retired-0020.md) |
| ANIM-02 | 采样曲线与Tween | ANIM-01 | 端点和循环边界一致 | 零时长无除零 | 2 | - | Done | Codex | [已按 ADR-0020 退场归档](../retired-0020.md) |
| ANIM-03 | 仲裁同属性写入 | ANIM-02 | 同优先级顺序稳定 | 失效目标不写 | 2 | - | Done | Codex | [已按 ADR-0020 退场归档](../retired-0020.md) |
| ANIM-04 | 更新序列帧 | ANIM-03 | 跨多帧仍定位正确图块 | 丢失图集保留占位 | 2 | - | Done | Codex | [已按 ADR-0020 退场归档](../retired-0020.md) |
| MARK-01 | 正反向跨圈采样 | ANIM-04 | 正向9和1逆向1和9 | 边界事件不重发 | 2 | - | Done | Codex | [已按 ADR-0020 退场归档](../retired-0020.md) |
| MARK-02 | 验证模拟前命令时序 | MARK-01 | 命令在当步改变示例命中判定 | 通知只在下一First送达 | 2 | - | Done | Codex | [已按 ADR-0020 退场归档](../retired-0020.md) |
| MARK-03 | 严格重演12步 | MARK-02 | 游标和状态逐步一致 | 确认效果不重复 | 3 | - | Done | Codex | [已按 ADR-0020 退场归档](../retired-0020.md) |
| COOK-01 | 登记稳定资产标识 | - | 移动源图保持引用 | 重复标识拒绝 | 2 | - | Done | Codex | [资产烘焙与双端读者111项实测](../../tools/asset_baker/evidence.md) |
| COOK-02 | 计算增量缓存键 | COOK-01 | 工具和目标参数影响摘要 | 缺依赖不能复用旧结果 | 2 | - | Done | Codex | [资产烘焙与双端读者111项实测](../../tools/asset_baker/evidence.md) |
| COOK-03 | 构建依赖图 | COOK-02 | 叶节点修改只重做关联项 | 循环依赖打印路径 | 2 | - | Done | Codex | [资产烘焙与双端读者111项实测](../../tools/asset_baker/evidence.md) |
| COOK-04 | 烘焙图集与纹理 | COOK-03 | 按目标输出可验证格式 | 越界图块拒绝 | 2 | - | Done | Codex | [资产烘焙与双端读者111项实测](../../tools/asset_baker/evidence.md) |
| COOK-05 | 生成Prefab差量 | COOK-04 | 重套基础版本保持合法覆盖 | 已删字段给出冲突 | 2 | - | Done | Codex | [资产烘焙与双端读者111项实测](../../tools/asset_baker/evidence.md) |
| COOK-06 | 对照全量与增量 | COOK-05 | 同输入发布清单一致 | 中断后保留同代活动产物 | 2 | - | Done | Codex | [资产烘焙与双端读者111项实测](../../tools/asset_baker/evidence.md) |
| FX-01 | 编译发射器描述 | PLAY-05 | 固定种子可重放 | 非法生命周期拒绝 | 2 | - | Done | NovaLead-VFX | [二维粒子与拖尾双端实测](../../tests/vfx2d/evidence.md) |
| FX-02 | 分配粒子列 | FX-01 | 预算内稳定复用 | 超额显式计数 | 2 | - | Done | NovaLead-VFX | [二维粒子与拖尾双端实测](../../tests/vfx2d/evidence.md) |
| FX-03 | 实现CPU更新 | FX-02 | 相同输入得到相同粒子顺序 | 零步不重复生成 | 2 | - | Done | NovaLead-VFX | [二维粒子与拖尾双端实测](../../tests/vfx2d/evidence.md) |
| FX-04 | 输出画布粒子与拖尾 | FX-03 | 透明排序和裁剪与参考一致 | 换世界不留旧尾迹 | 2 | - | Done | NovaLead-VFX | [二维粒子与拖尾双端实测](../../tests/vfx2d/evidence.md) |
| FX-05 | 核对输出能力 | FX-04 | 低档可用CPU路径 | 缺计算能力不能请求GPU路径 | 2 | - | Done | NovaLead-VFX | [二维粒子与拖尾双端实测](../../tests/vfx2d/evidence.md) |
| DIAG-01 | 分离开发与发布档 | - | 正式构建移除调试入口 | 无指标返回不可测 | 2 | - | Done | NovaLead-Diag | [性能诊断与脱敏现场双端实测](../../tests/diagnostics/evidence.md) |
| DIAG-02 | 收集二维调试图元 | DIAG-01 | 按帧清理 | 预算满停止追加并记录 | 2 | - | Done | NovaLead-Diag | [性能诊断与脱敏现场双端实测](../../tests/diagnostics/evidence.md) |
| DIAG-03 | 关联CPU与GPU样本 | DIAG-02 | 延迟读回匹配提交帧 | 缺时间戳不填零 | 2 | - | Done | NovaLead-Diag | [性能诊断与脱敏现场双端实测](../../tests/diagnostics/evidence.md) |
| DIAG-04 | 统计内存压力 | DIAG-03 | 按域呈现回收前后值 | 失败回收不释放在途对象 | 2 | - | Done | NovaLead-Diag | [性能诊断与脱敏现场双端实测](../../tests/diagnostics/evidence.md) |
| DIAG-05 | 脱敏失败现场 | DIAG-04 | 输出首错和构建身份 | 敏感字段不落盘 | 2 | - | Done | NovaLead-Diag | [性能诊断与脱敏现场双端实测](../../tests/diagnostics/evidence.md) |
| DIAG-06 | 比较开启与关闭开销 | DIAG-05 | 同输入各档曲线可比 | 不稳定轮次保留 | 2 | - | Done | NovaLead-Diag | [性能诊断与脱敏现场双端实测](../../tests/diagnostics/evidence.md) |
| PKG-01 | 解析能力配置 | - | 逐目标列模块闭包 | 矛盾开关阻断导出 | 2 | - | Done | NovaLead-Pkg | [九平台导出与Ed25519发布实测](../../tests/export/evidence.md) |
| PKG-02 | 编排离线构建阶段 | PKG-01 | 分步保存输入和日志 | 中断不发布半包 | 2 | - | Done | NovaLead-Pkg | [九平台导出与Ed25519发布实测](../../tests/export/evidence.md) |
| PKG-03 | 生成依赖与许可清单 | PKG-02 | 可追踪到产物根 | 私有开发工具混入时报错 | 2 | - | Done | NovaLead-Pkg | [九平台导出与Ed25519发布实测](../../tests/export/evidence.md) |
| PKG-04 | 校验离线可重建性 | PKG-03 | 隔离目录构建来源一致 | 缺工具列恢复条件 | 2 | - | Done | NovaLead-Pkg | [九平台导出与Ed25519发布实测](../../tests/export/evidence.md) |
| PKG-05 | 让构建器传递实际游戏内容 | PKG-04,QA-01 | 默认 runtime-2d，烘焙图片、布局和规则，记录包摘要、入口与脚本档 | 旧模式和不支持的目标拒绝出包并保留上一目录 | 3 | - | Done | NovaLead-Pkg | 游戏交付[专项已退役](../../docs/adr/0022-showcase-regression.md)，缺完整工程证据 |
| EXPORT-01 | 生成Windows模板 | PKG-04 | 干净目录运行示例 | 缺依赖阻止打包 | 2 | - | Done | NovaLead-Pkg | [九平台导出与Ed25519发布实测](../../tests/export/evidence.md) |
| EXPORT-02 | 生成Web模板 | EXPORT-01 | 加载清单与脚本档一致 | 裁剪后不承诺动态能力 | 2 | - | Done | NovaLead-Pkg | [九平台导出与Ed25519发布实测](../../tests/export/evidence.md) |
| EXPORT-03 | 浏览器适配层分包验证 | EXPORT-02 | 首包闭包可独立冷启 | 子包损坏不覆盖运行包 | 2 | - | Done | Codex | [原小游戏分包项（已按 ADR-0020 退场归档）](../retired-0020.md) |
| EXPORT-04 | 核对macOS及iOS模板 | PKG-04 | 分列Metal和AOT能力 | 缺签名环境单列 | 3 | - | Blocked | NovaLead-Pkg | [离线模板校验与待macOS签名环境](../../tests/export/evidence.md) |
| EXPORT-05 | 核对Android模板 | PKG-04 | 逐架构核对依赖 | 混入错误架构拒绝 | 3 | - | Done | Codex+NovaLead | [Android双ABI壳与v3签名APK实测](../../tests/android/evidence.md) |
| EXPORT-06 | 核对鸿蒙模板 | PKG-04 | 宿主接口和本地加载独立取样 | 缺实际设备不推断 | 3 | - | Planned | - | [离线模板校验与待鸿蒙真机](../../tests/export/evidence.md) |
| EXPORT-07 | 核对抖音模板 | PKG-04 | 记录实际基础库和包边界 | 不得沿用微信结论 | 3 | - | Planned | - | [离线模板校验与待抖音真机](../../tests/export/evidence.md) |
| EXPORT-08 | 生成着色器预热表 | EXPORT-01,EXPORT-02,EXPORT-05 | 按目标筛选有效变体 | 未编译变体阻止装包 | 2 | - | Done | NovaLead-Pkg | [九平台导出与Ed25519发布实测](../../tests/export/evidence.md) |
| EXPORT-09 | Windows 正式游戏入口 | EXPORT-01,PKG-05 | 终端样例单列，发行目录由同一游戏实例接收脚本、中文界面与 Vulkan | 缺绑定或坏包不得进入内建计分，恢复原包后首击有效 | 3 | GPU | Done | NovaLead-Pkg | [ADR-0020 归档](../retired-0020.md) |
| EXPORT-10 | Web 正式游戏入口 | EXPORT-02,PKG-05 | 在浏览器用同源玩法、中文界面与 WebGL2 运行 | 仅 Node 冒烟或 Canvas2D 快照不计，坏包或上下文异常恢复后须能重开 | 3 | GPU | Done | NovaLead-Pkg | 同包交付[专项已退役](../../docs/adr/0022-showcase-regression.md)，缺正式 Web 入口证据 |
| REL-01 | 区分内容与程序更新 | EXPORT-08 | 按制品声明核实能力 | 未经支持的程序表示拒绝 | 2 | - | Done | NovaLead-Pkg | [九平台导出与Ed25519发布实测](../../tests/export/evidence.md) |
| REL-02 | 原子提交内容与版本 | REL-01 | 中断后仅恢复同代完整有效集合 | 错配候选或已吊销集合拒绝启用 | 3 | - | Done | NovaLead-Pkg | [九平台导出与Ed25519发布实测](../../tests/export/evidence.md) |
| REL-03 | 隔离平台扩展 | REL-02 | 回调匹配当前会话 | 重复结果不二次生效 | 2 | - | Done | NovaLead-Pkg | [九平台导出与Ed25519发布实测](../../tests/export/evidence.md) |
| REL-04 | 核对发布清单 | REL-03 | 设备和渠道证据逐目标列出 | 缺许可禁止标注已获准 | 2 | - | Blocked | NovaLead-Pkg | [发行批准0/10与渠道证据缺口](../../reports/m5/audit.md) |
| QA-01 | 串联命令行构建 | REL-03 | 固定工程可重复运行 | 步骤失败返回非零 | 2 | - | Done | NovaLead-QA | [QA CLI端到端回归实测](../../tests/authoring/evidence.md) |
| QA-02 | 验证语言热更和重开 | QA-01 | 归档输入和软件帧，真实帧由 PROBE-08 验收 | 坏规则后旧局可操作 | 2 | - | Done | NovaLead-QA | [软件离屏范围](../../tests/authoring/evidence.md) |
| QA-03 | 导出可重放失败报告 | QA-02 | 报告可定位模块与步骤 | 无头模式不伪造像素 | 2 | - | Done | NovaLead-QA | [QA CLI端到端回归实测](../../tests/authoring/evidence.md) |
| BENCH-01 | 固定四档负载 | - | 种子覆盖率分辨率一致 | 负载不等不得作比 | 2 | - | Done | Codex | [基准已退役](../006-m5/plan.md)，性能缺证 |
| BENCH-02 | 对照单体批量及原生路径 | BENCH-01 | 记录调用数和上传量 | 漏绘不能记作优化 | 2 | - | Done | Codex | [基准已退役](../006-m5/plan.md)，性能缺证 |
| BENCH-03 | 复现TS外部对照 | BENCH-02 | 同一场景同一指标采样 | 能力差异只比公共部分 | 3 | - | Done | Codex | [基准已退役](../006-m5/plan.md)，性能缺证 |
| BENCH-04 | 归档帧间隔分布 | BENCH-03 | 分列实际呈现、帧回调与逐帧 CPU，归档四档尾帧 | 帧回调间隔不得代替呈现，保留超限和缺测 | 2 | - | Done | Codex | [基准已退役](../006-m5/plan.md)，性能缺证 |
| FINAL-01 | 复查冷启和驻留 | - | 按构建脚本档分别算差值 | 超预算样本保留 | 2 | 微信主机 | Planned | - | [仅浏览器采样，待真机复核](../../tests/final-device/evidence.md) |
| FINAL-02 | 重玩正式工程与换包 | FINAL-01,EXPORT-03,CROSS-04 | 移动浏览器冷启和换包，实测完整峰值与下载字节 | 坏包或加载失败时保留同代有效活动包 | 3 | 主测机 | Planned | - | [仅浏览器采样，待真机复核](../../tests/final-device/evidence.md) |
| FINAL-03 | 复测长稳温升 | FINAL-02 | 同负载对照真实呈现 | 无法采集项标明环境 | 3 | 微信主机 | Planned | - | [仅浏览器采样，待真机复核](../../tests/final-device/evidence.md) |
