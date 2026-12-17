# 二维产品验收记录

2026-12-15 · TASK-006-04 / AUD-01 · **未放行**。本表反映 [ADR-0015](../../docs/adr/0015-offline-2d.md) 与 [ADR-0016](../../docs/adr/0016-drop-save.md) 范围调整后的现行离线二维复测入口（存档系统与原 `GAME-03` 已移出，保留空位且不折算为完成）。产品结论不能从工作包 Done 数推导。验收顺序见[任务表](../../specs/006-m5/work.md)。

| 目标 | 当前证据 | 阻塞与复测条件 |
| --- | --- | --- |
| M1 共享类型与内核 | [实体桥](../../tests/entity_handle_compat/evidence.md)分离反射传输类型，C ABI 保持，Scene 允许首槽。固定步按阶段排序 | 改用新 C++ 类型并重编消费者。统一布局仍在[提案](../../docs/rfc/0005-entity-handle-unification.md)阶段 |
| GAME-01 正常与坏包启动 | [Windows 导出](../../tests/export/evidence.md)历史上支持终端游戏。两项目规则分别加 10 和 17 分，16 步得 40 和 68 分，异常输入拒绝。Web 静态档用 WASM 运行玩法，Canvas2D 绘制快照 | 仅覆盖静态计分子集。按 PKG-05、EXPORT-09、10 接通正式入口，独立作者从新目录复现并留存摘要 |
| GAME-02 输入到画面 | [脚本与界面](../../tests/e2e_script_ui/evidence.md)、[二维后端](../../tests/rhi/evidence.md)、[字体](../../tests/ui/evidence.md)分别有专项 | 在同一发行进程验证 daScript、中文 RmlUi、实际呈现和热更新。保留坏绑定恢复后的一次点击 |
| CHECK-01 至 04 | [合批命令](../../engine/rendering/renderer_2d/evidence.md)、[资产挂载](../../engine/asset/evidence.md)及[内存](../../tests/memory_domains/evidence.md)各有专项 | 正式合批器双后端回读、并发预算和全量回收、双包同刻峰值、正式玩法调度与排空均待组合复测 |
| BENCH、DEVICE-04 | 原 CPU 与图形负载已退役。历史采样使用浏览器动画回调时间戳 | 按设备记录实际呈现、逐帧 CPU、积压、温升与长稳。没有呈现时间戳时只报告回调间隔 |
| DEVICE-05 | [浏览器适配层](../../shells/minigame_wx/evidence.md)已有触控和旋转记录 | 微信客户端按设备和制品摘要复核冷启、中文命中、前后台和首个有效输入，真机缺席保持未测 |
| PROBE-08 | [QA 工具](../../tests/authoring/evidence.md)可区分软件帧和无像素，显式 GPU 请求尚无实帧 | 以同局输入序号、tick、布局、设备代次和实际提交帧追溯回读图，再复核盲测 |
| COST、FINAL、REG | [成本](../../probes/cost/evidence.md)的 C11 和 C41 进程冷启动分别 19/20 和 16/20 达线。[恢复壳](../../tests/c41_swap/evidence.md)已在桌面验证换包。完整预算仍缺证 | 微信同制品真实驻留、逐次冷启、峰值、实际呈现和长稳。独立复跑[当前二维矩阵](../../tests/final-review/evidence.md)，保留失败、超时与未测 |
| 工具与发布 | [自动化工具](../../tests/authoring/evidence.md)和[盲测](../../tests/blind/evidence.md)有局部结果 | 真实 GPU 帧与状态互证，真实作者盲测。渠道提交与批准独立留证 |

按[风险清单](../../docs/engineering/TECH_DEBT.md)追踪复测责任。绘制、资产或脚本的专项证据不能替代上表所列正式应用集成；真机设备、独立盲测与渠道批准缺口仍未放行。
