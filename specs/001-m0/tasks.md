# SPEC-001 工作包

[按执行阶段查看 M0 实施任务](work.md) · [功能与章节](../coverage.md) · [跨阶段归属](../../docs/TASKS.md)

[场景与交付预期](spec.md) · [集成计划](plan.md) · [登记规则](../../docs/engineering/COLLABORATION.md)

2026-12-14 用户指示开始开发。Codex 负责本批集成和构建基线。父仓库 tools/master 基线 `339b0396f23a4b65b6634369a35c7524168d9f9b`，GameEngine 原有 110 个未跟踪文件，无跟踪差异。集成写入限阶段表、契约及公共入口、交接和变更记录。首批用本机 MinGW 和 Emscripten，构建和证据独占 `C:/AA/.temp/NovaEngine/TASK-001-00/` 下的独立运行目录，无设备占用。其余写集待认领。

2026-12-14 Codex 在同一父仓库基线补充 C++ 编码规范。接手时本子树有 119 个未跟踪文件，无跟踪差异。集成写入限本表、`docs/engineering/CPP_STYLE.md`、工程约定、完成标准、README、AGENTS、文档索引、交接和变更记录。只读对照 TASK-001-00，示例独立编译，不占用探针目录或设备。

2026-12-14 用户允许同步调整代码。Codex 在上述基线（120 个未跟踪文件）重新接手 TASK-001-00 的 `shell.cpp` 和 `evidence.md`，同步根目录两份 Clang 配置、编码规范、测试指南、本表、交接和变更记录。保持 v1 导出、输入、锁和编译选项，独立目录 `20261214-style-larjsr/` 存放新批次与工具，旧记录保留。

2026-12-14 用户要求全面禁用 STL。Codex 以同一父仓库基线及现有 123 个未跟踪文件接手 TASK-001-00，写入限空壳源码、CMake、驱动、回归与证据、工程与模块规格中受影响的 C++ 约定、RFC/ADR、检查脚本及测试、协作入口、本表、交接和变更记录。依赖原 v1 输入和锁，构建独占 `20261214-nostl-nheryk/`。保留同期实施计划及其他文档调整。

2026-12-14 Codex 按用户关于 Godot 基础库和 STL 的决定，在同一父仓库基线、125 个原有未跟踪文件上登记独立验证 TASK-001-09。写入限 probes/foundation/、检查脚本与回归、相关规格、决策、工程入口、索引及交接。独立读取上游，沿用已有 RmlUi 版本，不修改 TASK-001-00 复核目录、锁或证据，不占用设备。

2026-12-14 Codex 负责本次计划集成。父仓库仍为上述基线，接手时 140 个未跟踪文件，无跟踪差异。调整 specs/ 下实施安排、索引、阶段计划、规格与任务分工，同步任务入口、术语、RFC/ADR、交接和变更记录。依赖现有产品目标、模块契约及实验判据。仅登记文档写入，不占用设备，不改变实验状态、负责人或原始证据。

2026-12-14 Codex 按用户要求集成实施级任务分解和技术审查。父仓库 tools/master 仍为上述基线，154 个已有未跟踪文件，无跟踪差异。写入范围为 specs/ 下任务分解、候选写入范围与索引，docs/ 下模块实施补充、审查、协作、验证、交接及索引，scripts/ 下任务看板、检查与测试，README 和 CHANGELOG。依赖原 58 个工作包与验收定义。只读现有探针，输出看板至独立临时目录，不占用设备，不代签复核。

> 下表是原始登记，供旧看板复现。当前 Web 方案按[迁移规划](../retired-0020.md)解释范围及前置关系。旧平台与动画条目仅留档。

| 任务 | 需求项 | 依赖 | 角色 | 写入范围 | 状态 | 负责人 | 证据 |
| --- | --- | --- | --- | --- | --- | --- | --- |
| TASK-001-00 | FR-001-00 | - | 构建基线 | probes/common/ | Done | Codex | [本机双端重建与独立复核](../../probes/common/evidence.md) |
| TASK-001-01 | FR-001-01 | TASK-001-00 | 脚本 | probes/script/ | Done | NovaLead-Script | [daScript 双端解释与 Nano 对照](../../probes/script/evidence.md) |
| TASK-001-02 | FR-001-02 | TASK-001-00 | 界面 | probes/ui/ | Done | NovaLead-UI | [RmlUi 无 FreeType 双端探针](../../probes/ui/evidence.md) |
| TASK-001-03 | FR-001-03 | - | 平台 | probes/wx/ | Blocked | NovaLead-Platform | [原真机探测清单与宿主核查（已按 ADR-0020 退场归档）](../retired-0020.md) |
| TASK-001-04 | FR-001-04 | - | 图形 | probes/shader/ | Done | Codex | [Slang/Vulkan/WebGL2 全链实测与独立复核](../../probes/shader/evidence.md) |
| TASK-001-05 | FR-001-05 | TASK-001-01,TASK-001-02,TASK-001-04,TASK-001-08 | 集成 | probes/combined/ | Done | Codex | [Chrome158 WebGL2十档合并壳实测（C41 800KB Brotli）](../../probes/combined/evidence.md) |
| TASK-001-06 | FR-001-06 | TASK-001-05 | 玩法验证 | probes/new-game/ | Done | Codex | [Chrome158 WebGL2同壳无刷新A到B到A换包实测](../../probes/new-game/evidence.md) |
| TASK-001-07 | FR-001-07 | TASK-001-05 | 性能 | probes/cost/ | Blocked | Codex | [Chrome 冷启超限，宿主驻留待验](../../probes/cost/evidence.md) |
| TASK-001-08 | FR-001-08 | TASK-001-01 | 脚本对照 | probes/restore/ | Done | NovaLead-Restore | [序列化Program与零前端独立恢复端实测](../../probes/restore/evidence.md) |
| TASK-001-09 | FR-001-09 | - | 基础库与依赖边界 | probes/foundation/ | Done | Codex | [容量、队列、私有桥与独立复核](../../probes/foundation/evidence.md) |
