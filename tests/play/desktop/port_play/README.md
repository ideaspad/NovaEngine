# 星港开发档在固定宿主上从 A 更新至 B

[原安装与封存证据](../../../../specs/012-game/evidence/TASK-012-12.md) · [降落判据](../../../../specs/012-game/contracts/game.md#descent) · [更新和恢复](../../../../specs/012-game/contracts/recovery.md) · [原有 A 操作卡](../../flow/flights_port/README.md)

PLROUND-02 使用同一份 Windows x64 星港开发档、一份仓外用户档和一组已在封存后另行签发的 B 文件。签发者另行交接 SDK 清单摘要、受信公钥和业务清单摘要。安装目录和原候选只读。驱动仅使用公开的 verify 与 stage 命令。不要把签发材料交给测试者。

故障恢复实验另行调用 [port_check.py](port_check.py) 的 `drive(client, "D", case="quick")` 和 `audit(folder, ("D", module_sha256, manifest_sha256), case="quick")`。新签修正版 D 沿用 B 的地面换语解锁规则。启动记录和首帧健康回执都须匹配 D 及其两个摘要。操作卡只接受 A、B、D，以下五窗口采集仍限定 A 和 B。

## 先核对输入

在仓库根执行。准备 Python 3.11+、同版 .NET 10 和 Nova.Issuer.dll。将 $app 指向含 Starport.exe 的开发档，$candidate 指向只含 Game.Business.dll、manifest.json 和 manifest.sig 的 B 目录。$trust 是独立留存的 Base64 SPKI 公钥，$sdkPin 是同一 SDK 清单的小写 SHA-256。先检查交付摘要，不能把待测文件自己报出的身份当作批准依据。

~~~powershell
$tool = 'tests/play/desktop/port_play'
python -I -B -S -X utf8 -m unittest discover -s $tool -p 'test_*.py'
if ((Get-FileHash -LiteralPath "$candidate/manifest.json" -Algorithm SHA256).Hash -ne $candidatePin) { throw 'B manifest mismatch' }
~~~

## 串行采集

持有 Windows-GPU 时段的负责人指定一个尚不存在的仓外 $out，给录像、用户档和原始回执预留约 2 GB。需有无遮挡的 540 × 900 客户区。运行期间不要操作桌面。窗口只接收发给本次测试进程的定向消息，逻辑画布为 1080 × 1800。最后一条命令可以在无游戏、无显卡的 Windows 复核机上单独运行，$pin 来自首次成功采集的输出。

~~~powershell
python -I -B -S -X utf8 "$tool/run.py" --app $app --candidate $candidate --dotnet $dotnet --issuer $issuer --sdk-pin $sdkPin --trust $trust --out $out
if ($LASTEXITCODE) { throw 'Save the failure directory before retrying' }
python -I -B -S -X utf8 "$tool/run.py" --verify $out --pin $pin
~~~

| 窗口 | 必须看到的事实 |
| --- | --- |
| control | A 首降后换语只换语言，再飞和第二次落地后直接再飞均成功 |
| stage | A 升至高空后暂存 B，移开交付源。当前窗口仍可在首降后直接起飞 |
| candidate | 同一用户档，新进程首次尝试 B。首帧确认生效。下降 400 毫秒时换语，100 毫秒后才落稳。右键实际触发拒绝，左键上方显示“切换”。挂起恢复后迟到的释放无效，仍需换语。地面换语后不自动起飞，第二次落地后可直接再飞 |
| offline | 从已确认 B 启动，下降至 400 毫秒时反向，真正落稳后拒绝升空并显示 SWITCH。按住语言键，在尚未松开时强停本次测试的子进程 |
| restart | 同档重开，首飞正常。第一次落稳后补发无匹配按下的旧释放，仍需本局地面换语。复测解锁及第二次着陆 |

[回放](port_record.py)核对窗口事件、业务决定、控制代次、首次展示回执、真实进程、按键前后原图与绘制提交。按[轨迹和喷焰](port_check.py)独立计算高度、悬浮、粒子数量和喷口位置。拒绝时必须有空请求的 ground_switch_required 决定，最后一次成功飞行请求保留。按原“切换”和 SWITCH 的字形网格逐格核对可见像素，GPU 图逐字节投影回客户区。四个正常窗口和一个强停窗口分别检查退出方式。

首次选 B 时核对[选择记录](../../flow/driver/update.py)的就绪、尝试和确认三代及健康回执的尝试号。后续选择保留同槽、同摘要和同一确认代。交付源已移开，进程端点只在每局首尾各取样一次。挂起使用宿主处理 WM_KILLFOCUS 的 Suspend 路径。本项不更改网络设置，未验证物理断网、整机休眠、玩家档、设备断电或跨机运行。补显故障和确认中止另测。复算只认首次交接的报告摘要。失败后保留首个异常、原始日志和已录画面，换新目录重跑。
