# PLAY S3　星潮的场景循环与星港的交互和特效

[重构计划](../../specs/012-game/plan.md) · [原始 SDK](PLAY_SDK.md) · [源工程与创作工具](PLAY_AUTHORING.md) · [编译与窗口复跑](../../tests/play/view/desktop/README.md) · [安装运行库](../../sdk/packaging/runtime/GUIDE.md) · [Agent 操作](../../tests/play/session/cli/README.md)

**想先玩，打开 Windows 开发验收包。想改游戏，打开同版源工程的工作副本。** 试玩从已导出的内容启动。编辑、重新读取、撤销及定位原帧在开发会话中进行。保留 [星潮](../../games/Starfall/README.md)、[星港](../../games/Starport/README.md) 的原始入口，用于比对每次改动。

## 交给另一位开发者

**整包**　`E:/NovaS3-1dc/Delivery/Nova-S3-Windows.zip`。核对下表的 SHA-256，完整解压到新目录后打开 `Nova-S3-Windows/Start.html`。试玩包和示例包单独解压运行。离线回看和五组源字段对照可以直接打开。交接包用于本机隔离验证，异机正式复验仍沿用原交接物。

**给 Agent**　先读 `handoff.json`。`trials` 包含两款程序的文件名与身份，`example` 包含只读入口和安装摘要，`scenes` 列出字段来源、放置号、原输入及像素中心。使用新解压的工具重新发现工程。批次历史与游戏业务权限分开。[复建与核对](../../tests/play/view/desktop/README.md)包含三份归档和原图的验证步骤。

## 五分钟试玩

在本机 `E:/NovaS3-1dc/LiveRun-10/trials/` 找到对应 ZIP，完整解压到独立目录。需要 Windows x64 和 Direct3D 12。附有运行时以及许可，试玩不要求安装 Python、.NET SDK 或引擎。直接启动包内同名 exe。Esc、失焦、取消鼠标捕获或最小化都会结束本次试玩，重新打开从头开始。程序保留自动化验收入口，请勿用于正式发行。

| 游戏 | 怎么操作 | 哪些现象能说明修改已生效 |
| --- | --- | --- |
| 星潮 Starfall | 观察机库，点 LAUNCH。点画面左、右半边换道，右上角暂停，中央按钮继续或重玩。结算底部按钮返回机库 | 18 号前半秒移动 40 像素，另两艘各 20。存活 25 秒且至少 6 颗水晶即胜利。重玩恢复左道、三条命、护盾和零水晶。回库后可再出发 |
| 星港 Starport | 在 432 × 720 客户区试点 (404,612)，再用左侧按钮切中文，重复点相同位置。空中切英文，点 LAND，等落稳再试 | 英文地面按钮在该点不响应，中文地面加宽后可以升空。空中和英文按钮保持原宽。起飞时观察双侧喷焰，下降后旧粒子逐渐消退 |

星潮胜局使用固定成功事件演示 12 颗星光。试玩不写账户。[独立模拟账本](../../tests/play/settlement/README.md)验证领取次数与失败恢复。星港试玩仍可直接再次起飞，额外的地面换语条件仅由测试夹具检查。两款游戏的后制业务 B 都没有放入包中。

## 用一个解压包比较源和画面

推荐从 `E:/NovaS3-1dc/LiveRun-10/Inspect02/Nova-S3-Inspect.zip` 开始。它带有同版 SDK、两份原工程、两份试玩场景和只读查询工具。解压到独立短路径。在解压后的 `Nova-S3-Inspect` 里，使用 Python 3.11+ 执行以下命令。无需本仓库和 .NET SDK。

~~~powershell
python -I -B -S -X utf8 inspect_scene.py Starfall
python -I -B -S -X utf8 inspect_scene.py Starport --show
~~~

第一条只查源。第二条还会短暂打开 D3D12 窗口，需要空闲的 Windows x64 桌面、64 位 Python 和支持逐文件版本查询的本地临时目录。两作都支持这两种方式。看命令返回的 `page` 和 `result`，分别对应本地对照页和结构化结果。

原工程只放置了 16、17。星潮的试玩副本在第三机位添加 18 号，星港的试玩副本把中文地面键拆成 18 号。参照[手改示例](../../tests/play/view/desktop/EXAMPLE.md)，把改后场景另存到包外，变更一处覆盖值，加 `--scene` 直接读取。各份输入使用相同项目库和新会话，无需重建。需要检验放置与顺序无关时，再运行[会话验收](../../tests/play/session/preview/README.md)，其中星潮把 18 号移到第一行。

**点中了什么，画面显示了什么**　开发者和 Agent 用同一帧做两次独立查询。原输入点标识命中对象。对应的像素中心用来核对该对象是否有绘制贡献，另存对应的 GPU 读回颜色。星港宽 1、2 的反例中，输入点命中，像素中心只剩背景。宽度 3 时中心再次由按钮贡献颜色。像素贡献与业务受理仍要分别查证。

## 只用两个解压目录查源

