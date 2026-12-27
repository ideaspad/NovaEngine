# SPEC-010 复核与迁移对照

[产品决定与取舍](../../docs/rfc/0020-engine-library.md) · [开发交接](plan.md) · [行为场景](spec.md)

以下是基线 `92fec07` 的阅读起点。代码与路径只帮助找到生产者和消费者。接手时重新确认实际版本与调用关系。允许成套破坏式替换，保留原始测试及负例。

| 范围与旧入口 | 可保留的能力 | 需改变的契约与退出条件 |
| --- | --- | --- |
| 01–05、22 [Kernel](../../engine/kernel/core/kernel.cpp)、[RuntimeApp](../../engine/runtime_2d/runtime_app.cpp)、[旧模拟循环](../../engine/runtime_2d/runtime_app_sim.cpp) | 基础值、生命周期清理、任务、平台泵、代次检查 | 分开平台 Host、应用入口与技术 Runtime。移除生产路径强制固定步、状态哈希和业务字段的前提。用外部 C++ 消费者和帧失败向量验证局部脱钩。最终删除须等 TASK-010-13 四端证据与 LBAUDIT-02 复核 |
| 06 [World](../../engine/scene/world/world.cpp)、[层级](../../engine/scene/hierarchy/hierarchy.cpp)、[Prefab](../../engine/scene/prefab/prefab.cpp) | 句柄、层级校验、实例化和结构提交 | 明确空间父子与销毁归属。以双 World、可重复实例化和同帧直提复验。旧模拟夹具可自选回放 |
| 07–11、15–16、18 [渲染集成](../../docs/architecture/RUNTIME_INTEGRATION.md) | 已有图形后端、画序、UI、字体、表现及设备恢复 | 仅改接帧、资源和来源记录。验证冻结世界、同姿态多次绘制和旧设备回调，保持表现范围 |
| 12–14、25 [登记](../../tools/asset_baker/nova_baker/registry.py)、[桥接](../../tools/project_builder/nova_builder/baker_bridge.py)、[流水线](../../tools/project_builder/nova_builder/pipeline.py) | 离线导入、烘焙、分包、输入与语言资源 | 默认和显式资源路径都须贯通身份。验证单改 GUID、移动后原址复用、依赖变化及冷缓存。检查输出目录内容，不能只检查生成命令 |
| 12、22 [资源管理](../../engine/asset/asset_manager.hpp)、[项目纹理](../../engine/runtime_2d/runtime_project_textures.cpp) | 已有票据、缓存、设备对象与资源预算 | 分离目录、载荷、GPU 绑定，按应用帧发布。预检活动读者后换代，真机注入失败并重绘 |
| 19–21 [反射](../../engine/reflection/registry/type_info.hpp)、[生成器](../../tools/binding_generator/generate.py)、[旧脚本桥](../../engine/runtime_2d/script_bridge_das.cpp) | 稳定字段、生成和批量接口的验证经验 | 替换默认 daScript、Nano 与固定业务 ABI。新语言适配器及独立 SDK 先与旧默认依赖脱钩，原专用生产入口按 LBAUDIT-02 条件退出。保留原对照输入与平台失败记录 |
| 23–25 [监听](../../tools/project_builder/nova_builder/dev_watch.py)、[QA 会话](../../tools/qa_cli/qa_core/session.py)、[Probe](../../engine/ai_probe/ai_probe.cpp) | 诊断、查询、开发档隔离 | 补真实实例协议、帧回执、来源和实际版本。文件变化、离线记录、重启新局均不能证明原局生效 |
| 22、25–26 [SDK 打包](../../tools/project_builder/nova_builder/sdk_pack.py)、[Web 宿主](../../templates/web/runtime2d_main.cpp.tmpl)、[测试](../../docs/engineering/TESTING.md) | 平台模板、检查和预算 | 独立交付公开头、二进制、绑定和依赖说明。按实际安装、执行、呈现、恢复和 Shipping 检查重新举证 |

## 旧规则怎样读

- [SPEC-001](../001-m0/spec.md)、[SPEC-002](../002-m1/spec.md) 的旧语言和固定模拟路径保留为历史对照。项目可继续执行自己的轨迹用例。新核心只要求应用帧、任务、输入、提交和资源安全，不强制项目提供可序列化业务状态。
- [SPEC-003](../003-m2/spec.md)、[SPEC-004](../004-m3/spec.md)、[SPEC-005](../005-m4/spec.md)、[SPEC-006](../006-m5/spec.md) 的后端、资源、性能与真实设备验证按适用项保留。旧的游戏回放比对和统一脚本热更以项目能力为前提。开发会话单步改按应用帧。
- [SPEC-009](../009-industrial/spec.md) 与 [CORE 记录](../core-work.md) 继续追踪原结果。业务事务与技术操作分开判读。新架构不能继承原完成率。原图形、内容、失败恢复与安全预算不得因重写而默认降级。

## 退出旧入口前逐项核对

| 调用方 | 由谁交回替代路径 | 14 的独立复核 |
| --- | --- | --- |
| Kernel、Runtime2D、旧模拟循环与脚本桥 | 01–03 给出独立库和帧，05–06 交付实例与 SDK | 查根构建图、链接和实际启动路径，确认新库不继承固定模拟、必选 VM 或调试通道 |
| Builder、默认模板和平台壳 | 09 交仓外构建，13 交每端正式安装物 | 从空缓存重建，核对默认入口、导出文件、执行后端和已移除符号。旧模板有主时先交接，不能改占 |
| Probe、离线工具与运行时桥 | 11–12 交原实例的真实回执、截图与来源 | 开发包可连作为阳性对照，发行包检查清单、链接、导出和运行时均已隔离 |
| 旧测试、构建验证器和终审计划 | 各包维护原输入与替代断言，14 汇总迁移表，集成者串行改共享入口 | 逐项说明保留、改接或退役理由及替代用例，不能因消费者变更删掉失败样本 |

新增 `verify.py` 或 `verify_名称.py` 前核对[终审发现与分类](../../tests/final-review/verify.py)及[测试指南](../../docs/engineering/TESTING.md)。需加入清单的文件由集成者同步登记发现、套件和反例，避免到 14 才处理未分类的验证器。新增共享写集先核对实际预约和范围，未取得写权时交回待合并内容。退役后重新举证，不得在清单中静默跳过失效用例。

## 需要实测后再决定

具体元数据载体与生成器、GUID 表示和身份记录分片、静态注册机制、跨语言传输表示、受限平台托管路线、分包粒度及测量上限，均需在相应 TEST 的真实消费者上验证。对每项保留最小样本和至少一个失败条件。超出 [ADR-0033](../../docs/adr/0033-engine-library.md) 的职责、平台或公共兼容承诺时，先补影响、替代与复测方案。
