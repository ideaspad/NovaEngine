# PLRISK-05 逐游戏核对目标和候选渠道

[工作包](../../../../specs/012-game/work.md) · [逐端要求](../../../../specs/012-game/contracts/targets.md) · [历史候选](../../../../specs/011-refactor/evidence/TASK-011-13.md) · [发行审核](../../../../docs/operations/DEPLOYMENT.md)

[登记表](scope.json)按《星潮》《星港》各展开 10 行。Windows 分本机手递、Microsoft Store 与自行分发。Android 分 GLES3、Vulkan，苹果原生分 iPhone、iPad。独立站点分桌面、Android Chrome、iOS Safari，同一作同档三端共用整站 A 和业务 B。原生与移动浏览器的证据分别记录。

## 从仓库根查看

需要 Python 3.11+。命令离线运行，不接触设备。核表只读，测试在临时目录写副本。

~~~powershell
python -I -B -S -X utf8 tests/play/risks/scope/check.py
python -I -B -S -X utf8 tests/play/risks/scope/check.py --json
python -I -B -S -X utf8 tests/play/risks/scope/test_scope.py -v
~~~

**退出 0 仅表示核表通过。** 1 表示资料无效或引用失效，2 表示命令用法有误。JSON 逐行列出依据文件与当前行号，始终保留 `release=false`。引用通过仓内唯一文句定位，原文变更后需复核。

- `scope` 只描述现有实测的覆盖范围。`local_games` 是 Windows 本机双游戏，`probe_only` 是通用样例，`preparation_only` 仅有准备材料。各渠道共用的实测不能证明该渠道已交付。
- `failure` 保留实测失败，`deviceGap` 记环境缺件，`missing` 记渠道证据缺口。`null` 表示无已核依据。没有失败记录不表示通过，缺设备也不表示证实不可行。后者需独立的 `infeasibilityProof`。
- 2026-12-30 是历史公开条件核查日。实际地区、团队、提交人、约定复核日、现行条款、许可和用户取得路径均未定。本机手递、调试送件、回环站点或交接包均不能代替玩家实际取得。缺许可时保持下发关闭，保留随包版。仅能使用已获准的客户端升级途径，独立更新仍记缺口。

## 提交待核资料

复制登记表到仓外，仅向 `pending` 数组追加记录。下面是格式示例。用脱敏的材料索引或摘要作 `source`，不得填写凭据、私件或设备标识。

~~~json
{"game":"Starport","target":"win","channel":"direct","field":"technical","value":"示例复验材料","source":"测试索引","recordedOn":"2027-01-01"}
~~~

~~~powershell
python -I -B -S -X utf8 tests/play/risks/scope/check.py --register E:/review/candidate.json --json
~~~

从 `--json` 输出抄取同一行的 `game`、`target`、`channel`。每条 `field` 选 `unresolved` 中的一项，或 `technical`、`device`。`recordedOn` 是记录日，只有 `field=reviewDate` 的 `value` 才是拟议复核日，均用 YYYY-MM-DD。程序只将补件列入对应行待核，不打开所填来源或改写原结论。

平台负责人复核同版制品、设备运行和恢复。发行负责人逐游戏、地区与渠道复查适用规则、许可内容、签名与回退、实际收件及提交结果，提交当日再查。补证后由独立人员重评。约定复核日仍缺硬条件时暂停依赖该承诺的新投入，交产品负责人裁决。此表不改变 RFPORT-05、PLPORT 或发布门禁。
