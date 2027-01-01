# 在画面中找到源字段

这是星潮和星港的 S3 开发示例。原工程、试玩时使用的场景和 Agent 工具都在包内。只读流程不会批准写入，也不会操作你的游戏、存档或账户。正式的试玩程序另有两个压缩包。

## 先看源

先核对收到的 ZIP 的 SHA-256。完整解压到本地短路径，例如 `C:/Nova/Nova-S3-Inspect`。在该目录打开 PowerShell，使用 Python 3.11 或以上版本。命令不访问仓库，不安装依赖。保留 `-I -B -S -X utf8`，避免导入其他开发环境或在包里生成缓存。

~~~powershell
python -I -B -S -X utf8 inspect_scene.py Starfall
python -I -B -S -X utf8 inspect_scene.py Starport
~~~

每次都创建一个独立临时目录。终端列出目标字段、放置号、文件和 JSON 路径。终端中的 `page` 指向本地对照页 `index.html`，用浏览器直接打开。`result` 指向完整 JSON 报告。每个副本下有完整的 `discover/reply.json` 和 `inspect/reply.json`，包含声明、能力和字段来源。源查询本身无需 .NET。

| 工程 | original 的 16 号 | edited 的 18 号 |
| --- | --- | --- |
| Starfall | 速度 40 从 ship.json 继承，声明默认为 15 | hangar.json 给第三个机位增加 18 号并覆盖速度为 80。前半秒移动 40 像素 |
| Starport | 宽度 378 从 launch.json 继承，语言共用地面键 | port.json 将中文地面键单独放置，宽度 420。英文和空中仍是 378 |

原工程里只有 16 和 17。18 在这份试玩副本中是新建的放置。两个查询分别说明继承和覆盖，不表示 16 改名为 18。对同一个 18 比较数值，请再试下方的第三份输入。

## 再看窗口

需要 Windows x64、64 位 Python、Direct3D 12 和一个空闲桌面。解压包含私有 .NET 10 运行时。使用支持逐文件版本记录的本地卷存放输出，例如此机系统盘。可以加 `--out C:/NovaRuns/check01`，每次给一个包外的新路径。

~~~powershell
python -I -B -S -X utf8 inspect_scene.py Starfall --show
python -I -B -S -X utf8 inspect_scene.py Starport --show
~~~

每份输入各打开一个短暂可见的预览窗口。程序只向自己启动的窗口发送定向消息，核对客户区像素和 GPU 读回，然后自动关闭。期间不要动键鼠。遮挡、用户输入、实例或版本变化都会中断验证。检查失败输出，在桌面空闲后用新目录重跑。若输出卷缺少 USN，请换到支持该功能的本地卷，或先使用无窗口的命令查源。

- `original/screen.png`、`edited/screen.png` 是客户区原尺寸图。星潮目标在 (340,126) 和 (360,414)，星港两次都在 (324,612)。
- `select/request.json` 和 `select/observation.json` 分别保存坐标、实例与已展示帧。外部 Agent 独立检查遮挡、来源层与运行值，见 `select/reply.json`。图像文件单独不能证明命中了哪个对象。
- `pixel/reply.json` 独立检查同一帧中对应像素的中心，`presented.pixel` 给出中心坐标、模型计算的贡献与 GPU 读回的真实 RGB。二者分别计算。若 `covered=false`，输入命中仍成立，但该实例对这个像素中心没有贡献。不能只凭输入点判断按钮可见。
- `client/observed.json` 记录输入、回执和图像摘要。开发预览的 `hostBound=false`。这些记录不代表游戏已受理业务操作。

## 自己改一个值

把下面任一份文件复制到**包外**。用文本编辑器改 18 号覆盖值，保存 UTF-8 JSON。星潮把 speed 的 80 改为 120，星港把 width 的 420 改为 400。不要编辑包内文件。

~~~powershell
$edit = New-Item -ItemType Directory -Path (Join-Path ([IO.Path]::GetTempPath()) ([guid]::NewGuid().ToString('N')))
Copy-Item -LiteralPath 'Examples/Starfall/project/Assets/hangar.json' -Destination $edit.FullName
Copy-Item -LiteralPath 'Examples/Starport/project/Assets/port.json' -Destination $edit.FullName
$edit.FullName
~~~

保存后在同一个 PowerShell 里运行。也可以去掉 `--show` 只查源。

~~~powershell
python -I -B -S -X utf8 inspect_scene.py Starfall --scene "$($edit.FullName)/hangar.json" --show
python -I -B -S -X utf8 inspect_scene.py Starport --scene "$($edit.FullName)/port.json" --show
~~~

看报告的 `edited` 和 `custom`。18 号的放置链不变，星潮的横坐标从 360 到 380，星港的按钮中心不变而宽度变窄。三份输入分别用新会话和同一份项目库。没有编译或导出步骤。示例只接收相对试玩版的一个整数差异，速度 0 至 1000 或宽度 1 至 540。

边界实验可以将宽度改为 1。在本预览的 432 × 720 客户区中，按钮宽度只有 0.4 像素。整数坐标 (324,612) 仍然命中，像素中心 (324.5,612.5) 已经在按钮外。应看到无贡献提示。

## 归档说明

`NovaAgent/` 保留接收的完整工具。`candidate3/` 从原托管 ZIP 逐字节选取 RuntimeSDK 与两份 preview 目录。已剔除发送端的绝对路径回执、历史证据和多余的导出档。上游 ZIP 的摘要见 `sample.json` 的 `matrixZip` 及 `agentZip`。`Examples/` 只有两份改后的源工程。`host/`、`driver/` 与 `runtime/` 是本示例的预览程序、验收驱动与运行时，独立于玩家包。请保留 `licenses/` 和运行时的许可文件。运行时会检查 `sample.json` 列出的全部文件。可用 `--pin` 另传发送方提供的清单 SHA-256。不要将报告或临时文件保存在包内。
