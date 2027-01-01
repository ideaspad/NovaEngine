# Nova 创作工具包

这套工具在 Windows x64 上把一份 C# 声明工程打开为可编辑副本。读取时在真正的 C# World 里构造场景、推进半秒并列出各放置的字段和来源。已有 JSON 值和放置顺序可以直接改，再次读取无需生成、编译或打包。`export` 生成独立的托管场景核验程序和内容包。完整游戏的窗口、绘制、调试与玩家程序另用 Windows SDK。

## 第一次打开

准备 Python 3.11+ 和 .NET SDK 10.0.405 x64，含 .NET 10.0.16。使用 PowerShell，将工具目录与一款源工程并排解压。工具安装、初始源、当前工作副本和输出各用独立目录。编辑需要 Windows 本地 NTFS、可读 USN 与事务重命名。若卷不支持，请把工作副本放到有这些能力的卷。无需更改系统设置。

~~~powershell
$nova = (Resolve-Path -LiteralPath './NovaAuthoring/nova.py').Path
$net = (Get-Command dotnet.exe).Source
$kit = (Read-Host '提供方另行给出的 authoring.json SHA-256').Trim().ToLowerInvariant()
function Invoke-NovaAuthoring {
    $raw = python -I -B -S -X utf8 $nova --install-pin $kit @args
    if ($LASTEXITCODE) { throw ($raw -join [Environment]::NewLine) }
    $raw | ConvertFrom-Json
}
Invoke-NovaAuthoring doctor
$game = 'Starfall'
$key = 'starfall:hangar'
$dev = Invoke-NovaAuthoring open --project "./$game" --dotnet $net --out "./$game-Work"
$dev
$work = $dev.project
Invoke-NovaAuthoring inspect --project $work
$scene = Invoke-NovaAuthoring read --session $dev.session --pin $dev.pin --key $key --dotnet $net
$scene.items | Format-Table placement, member, layer, value, dx
~~~

同一节点默认只能挂一个同类型的组件。确实需要多个实例时，在该组件类型本身声明 `[AllowMultiple]`，再重新打开工程。构建器会在导出前检查重复项，发生冲突时会给出文件和 JSON 路径。不同放置可以共用同一份模板。

星港改用 `$game = 'Starport'` 和 `$key = 'starport:port'`。若默认 `dotnet.exe` 不是装有指定版本的那一份，将 `$net` 设为实际绝对路径。

**从打开成功起，以 `$work` 为工作工程。** 它含项目清单、`Types/` 里的 C# 源、`types.json`、`Assets/` 和身份账。请把这些文件一起纳入版本管理。`client/` 和 `session.json` 只读。源工程、安装、请求和输出不能互相嵌套。改变 C# 声明后，以当前 `$work` 为 `open --project` 的输入，在新目录生成配套工厂并转到新副本。旧会话拒绝运行已经变化的声明。不要再从解压时的旧工程重建，否则这段时间的编辑不会进入新副本。

保留 `$dev.session` 的完整结构。打开后的 `project/` 与同级 `session.json` 绑定。编辑器核对 `Types/` 的文件版本、源码和类型表，声明已变更时旧审批不能提交。单独复制出 `project/` 后请先 `open` 到新目录。脱离会话的独立编辑器兼容旧工程，仅能按现有类型表判断字段许可，不能检出未重新编译的 C# 权限变化。

## 修改、复核和撤销

先用 `inspect` 核对放置号、类型与字段号。预演核对读集、写集、身份事件、具体差异和影响范围。以下函数每次只提交一笔已人工确认的修改。请求保存在工程外，审批对应同一个请求的原始 UTF-8 字节。

~~~powershell
function Invoke-NovaChange([string]$RequestText) {
    $request = Join-Path $PWD ('edit-' + [guid]::NewGuid().ToString('N') + '.json')
    [IO.File]::WriteAllText($request, $RequestText, [Text.UTF8Encoding]::new($false))
    $state = Invoke-NovaAuthoring inspect --project $work
    $proposal = Invoke-NovaAuthoring plan --project $work --request $request --if-snapshot $state.snapshot
    $proposal.plan | ConvertTo-Json -Depth 32 | Out-Host
    $undoPath = $request + '.undo.json'
    [IO.File]::WriteAllText($undoPath, ($proposal.undo | ConvertTo-Json -Depth 32), [Text.UTF8Encoding]::new($false))
    Write-Host "请求文件 $request。撤销请求 $undoPath。"
    $approved = (Read-Host '确认影响范围后输入上方 plan.digest，取消请留空').Trim()
    if ($approved -cne $proposal.plan.digest) { throw '未批准，本次没有提交' }
    Invoke-NovaAuthoring commit --project $work --request $request --approve $approved --if-snapshot $state.snapshot
}
~~~

