# PLTRACE-01 在工作副本核对工程和观测

使用 S2 [创作工具包](../../../../sdk/packaging/authoring/GUIDE.md) 的 open 打开一款工程。保留同一目录里的 session.json、client 和 project。以下命令在仓库根运行，$work 为 open 返回的 project 路径。星潮和星港用同一个入口。只观察资产时不需要启动游戏。

~~~powershell
$tool = 'tools/qa_cli/nova_agent.py'
$raw = python -I -B -S -X utf8 $tool discover --project $work
if ($LASTEXITCODE) { throw $raw }
$state = $raw | ConvertFrom-Json
$state | Select-Object namespace, sdkId, buildId, sessionPin, sourceRevision, contentRevision, mode
$state.assets | Format-Table guid, key, type, path
~~~

从已知场景和放置选中一个字段。在工程外保存请求，示例读取星潮一号机的速度。用 discover 的 assets 和 types 核对场景、放置、节点、组件、类型 GUID 和字段号。按稳定身份查询，数组位置和屏幕上的字都可能变化。

~~~powershell
$request = Join-Path ([IO.Path]::GetTempPath()) ('field-' + [guid]::NewGuid().ToString('N') + '.json')
$address = @{rootGuid='c211000000000001'; placements=@('16'); node='9'; component='11';
    typeGuid='f211000000000001'; stableId='1'; field='speed'}
@{address=$address} | ConvertTo-Json -Depth 5 | Set-Content -LiteralPath $request -Encoding Ascii
$raw = python -I -B -S -X utf8 $tool inspect --project $work --request $request
if ($LASTEXITCODE) { throw $raw }
($raw | ConvertFrom-Json).layers | Format-Table layer, value, file, path, sourceName
~~~

## 哪些信息可以用来判断

- sdkId 和 buildId 分别来自 session.json 中的 installPin 与 buildPin。sessionPin 标识这份回执。工具核对配套客户端、C# 声明源、类型表、命名空间和引用。分离的裸工程缺少安装和构建记录，这三项返回 null。复核来源还需与交接时独立保留的摘要比较。
- contentRevision 与 C# 预览读取器计算相同的内容摘要。sourceRevision 还绑定工作目录、文件身份与版本，在新目录复制同一份文件或同值改写后要重新观察。卷上无法读取文件版本时，离线查询仍可用，sourceRevision 为 null，旧观测不能绑定。
- discover 加 --observation FILE 可核对[会话观测](../../../../tools/qa_cli/agent_protocol.py)，同时提供 --observation-pin SHA256 可比对独立保存的观测摘要。offline 仅说明磁盘状态，headless 有实例观测但没有已确认展示，presented 表示记录里有已提交且确认展示的帧。是否来自设备还需核对宿主证据。hostBound 只说明宿主条目与 S2 客户端入口摘要吻合，外部预览器和依赖库返回 false。
- viewports 列出可以用于点选的视口、帧号、提交号与边界。未展示、同帧多次提交、提交顺序冲突或代次不符的视口，在 unavailableViewports 中保留原因。只有至少一个视口通过[点选工具的同一套检查](../../../../tools/qa_cli/agent_pick.py)，capabilities.select 才会为 true。
- 字段声明的 permissions 说明该字段支持的操作。工程发现默认只读，授权驱动、改源、构建和发布各自独立。画面文字、日志、请求和宿主名称都不能授权。运行参数遮住源值时保留观测，不能据此推定改源会改变画面。[开发会话约定](../../../../specs/012-game/contracts/session.md)另列审批、命中和业务回执要求。

## CPU 复验

在本机 NTFS 的新目录运行[专项驱动](run.py)。使用已核验的 S2 创作工具包、Python 3.11+ 和 .NET 10.0.405。若另有无法读取 USN 的卷，可加 --without-usn 并指定该卷上的另一个仓外新目录。

~~~powershell
$kit = (Resolve-Path -LiteralPath '../NovaAuthoring').Path
$pin = (Read-Host 'authoring.json SHA-256').Trim().ToLowerInvariant()
$net = (Get-Command dotnet.exe).Source
$out = Join-Path ([IO.Path]::GetTempPath()) ('PLTRACE-' + [guid]::NewGuid().ToString('N'))
python -I -B -S -X utf8 tests/play/session/project/run.py --authoring $kit --install-pin $pin --dotnet $net --out $out
if ($LASTEXITCODE) { throw '查看输出目录的 commands.json 和首个失败输入' }
~~~

驱动实际打开两个工程并运行 C# SceneClient，逐字段比对默认、模板和放置覆盖，保留 commands.json、report.json 和每款游戏的 managed.json。故障测试仅修改本次临时工作副本。会话号、运行身份与展示帧由测试构造，仅验证协议和拒绝路径。窗口命中和业务结果需要单独实测。
