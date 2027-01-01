# 星港玩家档的独立业务更新

[PLROUND-02](../../../../specs/012-game/work.md) · [冷启动与恢复](../../../../specs/012-game/contracts/recovery.md) · [首次封存](../../../../specs/012-game/evidence/TASK-012-12.md) · [玩家窗口检查](../../flow/player_port/README.md)

## 操作前

使用 Windows x64、D3D12、Python 3.11+ 和本批 .NET 10。先预约前台桌面，运行时留出连续时间，不操作其他窗口。应用只以原有的零参数玩家入口运行。测试使用定向 Win32 消息，采集实际客户区图像，不开放开发会话。

取本批封存的 1080 × 1800 星港玩家档，独立复核安装后，才单独制作 B。将已验的 A 应用目录和包含业务程序集、清单及签名的 B 目录分别赋给 `$app` 与 `$candidate`。`$issuer` 是已建好的 Nova.Issuer.dll，`$dotnet` 是 .NET 主程序。按本批独立交接的收据提供公开 SPKI Base64 `$trust`、公钥原字节 SHA-256 `$trustPin`、星港玩家档的 A 清单 SHA-256 `$manifestPin` 和 SDK 清单 SHA-256 `$sdkPin`。切勿从待验候选自行采信。`$out` 指向新的仓外路径。不要传入签发私件。

~~~powershell
$case = 'tests/play/desktop/port_pack'
$env:NOVA_TEST_PLAYER_FOCUS = 'restore'
python -I -B -S -X utf8 "$case/run.py" --app $app --candidate $candidate --dotnet $dotnet --issuer $issuer --trust $trust --sdk-pin $sdkPin --manifest-pin $manifestPin --trust-pin $trustPin --out $out
if ($LASTEXITCODE) { throw 'Starport player capture failed' }
~~~

正式签发器仅以 verify 与 stage 方式调用。每次试验有自己的存档根。第二个窗口采集首张地面画面后才暂存 B，临时交付目录随即移走，保存到同级的 delivery-retained。每次启动都复查宿主、启动身份、实际加载的业务回执、签名、已选版本和运行期模块采样。退出后按同一份选择日志核对后续进程。

## 六次启动怎样判断

| 进程 | 核对内容 |
| --- | --- |
| baseline | 未暂存 B 的 A，首次落稳后换语。核对两张图像，确认只换语而没有自动起飞，再实点右键起飞 |
| staged | A 运行中暂存 B，最小化并恢复。换语、起飞、下降和末段换语后，连续两幅画面确认落稳，直接再飞 |
| cold | 冷启 B，首次落稳后按下再松开右键。核对按下态、中文切换提示和停留地面。最小化恢复后再次尝试仍受限。地面换语后保持不动，实点才升空，第二次落稳后可直接升空 |
| reverse | 已确认 B，重开后在首次下降末段点右键，保持仍可反向的对照 |
| interrupted | 已确认 B，在空中及下降中段换语。首次落稳后尝试直接起飞，核对英文 SWITCH 提示和火箭仍在地面的画面。只终止本次启动且已核实的玩家子进程 |
| reopen | 用同一安装和存档重开，首飞正常，首次落稳仍需地面切语，随后的第二次落稳不再受限 |

对比舷窗、红白船体、中央喷焰、两侧火星和独立留存的双语按钮图。提示格逐格采样，核对随包 A 中 SWITCH 和切换两幅点阵的前景掩码与背景。提示不能单独证明升空或解锁。按帧保留实测坐标、按键时间、图像和完整性摘要。

末段换语与反向使用相同的墙钟计划。降落键松开 350 毫秒后按下目标按钮，保持 40 毫秒，给窗口派发留出时间。实测两次松开间隔仍须符合原玩家档 390 至 460 毫秒的窗口。若按下与松开跨过落稳帧，旧按下可能已经失效。即使间隔合格，未观察到实际换语或反向也判失败。精确的四个 100 毫秒模拟步另由受控运行验收。

## 复算与反例

保留整个输出目录，另存首次成功时返回的 `pin`。使用该摘要复算已记录的结果，无需当前安装、签发工具或运行中的游戏。异路径复算可复制 `inputs.json`、`report.json`、完整 `records` 目录，以及六个窗口目录中的图像、JSON 和日志。复算时也可传入独立交接的两个摘要。手工换过相邻候选、画面或日志的副本应拒绝。任一实测出错后保留目录，排障后另起一次运行。

~~~powershell
python -I -B -S -X utf8 "$case/run.py" --verify $out --pin $pin --manifest-pin $manifestPin --trust-pin $trustPin
python -I -B -S -X utf8 -m unittest discover -s $case -p 'test_*.py'
~~~

玩家进程没有获得交付目录参数。启动和关闭时分别检查网络端点，暂存源移走后从同一存档重开。上述记录不证明整机物理断网、进程全程网络审计、移动端行为或异机验收。
