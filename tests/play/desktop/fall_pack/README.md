# 玩家版星潮从随包 A 到业务 B

[更新与恢复](../../../../specs/012-game/contracts/recovery.md) · [操作卡](../../flow/oracle/README.md) · [原玩家档](../../flow/player_fall/README.md) · [任务 PLROUND-02](../../../../specs/012-game/work.md)

从仓库根运行。先留存已安装 A 的封存收据，再取得与该安装相符的后制 B。核对本次 SDK 的 SHA-256 与独立取得的公钥。只提供公开 SPKI、原签发工具和已签发的业务候选，不需要私钥。使用 Windows x64 实机、原尺寸 960 × 540 客户区、D3D12 和空闲前台桌面。先独占预约 Windows-GPU 及仓外新目录，保留失败记录。外部输入、失焦、遮挡或错过时限会停止该批。

~~~powershell
$run = 'tests/play/desktop/fall_pack/run.py'
$env:NOVA_TEST_PLAYER_FOCUS = 'restore'
python -I -B -S -X utf8 $run --app $player --issuer $issuer --dotnet $dotnet --candidate $candidate --trust $publicKey --sdk-pin $sdkPin --out $out
if ($LASTEXITCODE) { throw 'player verification failed' }
python -I -B -S -X utf8 $run --verify $out --pin $reportPin
~~~

传入含 Starfall.exe 的原安装根、Nova.Issuer.dll、匹配的 .NET 主程序、含三件已签发文件的 B 目录。把首条命令输出的 report.json 摘要独立留作 $reportPin。两条命令都可传入 --oracle 指向已封存的两份输入，省略时从原独立判据重建并比对摘要。

[驱动](run.py)使用零参数玩家入口，向自己的前台客户区发送按下和松开消息，按正常游戏时钟打完每局。八份隔离的 LOCALAPPDATA 共开十二个进程。每次启动都复核主程序、宿主、应用身份、实际业务入口与模块摘要，采集首个有效帧健康回执、进程模块和端口观察、客户区画面及输入时序。

| 存档 | 操作 | 独立判定 |
| --- | --- | --- |
| legacy | A 在机库显示后暂存 B，最小化并恢复，打出 6 颗并领取。冷启 B 打出 8 颗再点 | 保留原来门槛 6、只到账一次、无新请求和重复反馈 |
| retry | 新档 B 打出 6 颗实点，重启后 8 颗再次申请，再冷启 8 颗 | 拒绝留存，下一次更换请求号到账一次，第三局仍是原两条记录 |
| retry 回退 | [临时独占读取](rollback.py)该私有存档中的已确认 B 模块，A 以 6 颗再打一次 | 证明 B 模块读取被拒且原件未变。第 4 代隔离 B，实际回到 A，保留上两条请求与唯一到账，画面为已领 |
| 其余六档 | A 的 5、7、8 与 B 的 5、7、8 分别从新档运行 | 两版 5 颗无按钮，A 7 颗可领、B 7 颗被拒，两版 8 颗都可领 |

[画面复算](battle.py)采用原八波路线。每次检查生命、护盾、位置、进度条、水晶、结算和下一次有效重试。旧操作卡的 owned 是反馈结束后的取样名，需按本次规则另验 OWNED 或 DENIED。反馈区域和账本分别判定。[存档复算](accounts.py)在机库、结算面板、点击后和重新出发时只读保留三份原始文件，按实际战果、版本和前史重算每个请求的条件、状态、余额及三个校验和。

[公共更新工具](../../flow/driver/update.py)在暂存后移走交付来源，核对就绪、首启确认和再次离线打开时保留的选择记录。该测试仅观察本机进程启动与退出期间的网络端点，不切断整机网络。故障强停与回退、其他目标平台、独立离线机器仍需分别验收。

无桌面运行的回归命令如下。可将 NOVA_STARFALL_PACK_A 设为保留的 S4 原始 fallPack01 目录以额外复算四条 A 航线。

~~~powershell
python -I -B -S -X utf8 -m unittest discover -s tests/play/desktop/fall_pack -p "test_*.py" -v
~~~