### 星潮

原始机库只有 16、17 号放置。新增第三架，确认实际分配的是 18，再只改变 18。已撤销再添加的放置会有新编号，需要按最新结果替换下文的 18。

~~~powershell
$add = Invoke-NovaChange '{"op":"add","scene":"c211000000000001","prefab":"ship"}'
$add.plan.identity
$speed = Invoke-NovaChange '{"op":"set","address":{"rootGuid":"c211000000000001","placements":["18"],"node":"9","component":"11","typeGuid":"f211000000000001","stableId":"1","field":"speed"},"expected":{"effective":40,"overrideExists":false},"value":80}'
$after = Invoke-NovaAuthoring read --session $dev.session --pin $dev.pin --key $key --dotnet $net
$after.items | Format-Table placement, member, layer, value, dx
~~~

按放置号，半秒位移应为 20、20、40。要撤销最近一次变更，执行 `Invoke-NovaChange ($speed.undo | ConvertTo-Json -Depth 32)` 并重新审批。要按身份重排则用 `{"op":"reorder","scene":"c211000000000001","order":["18","16","17"]}`。移除本放置的覆盖用 `op=restore`，带原地址、预期有效值及 `overrideExists=true`，去掉 `value`。恢复继承保留当前顺序，模板以后再变更时该放置跟随模板。

### 星港

右侧按钮由状态选取。0 表示共享，1 是中文地面静止，2 为独立对照。直接对共享源提出局部调宽会得到 `shared_state`。先批准拆分，再单独审批宽度。

~~~powershell
$change = @{
    op='split'; state=1; expected=@{effective=378;overrideExists=$false}
    binding=@{
        scene='c222000000000001';prefab='launch';prefab_guid='c222000000000002'
        node='9';component='11';type_guid='f222000000000001'
        selector='state';selector_id='2';field='width';field_id='1'
    }
}
$split = Invoke-NovaChange ($change | ConvertTo-Json -Depth 8)
$change.op = 'set'
$change.value = 420
$width = Invoke-NovaChange ($change | ConvertTo-Json -Depth 8)
$after = Invoke-NovaAuthoring read --session $dev.session --pin $dev.pin --key $key --dotnet $net
$after.items | Format-Table placement, member, layer, value
~~~

只应看到状态 1 宽度变为 420。共享与对照仍为 378。可用 `Invoke-NovaChange ($width.undo | ConvertTo-Json -Depth 32)` 撤销刚才的调宽。

## 交付和恢复

~~~powershell
$ship = Invoke-NovaAuthoring export --project $work --out "./$game-Check" --dotnet $net
$ship
$check = Invoke-NovaAuthoring read --session $ship.session --pin $ship.pin --key $key --dotnet $net
$check.items | Format-Table placement, member, layer, value, dx
~~~

单独复制 `$ship.session`，包括 `client/`、`delivery/` 和 `session.json`，另交 `$ship.pin`。在同版工具里用新路径和原摘要复验。也可在只装 .NET 10 x64 运行时的环境中核对已接收的文件后，从交付目录执行下面的命令。两个参数分别取本次 `export` 给出的 `contentRevision` 和 `buildId`，这里用 PowerShell 变量演示。

~~~powershell
Push-Location -LiteralPath $ship.session
try {
    & $net ./client/SceneClient.dll --key $key --delivery ./delivery --pin $ship.contentRevision --build-id $ship.buildId
    if ($LASTEXITCODE) { throw '场景读取失败，请保留错误输出' }
} finally { Pop-Location }
~~~

- **预演或读源失败**　保留旧工程、输出和错误。修正具体字段，重新查询。遇到 `rebuild_required`，从当前工程重新 `open`。`read` 每次冷启一个场景，不会向运行中的游戏写入。
- **提交中断**　从原先保存的撤销请求取 `operation`。用 `inspect --project <工程> --request <文件>` 查询，文件内容为 `{"op":"status","operation":"上述操作号"}`。若为 `committed`，先核对新源。仅 `not_committed` 可以用原请求，在 `plan` 和 `commit` 都带上 `--retry-of <旧操作号>`，单独批准新摘要。`missing` 或 `unknown` 应先查文件与回执，不自动重试。保留同级的 `.nova-edit-*` 事务记录。已写入但缺最终回执时，重新查询并批准显式反向操作。
- **重试授权**　计划只覆盖指定工程版本的这次写入。内容被其他人改过、身份被退役或预期不符时，先查询再预演。删除后重放置使用新号，检查 `plan.remap`。源编辑无法判断所有活动会话，`dynamicUsers=unknown` 不能当成零使用者。
