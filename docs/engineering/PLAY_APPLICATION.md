# 正式工程、业务更新与 Agent 结果复验

[双游戏入口](../../games/README.md) · [构建与签发](../../sdk/packaging/application/build/README.md) · [完整复跑](../../tests/play/flow/endtoend/README.md) · [应用契约](../../specs/012-game/contracts/application.md) · [计划](../../specs/012-game/plan.md)

[本机双工程实玩](../../specs/012-game/evidence/TASK-012-08.md) · [Agent 查询原件](../../specs/012-game/evidence/TASK-012-09.md) · [四档清单和外部收据摘要](../../specs/012-game/evidence/TASK-012-12.md)

[同一安装的 A01 与 B02](#在同一安装上更新业务)使用独立收件包。只看原 S4 随包业务 A 时可直接打开 `E:/NovaS4-1dc/Delivery/Nova-Desktop-A/Start.html`。迁移时取同级目录外的 `Nova-Desktop-A.zip`，先对照[独立摘要和验证命令](../../specs/012-game/evidence/TASK-012-12.md)，在新目录解包。打开页面可以看玩家画面和逐项历史结果，完全离线。验收机原目录留作基准，开发和试玩请另取副本。

## 先选一次要做的事

| 目的 | 取用 | 判断是否成功 |
| --- | --- | --- |
| 实玩 | 单款游戏的 `*-pack-win-x64.zip` | 解压后零参数启动游戏。关闭程序再打开，验证星潮同档权益、星港新局状态 |
| 调整资源 | 单款游戏的 `*-preview-win-x64.zip` 的工作副本 | 改副本中的 JSON 或 PNG，按 F5。核对画面和操作。坏输入保留上一次有效展示 |
| 改代码、类型或声明 | [应用 SDK](../../sdk/packaging/application/kit/GUIDE.md) 和一款完整源包 | 从该项目单独生成开发和玩家档。记录清单、编译集合、签发身份及新输出 |
| 从一次点击追到业务结果 | 两款开发档、[Agent 工具](../../tests/play/session/application/README.md)和独立见证 | 用按下前的画面、释放帧、业务受理、独立记录与展示回执交叉检查。重查不重复发起操作 |
| 收到一套已封存交付 | 四份原 ZIP、[封存收据和验证器](../../tools/cli/verify/seal/README.md)、已独立记录的摘要 | 用 check 校验各档制品、签章和画面。历史查询另用[小型复核包](../../tests/play/session/application/ARCHIVE.md)复算 |

本批面向本机 Windows x64、D3D12 和私有 CoreCLR。运行已打包游戏需要 Windows 图形桌面、D3D12 驱动和 x64 VC++ 运行库。构建需要 Python 3.11+、.NET SDK 10.0.405、配套 10.0.16。签发根只用于本地试验，私件不随包。每档解压到自己的空目录。保管原 ZIP 和收据，另取副本做调试，文件夹同名不能合并解压。

## 用玩家实际操作核对随包 A

**[星潮](../../games/Starfall/Application/README.md)**　从机库点 LAUNCH，左右半屏换道。每三秒选一道，水晶在每波第 2 秒与飞船相遇。稳定路线从第 0 秒开始。按[操作卡](../../specs/012-game/contracts/game.md)分别验证。

| 八波选道 | 晶数 | 预期 |
| --- | --- | --- |
| LRLRLLRL | 5 | 存活到 25 秒仍失败，无领取按钮 |
| LRLRLRRL | 6 | 2 命，950 分，可领取 |
| LRLRLRLL | 7 | 3 命，1050 分，可领取 |
| LRLRLRLR | 8 | 3 命，1200 分，可领取 |
| RLRLRLRL | 0 | 连续失误，第 11 秒提前结束 |

胜利后点 CLAIM，独立核对本地模拟账本从 0 变 1、OWNED 和一次星光。星光消散不改变权益。重开同档胜局不再发放。需要验证多个首次领取时使用独立存档，不要删除已有进度。磁盘忙时领取需要等待持久化，观察反馈以首次成功展示为起点。CHECK 只查已有请求。本机试验没有真实账户或奖励。

**[星港](../../games/Starport/Application/README.md)**　点击左侧按钮切换中英文，点击右侧按钮起飞和降落。下降过程中，右侧按钮可能已经写着“升空”。看火箭回到原位、尾焰消散，再直接点升空。另开新局验证下降中反向、按住后失焦与另一实例互不影响。开发会话能逐步量高度和粒子。玩家档用外部实窗和采集时刻复核。

## 在同一安装上更新业务

按[独立收件手册](../../tools/cli/verify/round/delivery/GUIDE.md)使用 `E:/NovaP0-Delivery-b02/release01/`。该目录仅含两个 A 玩家包、两个 B 业务包和接收工具。原 S4 和 A01 来自不同的试验签发身份，不能互换。不要把整个试验工作区交给接收者。

1. 交接人独立保管同级 `release01.json`，SHA-256 为 `24c14968a2b8a55a85d7fb2e0085394daf816ad85aa7d9b709ea0e4a5d0418f6`。收据的 SHA-256 为 `d6b5670e5723c809e240d01f1e9ed6911db79057234d17fb1693c2e5004f4084`。该清单的 files 节点按 ZIP 原字节验收，manifestPins 节点用于 B 内的业务清单。这两个摘要用途不同。
2. 先给工具和所选 A。工具包 `Nova-Update-Tools.zip` 的 SHA-256 为 `c5cc153863f138350ca9c3cc253c685341f0a5012f4d1926a7d7f59a42ea7703`。接收端需 Python 3.11+、x64 dotnet 与 Microsoft.NETCore.App 10.0.16。依手册用全新目录 install，再用 play 开 A。工具为该进程指定独立存档，始终用相同目录复验。
3. 取得 A 的业务画面后再交付对应 B。用 check 和 stage 暂存，同进程继续操作，完整退出再重开两次。每轮核对原安装仍为 A，冷启运行版为 B，代次分别为 2 和 3。保留每次的原始输出和失败样本。星潮 B 与先导版清单相同但签章不同，本批 `Starfall-B.zip` SHA-256 必须为 `fcf5f9f06942547d34565ced698aa41f40e9d7f05b7eda8f89d49b6f6e248f08`。
4. 用未领取的星潮存档，六颗或七颗胜局点击领取应显示 DENIED，八颗可领一次。若已在 A 领取，换版后仍保留原权益。星港的空中与下降中换语都不能提前解锁。首次真正落稳后，直接起飞被拒，地面换语后还要再点起飞。同局第二次落稳后直接起飞。

[更新构建](../../tools/cli/verify/round/README.md)只面向制作方。[分层恢复与逐窗证据](../../specs/012-game/evidence/TASK-012-12.md)列出错包、写败、迟到确认、D 回 B 再回 A、受控强停和另一款游戏的对照。本机独立新目录已验证六次收件启动。接收者可另取[六窗复验工具](../../tests/play/desktop/receipt/README.md)，用 verify 和 prepare 检查五包及两份独立安装。新版工具已按原始报告重放，还需现场执行 live。补验物理断网时由独立现场人员记录机器、网络状态、原件摘要和实际输入，保留首次分歧及恢复记录。

## 交给游戏团队

1. 先按 [SDK 手册](../../sdk/packaging/application/kit/GUIDE.md)完整性检查，按[构建手册](../../sdk/packaging/application/build/README.md)初始化自己的本地签发身份。已持有身份时直接复用。生成新身份无法接续旧安装。
2. 源包解压后指向含 `nova.project.json` 的游戏根。游戏自己的 `Application/Business.csproj` 编入原有 Scripts 和应用声明中各业务目录。新增文件由声明和编译清单共同检查。入口是 `Project.Game`。项目持有内容、规则、存档和反馈。宿主只负责窗口、输入、运行时、选版与装载、展示和开发态证据。
3. 普通字段和 PNG 在已解压开发副本中重读，正式源包中的对应 JSON 位于 `Application/Project/Assets/`。请把决定保留的修改带回自己的源工程。改 C#、类型、公开声明或交付包须重新构建。构建不会直接改动旧安装。
4. 在 `%LOCALAPPDATA%/Nova/<项目小写名>/<preview 或 pack>/` 下保留本用户记录。同项目同档的不同副本会看到同一用户档。验证时只对启动的子进程指定隔离的用户目录。按 Esc 或关闭窗口完整退出。

## 交给 Agent

默认只读。工程声明中驱动、写源、构建、发布分别授权。批准一次改值不能授予发布权。按[受限编辑](../../tests/play/flow/reload/README.md)复核点击前源对象、读写集、批准凭据、重读和反向事务。源版本检查需要支持逐文件 USN 的卷，缺失时明确拒绝。离线复算历史回复只依赖留存材料。

按[业务验收](../../tests/play/session/results/README.md)绑定应用清单、宿主、工程版本、实例、展示版本、会话号和操作序号。由独立检查器从完整录制与原始业务记录计算见证摘要。把摘要和待核对剪辑分开交接。换版后查询旧决定须带原会话号，不能从当前窗口补拍旧动作。只允许原读回失败且仍是当前命令时用原绘制命令补图，不触发第二次点击。

| 返回 | 可以得出的结论 |
| --- | --- |
| `occurred` | 同次受理和独立结果已核对。重复查询仍可能指向同一请求 |
| `not_occurred` | 可证实的拒绝，或独立记录推翻成功声明 |
| `insufficient` | 缺记录、超限、材料错误或已过期。保留现场，查原操作，不能据此重试领取 |

[首件 SDK](PLAY_SDK.md)的开发断点、[独立场景演示](PLAY_RUNTIME.md)的固定反馈、正式工程的真实点击和封存各自保留原始判据。异机离线复验仍使用原交接。移动端和渠道分别按[目标矩阵](../../specs/012-game/contracts/targets.md)验收。
