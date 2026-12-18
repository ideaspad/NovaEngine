# SPEC-009 依据与反例

## 当前实施选择

按[全部 25 领域的行为对照](../../docs/engineering/PRODUCTION_READINESS.md)核对工程行为。外部资料用来确定复核问题。Nova 的数据结构、执行次序、成本和适用范围以各模块“实施决定”及本地测量为准。

| 核心问题 | 对照与取舍 | 交给实施者的判定方法 |
| --- | --- | --- |
| 工作线程能否直接更新世界 | [Unity 作业依赖](https://docs.unity3d.com/6000.0/Documentation/Manual/job-system-job-dependencies.html)与 [Godot 活跃场景树的线程约束](https://docs.godotengine.org/en/stable/tutorials/performance/thread_safe_apis.html)说明依赖与可写对象需要分别限定。C03、C06 采用只读输入、分片私有结果和所有者顺序归并 | 同一组输入改变分片和完成顺序。核对内联与工作线程的输出、事实次序和旧票据失效。禁止把回调完成顺序当成提交顺序 |
| 完成加载能否直接发布 | [Godot 后台加载](https://docs.godotengine.org/en/stable/tutorials/io/background_loading.html)区分请求、查询和可能阻塞的领取。C12、C13、C15 继续区分加载完成、设备可用和消费者切换 | 延迟最后一个上传或让最后一个消费者拒收。检查旧资源和旧布局仍能交互，候选可回收，下一次重试不会读取旧代结果 |
| 图编译能否代表真实提交 | [Unreal RDG](https://dev.epicgames.com/documentation/en-us/unreal-engine/render-dependency-graph-in-unreal-engine)以图表达工作并编译执行。C07、C09、C10、C22-04 在现有后端复用同一份编译计划，保留透明顺序。当前不引入多队列、异步计算或并行录制 | 对照编译后的读写顺序、实际命令和可见像素。图合法但正式入口绕过计划，或分段失败后展示残帧，均退回 |
| 独立验证通过能否证明核心完整 | [正式消费者表](../../docs/architecture/RUNTIME_INTEGRATION.md)把模块结果与装配结果分列。C22-05 只计入实际启用并消费的模块，C26-02 另核同版输入、反例和成本 | 关闭一个必要模块或替换一份制品，确认组合验收会拒收，同时能追到原专项记录。无需重建退役工程 |

## 历史输入的使用范围

[审计原始条件](../../docs/engineering/AUDIT_20261216.md)记录相同运行时的原有测试和追加断言。根测试关闭四类组件时可复核核心，不能验证正式游戏的切关、画面和恢复。保留根档，C26-02 另核同版启用模块与实测证据，真实游戏按 GAME-01、GAME-02 验收。

[原独立游戏验证已退役](../../docs/adr/0022-showcase-regression.md)。相同内建规则可能让两端得到相同的错误分数，因此 WIRE-01 仍需两个自定规则不同的工程，PILOT-01 另需独立作者和不同玩法。

[成本探针](../../probes/cost/evidence.md)适合定位增量。正式包要重新量绝对值。未确定的主测机和正式预算仍由产品负责人确认。按 [ADR-0030](../../docs/adr/0030-pre-release-iteration.md)，首次发布或作出外部承诺前再决定兼容范围和期限。见[工程决定范围](../../docs/rfc/0008-production.md)。
