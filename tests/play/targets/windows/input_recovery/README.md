# PLPORT-01　按住时最小化、恢复与 Esc 退出

从仓库根运行。使用 Windows x64、Python 3.11+、[已封存的正式 A 与后制 B](../../../desktop/updated_routes/README.md)、原操作卡和交接时独立记录的 public.json 摘要。先独占登记前台、GPU 与全新仓外输出目录。两作依次取 `fall_pack`、`fall_play`、`port_pack`、`port_play`，每路分别取 `A`、`B`，每格换新目录。play 为零参数开发档。运行期间保持桌面可见，不操作其他窗口。

~~~powershell
$dir = 'tests/play/targets/windows/input_recovery'
$route = 'fall_pack'
$version = 'A'
$common = @('--public-pin', $publicPin, '--oracle', $cards, '--route', $route, '--version', $version, '--out', $out)
python -I -B -S -X utf8 "$dir/run.py" live --exclusive-desktop --public $public @common
~~~

成功时 live 已复读原件。独立保管末行 JSON 的 pin，作为 `$reportPin`。在原目录执行下面的回放和轻量检查，均不启动应用。回放使用原卡、封存清单副本和本次采集的图片，无需重新签发。

~~~powershell
python -I -B -S -O -X utf8 "$dir/run.py" replay --pin $reportPin @common
python -I -B -S -X utf8 -m unittest discover -s $dir -v
~~~

## 检查范围

1. 每格使用独立账户和两次零参数启动。沿用[冷启验收](../../../desktop/boot_times/README.md)的安装摘要、模块与进程观察。B 仅在该账户暂存一次，首进程和重开进程分别核对第 2、3 代健康回执，跨进程比对已确认的选槽记录。
2. 使用[玩家窗口](../../../flow/player/README.md)的定向 Win32 输入。只向本次自有且在前台的窗口发消息。左键按住星潮机库出击或星港地面起飞，确认实际捕获和按压画面。最小化后确认失焦，至少停留 0.8 秒。恢复后核对捕获清除、按钮复位，再投递原松开，画面仍须停在原界面。每次采图后复查所属进程、窗口、客户区原点和尺寸、窗口 DPI 与捕获状态。
3. 完整新按压和松开各一次。星潮复核出击文字下移 3 像素，随后核对初始飞船、生命、护盾、结晶及两次进度。星港复核按压按钮，随后核对两次空中按钮、高度、机体与双侧喷焰。两次启动分别核对 7 张和 4 张客户区图。次数按完整输入边与可见状态转换判定，不读取游戏内部操作计数。
4. 首进程检查退出前的模块后定向投递一次 Esc 键按下，限时等待正常退出。强停、改用关闭消息补救或错误输出均不通过。沿用同一账户，确认新进程初始画面和完整新点击，再由原驱动通过 WM_CLOSE 正常关闭。

回放先核对 report.json 摘要和原件清单，再核对版本、时序、输入、捕获与逐幅画面。失败目录留样，不重复使用。本项只能说明 Win32 消息路径、当前屏幕和实际采集到的恢复画面，不能证明物理键鼠、跨屏 DPI 变化、恢复后首个硬件呈现帧或设备丢失自动恢复。
