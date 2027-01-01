# PLEDIT-01、02 资产编辑工具的独立安装

[双游戏工作项](../../../../specs/012-game/work.md) 使用三份分开的安装。S1 保留原来的玩家构建与交付流程。[项目类型 SDK](../../types/sdk/README.md) 从 C# 生成声明和构建回执。编辑工具读取已声明的工程副本，处理离线资产变更。三者使用不同目录、清单和 SHA-256。编辑包不进入玩家包，验证结果只覆盖本机源资产。

## 制作和复验

维护者在仓库根执行，使用 Python 3.11+。输出须为仓外尚不存在的目录。反复制作请更换目录。

~~~powershell
$work = Join-Path ([IO.Path]::GetTempPath()) ('PLEDIT-' + [guid]::NewGuid().ToString('N'))
$editor = Join-Path $work '编辑工具'
$raw = python -I -B -S -X utf8 tools/asset_baker/edit_sdk.py --out $editor
if ($LASTEXITCODE) { throw $raw }
$editPin = ($raw | ConvertFrom-Json).installPin
$editPin
python -I -B -S -X utf8 tools/asset_baker/edit_sdk.py --verify $editor --pin $editPin
if ($LASTEXITCODE) { throw '编辑工具清单或文件不符' }
~~~

[安装器](../../../../tools/asset_baker/edit_sdk.py) 仅取公开入口、编辑命令、所需的 nova_baker 模块和类型声明读取器。在暂存目录独立启动命令成功后才发布。edit-sdk.json 记录文件相对路径和字节摘要。installPin 是这份清单的 SHA-256。分发时将整目录与受信摘要分开交接。

来自外部的安装包可以先用受信安装器的 --verify 按数据校验，校验过程不执行包内代码。接收者只需 Python 即可使用已确认来源的编辑包。根入口 nova_edit.py 每次运行都校验文件集合和内容，doctor 不带摘要时仅检查包内一致性。指定 --pin 或 --install-pin 时额外核对外部身份。缺件、混版、额外文件或链接会被拒绝，请在新目录重新取完整包。

## 与项目类型 SDK 配合

在接收者工作目录并排放置“项目 SDK”“编辑工具”和 Starfall-preview。最后一项是[项目类型 SDK 生成的完整 preview 结果](../../types/sdk/README.md)，包含 build.json 和 project 子目录。星港可将示例中的 Starfall-preview 换成 Starport-preview。

工作副本及其父目录放在支持文件 USN 和事务重命名的本机 Windows NTFS 卷。只从已验证的 project 复制一份到新的可写目录，让原构建回执保持有效。独立工作区保留工程旁的事务记录，便于按操作摘要查询。

~~~powershell
$editor = (Resolve-Path -LiteralPath './编辑工具').Path
$cli = Join-Path $editor 'nova_edit.py'
$editPin = (Read-Host 'edit-sdk.json SHA-256').Trim().ToLowerInvariant()
python -I -B -S -X utf8 $cli doctor --pin $editPin
if ($LASTEXITCODE) { throw '编辑工具校验失败' }
$typeTool = (Resolve-Path -LiteralPath './项目 SDK/tools/binding_generator/project_types.py').Path
$built = (Resolve-Path -LiteralPath './Starfall-preview').Path
$buildPin = (Read-Host 'build.json SHA-256').Trim().ToLowerInvariant()
python -I -B -S -X utf8 $typeTool --verify $built --pin $buildPin
if ($LASTEXITCODE) { throw '工程快照校验失败' }
$area = Join-Path ([IO.Path]::GetTempPath()) ('编辑副本-' + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $area -ErrorAction Stop | Out-Null
$copy = Join-Path $area 'project'
Copy-Item -Recurse -LiteralPath (Join-Path $built 'project') -Destination $copy
python -I -B -S -X utf8 $cli --install-pin $editPin inspect --project $copy
if ($LASTEXITCODE) { throw '检查声明、工程副本和本机文件系统' }
~~~

编辑包只读取工程声明，无需引用类型 SDK、仓库、.NET、游戏测试驱动或自定义 PYTHONPATH。请求文件置于工程外，plan 预演后检查目标、快照和写集合。commit 使用同一请求及经确认的 plan.digest，撤销请求也单独预演和确认。参数和示例见[命令实现](../../../../tools/asset_baker/nova_edit.py)与[命令回归](../commands/run.py)。更改 C# 声明后重新生成并核验类型构建。

## 开发者回归

在仓库根运行[安装测试](test_edit_sdk.py)。第一条覆盖独立复建、搬迁、清单错配、缺件、硬链接、越界输出和失败恢复。第二条增加两款真实声明工程的读写，在上面要求的 NTFS 临时目录执行。传入的上级目录包含 Starfall-preview 和 Starport-preview，也支持 preview-Starfall 和 preview-Starport。每款游戏只传入一份，均来自同一类型 SDK。测试分别修改一号机的速度和按钮实例的宽度，复读后撤销，核对副本及原始工程逐文件一致。

~~~powershell
python -I -B -S -X utf8 tests/play/edit/installation/test_edit_sdk.py
$builds = Split-Path -Parent $built
python -I -B -S -X utf8 tests/play/edit/installation/test_edit_sdk.py --type-builds $builds
~~~
