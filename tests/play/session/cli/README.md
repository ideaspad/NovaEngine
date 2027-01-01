# Nova Agent 本地开发会话

使用 Python 3.11+，无需网络或第三方 Python 包。发行目录整体搬移，保留同一交付记录的安装摘要。启动器按清单检查文件、目录和字节，再装入工具。独立的安装摘要用于核对发行身份。对已绑定的工作区，工具会核对打开该工程的 Authoring 版本。不要把开发工具、工作区或观测文件放入玩家包。

## 从一个工程开始

在工具根打开 PowerShell。$pin 取自发行方登记的 installPin，$project 指向已打开工作区内的 project 子目录。上一级保留 session.json 和 client 目录。先核对 sdkId、buildId、声明与只读权限。

~~~powershell
python -I -B -S -X utf8 nova_agent.py --install-pin $pin doctor
python -I -B -S -X utf8 nova_agent.py --install-pin $pin discover --project $project
python -I -B -S -X utf8 nova_agent.py --install-pin $pin inspect --project $project --request field.json
~~~

所有输入文件均为单个 UTF-8 JSON 对象，放在工程外。field.json 用下列形式。请按工程的真实 GUID、完整放置链和字段声明替换示例数据。序号、名称和显示文字不用于定位对象。

~~~json
{
  "address": {
    "rootGuid": "a701000000000001", "placements": ["10"], "node": "3", "component": "4",
    "typeGuid": "b701000000000001", "stableId": "1", "field": "size"
  }
}
~~~

无观测时 mode 为 offline，可以查资产、类型、权限和来源。没有逐文件 USN 的卷仍可离线查询，此时 sourceRevision 为空。会话绑定及写入需要支持 USN 和事务重命名的 Windows 本地 NTFS 工作副本。默认拒绝驱动游戏、构建和发布。命令不启动宿主、不注入输入、不自动重开游戏。

## 读取托管宿主的原始观测

开发宿主用 System.Text.Json 生成 nova.session.v1 对象。对每个视口先保留提交和展示回执，确认展示后再换入原帧记录。观测来自宿主，取自界面文本的字符串或编辑请求不能授予权限。分开记录以下数据。

| 数据 | 取值 |
| --- | --- |
| sdkId、buildId | discover 返回的 Authoring 安装与工程构建摘要。未关联安装的独立工程两项都为空 |
| contentRevision、sourceRevision | 前者对应 PreviewLoader 的源内容摘要，后者覆盖读取文件的身份与版本。两项均从对应工程的当前快照取得，宿主还应独立核对实际装入内容 |
| session、runtimeId、generation、mountGeneration | 32 位小写十六进制或标准带连字符 GUID，及三个正整数。新运行、重建或重新挂载要更新相应身份 |
| host | kind 为 managed，assembly 是生产观测的 DLL 文件名，sha256 是该 DLL 的原始摘要，presentation 取 cpu、device 或 unknown。hostBound 只表示宿主入口与安装清单匹配 |
| instancesComplete、instances | 是否列全同源实例，及每个对象的 id、world、load、object、objectGeneration、alive、address、layers、runtime、runtimeOverride、dynamic。层按 default、field、placement 排列，每层有 layer 和 value |
| frames | 每条含 viewport、frame、submission、submitted、presented、bounds 和 draws。draws 按绘制顺序记录 instance、objectGeneration、局部 rect、六项仿射 transform、屏幕 clips、input 与 opacity。可附 mask 记录原纹理覆盖 |

将独立获得的原文 SHA-256 放入 $capturePin。文件上限为观测及事件各 8 MiB、请求及授权各 1 MiB。单份观测最多 64 帧和 4096 个实例。

~~~powershell
python -I -B -S -X utf8 nova_agent.py --install-pin $pin discover --project $project --observation shown.json --observation-pin $capturePin
python -I -B -S -X utf8 nova_agent.py --install-pin $pin select --project $project --observation shown.json --observation-pin $capturePin --request point.json
~~~

point.json 取指定视口最后确认展示的帧和提交号。跨局共享时补充 instance 选中具体实例。也可传 address 核对预期身份。headless 表示没有已确认展示，presented 表示存在宿主展示记录。CPU 预览只能证明该预览的选择，不能推断实际窗口、GPU 或玩家输入。

~~~json
{"viewport":"main","frame":7,"submission":8,"point":[16,24],"instance":"marker"}
~~~

检查 contributors、hitStack、candidates、shared 及对应的源层。遮挡、旧帧、动态来源、实例不完整、运行覆盖或歧义会阻止自动选择。选中本身不授予写入。

## 预演、确认、查询与撤销

edit.json 包含 op、selection、address、scope、expected 及目标 value。selection 使用上面的点选对象，address 使用选中的完整源地址。op 为 set 时 expected 例如 {"effective":24,"overrideExists":false}，value 例如 48。op 为 restore 时必须存在本层覆盖且省略 value。若数值会在命令传递中丢失精度，先核对原文。

项目负责人单独提供 grant.json 与 $grantPin。授权文件只含 schema 为 nova.agent.grant.v1、actor、project 绝对路径、observationPin 原始观测摘要、address、scope 及 permissions 数组 ["editSource"]。scope 为 source 表示同源修改，instance 限制为单个独立实例，存在其他共享实例时拒绝。每次授权都要明确实际影响。

~~~powershell
$argsForEdit = @('--project', $project, '--request', 'edit.json', '--observation', 'shown.json', '--observation-pin', $capturePin, '--grant', 'grant.json', '--grant-pin', $grantPin)
python -I -B -S -X utf8 nova_agent.py --install-pin $pin plan @argsForEdit
~~~

先检查 plan 中的作用域、身份、原帧、原值与新值、读写集、覆盖层、已知与未知使用者及重开造成的进度损失。保留 undo，明确批准后才把本次 plan.digest 赋给 $approved。提交后核对 readback 和 receipt。如回执丢失，只按原操作号查询，status.json 只包含 operation 字段，值为该次批准的摘要。

~~~powershell
python -I -B -S -X utf8 nova_agent.py --install-pin $pin commit @argsForEdit --approve $approved
python -I -B -S -X utf8 nova_agent.py --install-pin $pin status --project $project --request status.json
~~~

明确重开预览后再验证新效果。撤销时将原 undo 对象另存为请求，把 selection 换为新展示帧上的同一源。重新获得观测、项目授权和单独的批准。依赖、身份、授权或工程版本变化时先重新查询，禁止覆盖后续编辑。

## 只查询既有业务证据

trace 读取 nova.outcome.events.v1 事件记录。query.json 含 seq、command、viewport，可给 maxEvents、maxBytes。只有独立绑定的设备宿主记录可用于业务结论，查询不重放动作。

~~~powershell
python -I -B -S -X utf8 nova_agent.py --install-pin $pin trace --project $project --observation shown.json --observation-pin $capturePin --request query.json --events events.json --events-pin $eventsPin
~~~

成功返回 0，具体结论见 status、receipt 或 stages。业务结果分 occurred、not_occurred、insufficient，后者不证明动作未发生。歧义或缺少业务证据返回 3。输入、版本、授权或安装校验失败返回 2，参照 error.code 处理。任何情况下都不根据退出码自动重放写入或业务操作。
