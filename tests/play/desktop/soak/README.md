# Windows 双游戏连续实玩与回放

[run.py](run.py) 使用独占前台和独立存档，按[同批交接单](../updated_routes/README.md)校验玩家或开发档。A 直接启动，B 先暂存并核对选择记录和首次启动确认。游戏进程不带参数。两档均使用[星潮](../soak_fall/README.md)或[星港](../soak_port/README.md)的真实输入与画面复核。

在仓库根用 Windows x64 和 Python 3.11+ 执行。准备同批 `public.json` 及独立取得的摘要、[冻结卡](../../flow/oracle/README.md)、[PresentMon](../display_timing/README.md)、[运行时读数工具](../runtime_counters/README.md)和仓外全新目录。受控窗口外出现输入、失焦或遮挡时保留失败目录。每次重试换新目录。

~~~powershell
$run = 'tests/play/desktop/soak/run.py'
python -I -B -S -X utf8 $run live --public $public --pin $publicPin --oracle $cards --out $out --route fall_pack --version B --window smoke --presentmon $presentmon --reader $reader --exclusive-desktop
python -I -B -S -X utf8 $run replay --out $out --pin $reportPin --oracle $cards
~~~

- `--route` 取 `fall_pack`、`port_pack`、`fall_play` 或 `port_play`，后两项为零参数开发档。每次只取 `A` 或 `B`。
- `smoke` 设 15 秒起点检查，`budget` 预热 30 秒后计 120 秒，`soak` 计 1800 秒。到点后完成末局并保留尾图。实际过程时间、固定统计窗、前台与主动暂停分别记录。每轮独立保存。
- 星港可附加 `--output` 记录[系统输出更新元数据](../output_timing/README.md)。缩放链默认不将 Present 计为可见显示。缺测、丢帧和观察间隙需按[统计口径](../soak_metrics/README.md)复核。
- 已切换到可见缩放窗口的星港版本可在录制和复算时同时附加 `--visible-build $build --build-pin $buildPin --pixels $pixels --pixels-pin $pixelsPin`。使用封存 A 对应的构建目录、[真实像素对照](../scaled_player/README.md)目录和两份独立摘要。A 和 B 均核对安装、实际业务、加载模块及系统显示时间。玩家包与零参数开发档分别提供各自的证据。诊断档不能借用此证明。报告只记录摘要，回放路径由复核方提供。缺少证据的旧报告仍按原口径回读。
- 发行档短测可显式传 `--probe` 和 `--probe-pin` 使用[详细诊断版](../performance/README.md)。该记录使用独立身份，不计入正式制品长稳。
- 回放只读取证据与冻结卡。使用交接方独立提供的 `report.json` 摘要。成功代表本轮原件、动作、画面和计量区间复算一致。性能门槛、跨轮可比性、真机异地与物理断网另行验收。
- 实玩中断后仍按逆序结束输出观测和 PresentMon。若结束观测时又因无效录制报错，主异常保留中断原因，附注列出各观测器错误。仅在结束观测时失败也不能计入通过组。排查旧记录时请同时检查原始错误栈和 `play/capture.json` 的 `error`。
