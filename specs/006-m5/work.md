# M5 二维交付与终审

[工作包](tasks.md) · [二维审计](../../reports/m5/audit.md)

> 下表保留原批次的调度状态。标注重验的行仍需当前工程的实测记录，历史 Done 仅供追溯。当前 Web 方案按[迁移规划](../retired-0020.md)解释范围及前置关系。旧平台与动画条目仅留档。

| 子项 | 交付 | 前置 | 正常 | 反例 | 量级 | 资源 | 状态 | 负责人 | 证据 |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| GAME-01 | 独立制作并启动 | - | 独立作者从空目录换图、改布局和两组规则，核对入口、包摘要、首帧及得分 | 空文件、坏包或不兼容规则拒载，恢复后可玩 | 2 | - | Done | Codex | 独立工程[专项已退役](../../docs/adr/0022-showcase-regression.md)，缺工程证据。独立作者另验 PILOT-01 |
| GAME-02 | 同一局完成输入与呈现 | GAME-01,EXPORT-09,EXPORT-10,CHECK-01 | 按目标在同一局核对脚本分支、中文命中、特效、玩法状态、DOM 和 GPU 帧 | 无驱动不得靠内建计分通过，坏绑定回滚后首击一次，重开无残留 | 3 | GPU | Done | Codex | 同局交付[专项已退役](../../docs/adr/0022-showcase-regression.md)，缺跨模块证据 |
| CHECK-01 | 正式合批器硬件回读 | BATCH-05 | Vulkan 和 WebGL2 走 SubmitToDevice，双纹理索引混排、透明裁剪和重建前后像素一致 | 手工编码替代、错绑、索引展开或旧设备帧均不得通过 | 3 | GPU | Done | Codex | [Batcher2D双硬件索引合批回读实测](../../tests/check01_batcher_gpu/evidence.md) |
| CHECK-02 | 并发资产完成和回收 | ASSET-05,STAT-02 | 满队列并发完成，记录暂存峰值和 4096 项可回收时的扫描次数及持锁时间 | 取消、失败重试不漏计，租约和在途项不误收 | 3 | - | Done | Codex | [Asset并发0超调与4096驱逐实测](../../tests/check02_asset_evict/evidence.md) |
| CHECK-03 | 双包驻留与回滚 | BUNDLE-03,CHECK-02 | 旧租约跨提交，核对新旧包、临时区同一时点峰值和释放 | 末项失败或预算耗尽后原局仍可操作，释放后重试 | 2 | - | Done | Codex | [双包同瞬时峰值与回滚实测](../../tests/check03_bundle_peak/evidence.md) |
| CHECK-04 | 真实玩法调度与排空 | JOB-08,EXPORT-09 | 原生同轨迹对照 0、1、多个工作线程，核对逐步摘要、帧耗和退出回收 | 慢任务及取消后迟到结果不重发副作用，未调用调度器的样例单列 | 3 | - | Done | Codex | [真实玩法多线程调度与取消排空实测](../../tests/check04_job_gameplay/evidence.md) |
| REG-01 | 复跑二维矩阵 | GAME-02,CHECK-03,CHECK-04 | 锁定输入干净重建，执行登记矩阵，核对双端发现清单、JUnit 和真实启动 | 缺项、跳过、旧构建、仅扫描清单或预检不得算通过 | 3 | - | Planned | - | - |
| REG-02 | 复核构建预算 | REG-01,FINAL-03,DEVICE-04,DEVICE-05,PROBE-08,BENCH-04 | 核对同版设备样本、实际呈现、同局截图、逐次冷启与长稳 | 缺测、超限和不同制品分别留证 | 3 | - | Planned | - | - |
| AUD-01 | 评估当前交付 | REG-02,BLIND-03,REL-04 | 逐目标复核功能、预算、盲测分母和渠道记录 | 任一必要项缺证或未达标，保留未放行及恢复条件 | 2 | - | Blocked | NovaLead | [二维交付审计](../../reports/m5/audit.md) |
