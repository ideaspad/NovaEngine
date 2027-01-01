# PLROUND-02　双游戏同一用户目录的单作更新

对应[更新与恢复第 4 项](../../../../specs/012-game/contracts/recovery.md)，复用[星潮](../fall_play/README.md)、[星港](../port_play/README.md)的实玩和逐帧复核。错误候选、项目依赖、回执与映像互换由[交叉复核](../cross/README.md)另验。

## 范围与顺序

同一台 Windows 机器上的两个独立 preview 安装保持 A。每组从一个空目录开始，四次启动都将同一路径传给游戏进程的 `LOCALAPPDATA`，进程完全退出才开下一窗。两组的目录彼此独立，不修改系统设置或真实用户存档。

| 只更新 | 先运行另一作 A | 目标 A 中途暂存 | 目标冷启 B | 重开另一作 A |
| --- | --- | --- | --- | --- |
| 星潮 | 星港地面切中文、起飞、空中切换、首降后直接再飞 | 大厅首帧后暂存，5 颗失败 | 6 颗胜利，点领取被拒绝，余额 0 | 星港首降后仍直接再飞，同一组动作和五处画面对齐 |
| 星港 | 星潮 6 颗胜利，实点领取，余额 1 | 飞行中暂存，首降仍直接再飞 | 首降直接再飞被拒绝，出现「切换」，落地切换后须再次点起飞 | 星潮再以 6 颗获胜，原已领仍生效，再点无新增请求 |

每窗保存输入、宿主应答、进程观察、设备回执、画面与首帧健康记录。每次退出后按操作结果推导 `Nova/<游戏>/preview` 下全部文件的摘要，与两个游戏实际文件对照，将两份存档一同保存在该步的 `stores/`。另一作首次与再次启动之间只允许其健康序号推进并新增回执，旧回执、选择目录及星潮三份账本文件须完整保留。目标的第 1、2、3 代选择分别绑定暂存、冷启尝试号和首帧确认。最后再查两组最终目录，运行前后核对两份完整安装及原 B 候选。

## 运行与复验

先登记独占 Windows 图形资源，保证被动窗口可完整显示。需同批公开交接的 `public.json`、同目录 `matrix.json` 及可访问的 A 封存收据、两份 preview 安装、B 三件套、.NET 和公开 Issuer。公开清单需给出 `matrixPin`、`receipt`、`receiptPin`、`sealUtc`、`sdkPin`、`trust`、`trustPin`、`dotnet`、`issuer`。矩阵沿用[交叉复核的字段](../cross/README.md)，这里直接建立新档。独立保存公开清单和运行结束时报告的 SHA-256。输出目录必须在仓外且尚未创建。

~~~powershell
$tool = 'tests/play/desktop/isolation/run.py'
python -I -B -S -X utf8 $tool --public $public --pin $publicPin --out $new
python -I -B -S -X utf8 $tool --out $new --verify $reportPin
python -B -m unittest discover -s tests/play/desktop/isolation -p "test_*.py"
~~~

第二条命令使用归档中的公开清单、矩阵、封存收据、候选交付副本及每个窗口的记录，从同版仓库重新推算报告。复验与单测不启动游戏或调用 Issuer。失败时保留现场，另用新目录重跑。此组仅覆盖 Windows preview 和本地模拟结算，进程端口采样不能证明设备物理断网。