把下表的托管 ZIP 与 Agent ZIP 解压到同一个新目录，得到并列的 `candidate3/` 与 `NovaAgent/`。用 Python 3.11+ 和 PowerShell 执行以下只读查询。这里不需要启动 .NET 或窗口。请求是无 BOM 的 JSON，示例仅用 ASCII 字符。脚本将两个请求写入新建临时目录，未改动接收的文件。

~~~powershell
$Root = 'E:/双作 接收'
$Agent = Join-Path $Root 'NovaAgent/nova_agent.py'
$Pin = 'a15b4caef09438afc0066dd06f680f01aec59aba113466ab872ef20579e943c6'
$Queries = @{
    Starfall = '{"address":{"rootGuid":"c211000000000001","placements":["16"],"node":"9","component":"11","typeGuid":"f211000000000001","stableId":"1","field":"speed"}}'
    Starport = '{"address":{"rootGuid":"c222000000000001","placements":["16"],"node":"9","component":"11","typeGuid":"f222000000000001","stableId":"1","field":"width"}}'
}
$Dir = New-Item -ItemType Directory -Path (Join-Path ([IO.Path]::GetTempPath()) ([guid]::NewGuid().ToString('N')))
python -I -B -S -X utf8 $Agent --install-pin $Pin doctor
if ($LASTEXITCODE) {throw 'doctor'}
foreach ($Game in 'Starfall','Starport') {
    $Project = Join-Path $Root "candidate3/preview-$Game/project"
    $Request = Join-Path $Dir.FullName "$Game.json"
    $Queries[$Game] | Set-Content -LiteralPath $Request -Encoding Ascii
    python -I -B -S -X utf8 $Agent --install-pin $Pin discover --project $Project
    if ($LASTEXITCODE) {throw 'discover'}
    python -I -B -S -X utf8 $Agent --install-pin $Pin inspect --project $Project --request $Request
    if ($LASTEXITCODE) {throw 'inspect'}
}
~~~

星潮 16 号速度应为 40，来自 `Assets/ship.json`，声明默认值是 15。星港 16 号宽度应为 378，来自 `Assets/launch.json`，此时地面按钮还共用该模板。两份原工程只有 16 和 17。选择 18 号请使用上面的改后场景或先按下文在新副本中执行相应修改。

直接用解压后的 `preview-游戏名/project`，保留同级 client 和 session.json。归档里顶层回执保存的是生成时路径。搬移后先重新 discover，不能照搬旧绝对路径、观测或授权。不支持逐文件 USN 的卷仍可离线查询，此时 sourceRevision 为空。要按原帧修改需使用支持文件版本和事务重命名的本地工作副本。

## 从画面查到源字段

1. 用[运行库](../../sdk/packaging/runtime/GUIDE.md)在新目录打开自己的工程副本。源、项目声明、放置链和安装物必须匹配。默认只读。先用 [doctor 与 discover](../../tests/play/session/cli/README.md)确认工具、工程与可用能力。
2. 选已确认显示的帧。按视口、装入实例、代次及完整放置链定位。目标重叠、已遮挡、只有离屏结果或缺少来源时，回到窗口重新选择。单独的截图无法给出可修改的对象身份。
3. 在星潮只改 18 号的实例覆盖，在星港先拆开共用状态再改中文地面的宽度。预演会列出影响。相同操作通过项目声明和本地许可后才能提交。重读源和同一展示对象，再用反向操作撤销。过期授权、快照或来源不能沿用。
4. 新值和撤销均由[独立回放](../../specs/012-game/evidence/TASK-012-09.md)核对。现有 JSON 值可直接重读。类型、公开声明和发布产物按各自的构建路径处理。Agent 在开发进程外使用与人相同的操作，不进入帧循环。

## 运行时的三条约定

| 需要解决的问题 | 项目怎样用 | 对照 |
| --- | --- | --- |
| 旧场景退出时下一局尚未就绪 | 在回调中投递请求，退出遍历再准备，在帧末发布。暂停时仍要走帧末。验证失败保留旧场景，激活已提交后失败由项目恢复。把变换重挂与转移卸载归属分开 | [循环和场景](../../specs/012-game/evidence/TASK-012-06.md) |
| 界面改过，玩家仍看到旧图 | 区分提交失败、GPU 有结果而窗口未更新、展示已确认。只有最后一种才能替换输入命中依据。按绘制逆序、裁剪与真实位置命中，旧捕获不能套用到新控件 | [UI、字体和特效](../../specs/012-game/evidence/TASK-012-07.md) |
| 同一事件重复绘制或迟到 | 按当前会话、实例、播放器和业务事件核对。时间由游戏推进，重绘不能重复结算或再推进粒子。原生服务按完成凭据和读者状态归还在途缓冲 | [表现](../../specs/012-game/contracts/view.md)与[业务恢复](../../specs/012-game/contracts/recovery.md) |

## 本机交付和复验

