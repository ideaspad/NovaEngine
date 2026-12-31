# RFPORT-03-TRANSFER · 核对交接目录

在 [RFPORT-03 的准备与真机步骤](README.md) 之间，用 [transfer.py](transfer.py) 核对本次待传或已回读的 `Candidates` 目录。脚本只读本地文件，要求 Python 3.11 以上。无需 .NET、签名凭据或设备连接。

## 交接顺序

1. 从制品负责人独立取得本批 `expected.json` 的完整小写 SHA-256。保留计划原件及交接记录。若已有独立固定摘要的 `result.json`，可在先核实其摘要后读取 `planPin`。不能用待查目录自行计算的摘要替代交接值。
2. 在复制前检查来源。复制结束并停止写入后，再检查整个回读副本。每次明确提供 `Candidates` 本身的路径、同一份计划及同一个摘要。让核对报告留在候选目录外。
3. 两次都成功且 `packages` 相同，才继续该批已经获准的后续步骤。若失败，保留原错误和对应材料，重新取完整副本并复核。不要在应用中先行尝试，暂存失败可能已经写入部分回执。已发生的尝试必须另行保存。
4. 文件通过后，仍按[真机步骤](README.md#预定真机步骤)分设备采集，独立固定原始日志的摘要，再用 [check_receipts.py](check_receipts.py) 核对启动记录。

## 两种用法

在仓库根执行。`--mode` 选择要核对的计划类型，和运行脚本的操作系统无关。

### Windows 准备档回放

`host` 仅接受 `win-x64`、`app=host`、`signed=false` 的准备计划。下面使用[主机回归原档](../../../../specs/011-refactor/evidence/TASK-011-13.md)及其独立清单中记录的计划摘要。此路径只在保有该批原档的机器上有效。新批次另取对应计划和摘要。

```powershell
$Archive = 'C:/NovaRefIos03Regress/复核 01'
$PlanPin = '89bc73c3ce14538754f83321f0dc9fe63d0b2b0f4258796ec2dfbff901cecc13'
python -B tests/refactor/targets/ios/transfer.py --mode host --plan "$Archive/expected.json" $PlanPin --candidates "$Archive/Candidates"
```

### 受控 Mac 交接

`mac` 要求 [run.py](run.py) 已完成授权签名检查点，计划声明 `signed=true`、`ios-arm64` 和有效形式的应用标识。未签名准备档、主机档和自行改标签的主机清单都不能代用。`OUT` 是本批构建输出，`PLAN_PIN` 为独立交接值，`READBACK` 是按授权另行取回的本地副本父目录。每条命令单独保留输出与退出码。

```bash
python3 -B tests/refactor/targets/ios/transfer.py --mode mac --plan "$OUT/expected.json" "$PLAN_PIN" --candidates "$OUT/Candidates"
python3 -B tests/refactor/targets/ios/transfer.py --mode mac --plan "$OUT/expected.json" "$PLAN_PIN" --candidates "$READBACK/Candidates"
```

## 判断依据

目录名及大小写必须准确。四个直接子目录按下表合计 15 个普通文件，不能多一层目录、混入空目录、隐藏文件或链接。拒绝重解析点、多重硬链接和核对时观察到的文件变化。只在可信且已静止的本地副本上执行，核对后应避免再次更改。

| 子目录 | 文件 | 对照关系 |
| --- | --- | --- |
| `B` | `Rule.dll`、`Eligibility.dll`、`manifest.json`、`manifest.sig` | 已封存的 B |
| `Trial` | 同上 | 业务和依赖与 B 相同，版本、清单和签名字节不同 |
| `BadSignature` | 同上 | 仅签名被替换成 64 个零字节 |
| `Missing` | 仅规则、清单和签名 | 唯一刻意缺少 `Eligibility.dll` 的目录，清单仍声明该依赖 |

逐件比对计划中的 SHA-256，再核对清单中的版本、程序集、依赖、宿主、绑定、内容、目标和运行时。拒绝重复 JSON 键。清单内的 `app=reward` 是业务名称，iOS 应用标识单独记录在计划中。

退出码 0 时标准输出为一份 JSON，状态为 `matched_files_offline_only`。退出码 1 表示核对失败，2 表示命令参数有误。失败原因写入标准错误。工具不会修改文件、安装应用或补发业务命令。

成功仅说明眼前目录与固定计划相符。报告保留 `signatureVerified=false`、`deviceExecution=not_run`、`interpreterExecution=not_run` 和 `distributionApproved=false`。签名字节对照无法验证证书、签名有效性或文件回读途径，也无法证明实际安装、真机运行、解释器路径或分发许可。

## 无设备回归

```powershell
python -B -m unittest discover -s tests/refactor/targets/ios -p "test_transfer.py" -v
python -B -O -m unittest discover -s tests/refactor/targets/ios -p "test_transfer.py" -v
```

仅选择 [test_transfer.py](test_transfer.py)，其中全部数据均在独立临时目录合成。逐件漏拷、等长替换及恢复之外，还检查层级、额外文件、链接、错误计划摘要、主机档冒充 Apple 计划和核对中途发生变化。Mac 计划使用合成字节，仅覆盖格式与拒绝路径。
