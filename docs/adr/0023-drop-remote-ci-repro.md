# ADR-0023 纯核心仓库的本地工程门禁范围

状态：Accepted

决定依据：2026-12-17，项目负责人明确决定在 [ADR-0020](0020-core-scope.md) 确立的纯核心引擎范围内，取消强制 Git 版本基线、异机无缓存离线重建和远端 GitLab CI Runner 要求。本仓库对同一批本地输入、构建和验证证据负责。缺少外部基础设施无需再登记为引擎交付阻塞，也不能据此声称完成跨机器验证。

## 退役与迁移

- 退役 IF 阶段、`TASK-009-06`、`FR-009-06`、`TEST-009-06`、`DIST-01`、`DIST-02`、`DIST-03`、`DIST-04` 和 `TD-007`。删除原依赖边，其余任务保留编号。
- 移除 `ci/gitlab.yml`、`ci/job_inventory.py`、`ci/test_job_inventory.py` 和 `docs/engineering/REPRODUCIBLE_BUILD.md`。本地清单从验证器、套件、构建档与门禁定义计算。保留源文件 SHA-256、批次身份和制品摘要，禁止跨批拼接。
- [隔离干净构建](../../ci/verify_clean_build.py)继续核对源树漂移。[CTest](../../ci/check_ctest.py)检查发现与执行结果，[性能门禁](../../ci/perf_regression_gate.py)仍要求两套实测共 14 项。C25-01 承接本地原子导出和[发布中断恢复](../../scripts/test_publish_recovery.py)，保留全部八个用例。
- [同版本终审](../../tests/final-review/verify.py)保留当前工程批次的完整回读。仓外历史对照逐项记录实际核验状态，仅供追溯。桌面与物理移动浏览器冷启和长稳、独立作者盲测、独立发布审批仍按[产品验收](../engineering/PRODUCTION_VALIDATION.md)判定。

## 复测与重审

运行[测试指南](../engineering/TESTING.md)中的本地检查与[终审清单和回读](../../tests/final-review/evidence.md)。清点入口不计作工程实跑，缺少产品证据时发布模式必须拒绝放行。未来如需承担跨机器交付或托管执行责任，由负责人另行决定环境、输入、验收分母和迁移方式。
