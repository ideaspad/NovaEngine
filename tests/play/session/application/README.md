# 正式开发档的只读业务查询

PLTRACE-03 使用 Windows x64 的已签开发副本。Agent 只读本地文件，既不启动应用，也不执行项目中的程序集。普通创作工作区沿用原来的 `session.json` 和 `client/` 协议。原有预览、回归输入和错误判据保留。

## 启动前核对

安装方保留工具安装摘要、业务签发清单摘要和本次采集文件摘要。对需要业务事实的命令，另由独立核验者提供见证摘要。不要把待验目录中自己计算出的值当成独立交接。工具启动时检查安装文件集合与摘要。

~~~powershell
python -I -B -S -X utf8 nova_agent.py --install-pin $pin doctor
python -I -B -S -X utf8 nova_agent.py --install-pin $pin discover --project $project --manifest-pin $manifest
~~~

`$project` 指向已安装开发档的 `app/project`。与它同级的 `application.json` 记录入口、档位、素材和 SDK 版本，`authoring.json` 保留原始创作会话回执。签发清单位于 `business/manifest.json`。命令验证清单签名、依赖文件集、实际模块与宿主、项目类型声明和当前素材。只有已声明的开发源 JSON、身份账和 PNG 可在原位改值。每次改值都要重新取得工程版本和原始画面，再核对实际调用。事务回执目录限定为同级 `.nova-edit-<64 位小写十六进制>`，仅接收本地编辑器的事务文件。

| 字段 | 对照物 |
| --- | --- |
| sdkId、buildId | 正式 SDK 安装摘要、已签业务清单的原始 SHA-256 |
| contentRevision、sourceRevision | 相对路径及每个资产的内容摘要、绑定工程路径和文件身份的本地快照摘要 |
| desktop.host | Nova.Desktop.dll、业务模块、清单和基线的摘要，以及按槽排列的当前 PNG 摘要 |
| hostBound | 宿主观测完全匹配且清单摘要已由调用者提供。只查磁盘时为 false |

## 只读查询同一次操作

由开发宿主和独立观察者保留原始记录。query.json 只指定原操作的 seq、command 和 viewport。命令将逐项复核身份、命中、游戏受理、独立业务事实与展示。记录有界，过期时不再驱动应用。

独立核验者先核对原始记录、业务原件和完整观察区间，再以完整录制的 start、frames 和独立确认的 fact 调用 `agent_frames.witness_digest(start, frames, fact)`。将所得的 64 位小写十六进制值单独交给查询方。此值覆盖命令上下文、被核验的帧区间及事实。不能只提供原件文件的 SHA-256，也不要从待验片段或查询中重新生成可信值。

~~~powershell
python -I -B -S -X utf8 nova_agent.py --install-pin $pin trace --project $project --manifest-pin $manifest --capture capture.json --capture-pin $capturePin --request query.json --witness-pin $witnessPin
~~~

正式档使用同一份采集文件，不能用两份自组的 observation 和 events 代替原始记录。缺少独立清单摘要或采集摘要时不报告业务已发生。返回 0 时按 status 区分 occurred 与 not_occurred。证据不足返回 3，保留 insufficient 和具体缺口。格式或身份错误返回 2。任何情况都不自动重放操作。

若游戏已明确拒绝且没有业务事实，可省略 `--witness-pin`。若记录声称存在业务事实，缺少独立见证将返回 `witness_pin_required`，与独立见证不符将返回 `witness_mismatch`。即使重新计算采集摘要，替换账本或截短观察区间也不能证明成功。响应中的 witnessPin 只回显外部输入，witnessSha256 标识经过核对的原件。判定以 status 和 reason 为准。

源修改仍需单独的本地项目授权、原始观测和具体方案批准。在 discover 命令附加 `--capture capture.json --capture-pin $capturePin`，将返回中的 observation 对象单独保存为 UTF-8 JSON 文件。用这份文件自身的摘要授权，进入原 plan 和 commit 流程，同时附上独立的 `--manifest-pin`。工具不会从采集内容、显示文字或清单自动取得写权。每次写入后按操作号查询，不重复提交。玩家档不携带这套工具或观测输入。