下列是 2027-01-01 Windows 本机交接路径。新环境按[复建步骤](../../tests/play/view/desktop/README.md)取得自己的输出。核对 ZIP 或汇总文件的 SHA-256。安装摘要和 ZIP 摘要分别核对。

| 文件 | SHA-256 |
| --- | --- |
| `E:/NovaS3-1dc/Delivery/Nova-S3-Windows.zip` | `1a253c06680763164523be8a543ce4a535634669bfa9759a0f0033549c96f2ff` |
| `E:/NovaS3-typefactory-check/NovaManaged-S3-candidate3.zip` | `75d154778c171d7c36aa259245136c568a015349cf5832a5ff0c3bdbd7083cd6` |
| `E:/NovaS3-1dc/AgentRelease/NovaAgent.zip` | `fec48d860be9577c7e890f00676944afaca435e4417e12df197d4e5b7f1a3967` |
| `E:/NovaS3-1dc/LiveRun-10/trials/Starfall-S3-win-x64.zip` | `c6d9d7256dca3a44d06b5891525f1326771d550b5124bb10037b421f54eda0a4` |
| `E:/NovaS3-1dc/LiveRun-10/trials/Starport-S3-win-x64.zip` | `c48d8d89fcb978f31436dde10c25f7ff612d1f8ec0ed35c9e524e8537438722c` |
| `E:/NovaS3-1dc/LiveRun-10/Showcase.html` | `60c8a4bc2fafef0c01c1a19410a9599dbe53a3f488f055987c3d9ed1a10d8500` |
| `E:/NovaS3-1dc/LiveRun-10/Inspect02/Nova-S3-Inspect.zip` | `3b42490e3b26e2374caf7a2b0882dd5eea24edd95b26cb958d302ee11dc50c75` |

托管归档包含独立运行库与两作四份验证会话，.NET SDK 与原版桌面输入另备。Agent 的 `--install-pin` 为 `a15b4caef09438afc0066dd06f680f01aec59aba113466ab872ef20579e943c6`。运行库安装清单为 `1b56593744b2e8614df142df46db39344d2356c8002552a0dc9ebc96d70f2f42`。打开旧安装时先查清单冲突，保留原始工程与旧版本，在新前缀安装配套组件并重新打开工作区。勿单独替换场景库、静态工厂、表现库或原生 DLL。

[离线页面](../../tests/play/view/reports/README.md)从主用例 31 个窗口中选出 208 组帧。含两次冷启动的完整记录见 `E:/NovaS3-1dc/LiveRun-10/verified.json`。每批共 13 组、33 个窗口，4,325 步中有 17 次故意在提交前拒绝，14 次故意保留旧图，4,294 次更新客户区。采集在 Windows 10 19045、RTX 3060 Ti、D3D12 完成。窗口接收定向 Win32 消息。五档尺寸使用完整 GPU 画布，其中四档按桌面空间缩放客户区。手机分辨率的桌面结果只证明该视口下的行为。

四批复验分别覆盖原安装、搬移、重编和按住鼠标退出修复。每批 859 张客户区图与 842 份 GPU 读回逐字节一致。最新构建、程序、前台运行与退出结果均在 `E:/NovaS3-1dc/LiveRun-10/`。按[复跑指南](../../tests/play/view/desktop/README.md)可以重新采集或只读核对。

| 记录 | SHA-256 |
| --- | --- |
| `host/build.json` | `7c7218da52ff0d2ac0d34a779e2fb59efa8c56916ca36bc4c41ff1462c1ae2a9` |
| `verified.json` | `018bf39d5162d303e772b9ff78bbe49845011cf8be418a8c94de434a12b20aae` |
| `trials/trials.json` | `6cc880c9967bbd40482a197f331215385e201509896c3350c67b8dd185e6c9fd` |
| `check/verified.json` | `37827211be6b36da5af37b1fcd9296f95d197940201579aebcec225bfa4aa78e` |
| `realtime/realtime.json` | `086fa392754ed7aabeb94ebe609521458a0de99c9c13359c4405de2a6cc1dfc5` |
| `exits/exits.json` | `fd36ab00546d9a9440e2ff5607df6c3ecd3cb74b3d3dbc9ba64fc0add1ae3374` |
| `Inspect02/Nova-S3-Inspect/sample.json` | `5ea5fa9afdda8d89ad46af188e9290062f7afcfcfc2a93c657ca04321a24aca4` |

两作从中文路径直接启动。无参数实测使用前台窗口、实际时钟与定向点击。按住主键时另验 Esc、系统最小化、焦点和捕获相关消息，以及重复按下的拒绝。未将定向消息等同物理键鼠和真实 Alt+Tab。

**范围**　[S3 的 06、07](../../specs/012-game/tasks.md)验证独立适配。09 已交付选取、修改与撤销。开发窗口保留 `hostBound=false`。随包 A 的正式游戏接入、同次业务受理与账本关联、玩家包剔除和分端冷更新各自保留验收。[异机复验包和步骤](../../specs/012-game/evidence/TASK-012-04.md)保持原样。
