# C26 独立复核材料

按 [RFC-0019](../../docs/rfc/0019-runtime-transactions.md) 对同一冻结批次做两步核对。第一次运行仍由原终审创建只读工程归档。后续独立复核者另存 Web 材料，聚合器在新目录中归档和复算。原工程结果和制品不做原地修改。本接口不验证责任人身份、外部测量真实性或产品批准，不能替代人工签收、正式签名和 N04 四平台验收。工程结果与复核材料必须分别保留。

附加专项按冻结的脚本路径选择适配器。VFX 两轮确定性输出必须一致。P23 的六项必须全部执行。P24 默认只计单元契约结果，GPU 记录另验。缺跑、失败、漏报或回读不符均拒绝。旧批次缺少专项身份时需要重新执行相应专项。

## 使用

在 [终审指引](../../ci/README.md) 的完整工程命令中按需追加以下选项。脚本别名可改，路径须与冻结清单一致。需要相应的工具链及专项运行条件。

~~~text
--extra-suite p23=tests/presentation/integration/verify.py
--extra-suite p24=tests/presentation/P24/verify.py
--extra-suite vfx_stress=tests/vfx_stress/verify.py
--extra-suite hot_reload=tests/stress_hot_reload/verify.py
--extra-suite multiworld=tests/stress_multiworld/verify.py
~~~

以下 PowerShell 命令中，$batch 指向完整 release 或 all 的工程归档。$web 指向从外部交付链独立取得的同一冻结 Web 制品文件，$packet 是复核材料目录，$detached 是尚不存在的仓外新目录。两次均须提供原制品。

~~~powershell
python -B tests/final-review/verify.py --verify-archive "$batch" --web-artifact "$web" --review-evidence "$packet" --review-output "$detached"
python -B tests/final-review/verify.py --verify-archive "$batch" --web-artifact "$web" --review-archive "$detached"
~~~

## 材料格式

所有 JSON 使用 UTF-8，无重复字段。每个文件都带相同的四个顶层标识。

| 字段 | 来源 |
| --- | --- |
| revision | 工程归档的冻结清单摘要，非 Git 短号 |
| batch_id | 原终审批次编号 |
| budget_audit_sha256 | 原 budget_audit.json 文件的 SHA-256 小写十六进制 |
| artifact_sha256 | 原 Web 制品完整字节的 SHA-256 小写十六进制 |

1. 每项观察独立保存为一个 JSON 文件。除标识外含 host、metric、samples。取 budget_audit.json 的 ledger.gates 与 ledger.hardware 中全部 17 对键值。七个通用控制项 host 固定为 null，十项设备检查沿用两类浏览器原名。samples 是实测字段名到非空有限数值序列的映射，单位写进字段名。保留零值、负差值和全部原始样本，不能用通过标志替代。按每个文件的实际字节取 SHA-256 小写十六进制，以该摘要加 .json 命名。
2. receipt.json 除标识外包含 schema 固定值 nova-web-review/1、producer、reviewer 和 sources。前两位责任人名称须非空且不同，sources 为上一步的 17 个内容摘要，不带文件扩展名。
3. 程序重新读取工程归档和外部制品，核实字段、覆盖、摘要及批次，再把材料复制到独立目录。回读会逐文件重算 review.json 的统计。验证还需保留 $batch、$web 与 $detached 这三份输入。身份字段仅供追溯，外部交付链的真实来源、指标阈值、观察与原始日志是否一致仍需独立人员复核。

退出 0 仅说明归档和材料一致。缺项或证据矛盾拒收。收集和回读都保持 product_release_gate=blocked，且不允许叠加 release 放行模式。
