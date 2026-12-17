# 术语与编号

| 术语 | 在本项目中的含义 | 容易混淆的边界 |
| --- | --- | --- |
| 研发 Agent / AI Probe | 任务协作者 / 本地 QA 接口 | 研发权限和本地测试能力分别定义 |
| 壳 / Bundle | 宿主、可执行依赖和胶水 / 玩法与资产清单及其闭包 | 换胶水会改变同壳试验身份 |
| source / static / serialized | 运行期编译源码 / 解析预链接程序 / 恢复已生成程序 | 第三条路径的独立恢复能力待测 |
| Nano | Standalone AOT 静态试验档 | 需拒绝未知程序，拒载后再操作 A |
| World / WorldKey | 独立模拟域 / 带代次的完整世界身份 | 实体局部编号只在所属世界有效 |
| tick / frame | 一次权威固定步 / 一次宿主帧 | 零步帧仍可处理 UI |
| PAL / RHI | 平台抽象接口 / 渲染硬件接口 | 宿主事件与 GPU 提交有不同生存期 |
| Headless / Null | 无窗口运行模式 / 无真实绘制的 RHI 后端 | 纯模拟壳、布局壳、Null 命令测试分别取证 |
| L1 / L2 / L3 | 方法变更 / 可兼容字段演进 / 更复杂迁移 | 见 [脚本 §6](scripting.md)，E08 保留本局状态，E09 可重建世界 |
| Unavailable / Unsupported | 指标缺测 / 能力不支持 | 均不能填成测得的零 |
| MB / MiB | 1,000,000 / 1,048,576 字节 | 预算主表使用字节 |

总纲选型见[架构](architecture.md)。D1、D2、D5 为技术评审建议，D4 与里程碑见[实施安排](../specs/implementation.md)。P0-1 至 P0-4 为风险探针，E01–E05、E07–E09 为架构实验。PRD、SPEC、FR、TEST、TASK 的关联见 [规格索引](../specs/README.md)。
