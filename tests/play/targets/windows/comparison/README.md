# Windows 双游戏分轮对照

[PLPORT-01 的分端条件](../../../../../specs/012-game/contracts/targets.md) · [计时与缺测](../../../../../specs/012-game/data-model.md#cost) · [单轮统计](../../../desktop/soak_metrics/README.md)

在原接收目录用[冷启驱动](../../../desktop/boot_times/README.md)与[连续运行驱动](../../../desktop/soak/README.md)分别执行 replay，或用下文的 `--replay` 逐份调用这两个驱动的离线复验入口。缩放直显路径按原运行提供同批图像和构建依据。保留失败和重测记录。默认聚合只核对报告和原件清单，未复判图片。两种模式均不启动游戏或访问 GPU。

## 输入

每批只用一个经交接核对的 public.json 摘要。每个 report.json 单独登记由原驱动交付的 SHA-256。路径可为绝对路径或相对索引文件所在目录。把索引放在所有单轮目录外，UTF-8 无 BOM。例中摘要为占位文字。

~~~json
{
  "publicPin": "同批 public.json 的 64 位小写十六进制摘要",
  "reports": [
    {"report": "fall_pack-A-boot/report.json", "pin": "冷启原报告摘要"},
    {"report": "fall_pack-A-budget1/report.json", "pin": "短测第一份原报告摘要"}
  ],
  "uncovered": ["本批未接入物理手柄"]
}
~~~

- 由原报告识别 fall_pack、port_pack、fall_play、port_play，分别取 A 和 B。每组一份 20 次冷启，三份预热 30 秒再测 120 秒的 budget，一份 1800 秒 soak，合计 40 份。索引中的先后顺序决定短测轮次。不将 B 首次确认计入冷启 20 次。
- 完整组缺件时默认拒绝。加 `--partial` 可先查缺口，仍须保证每份输入完整。可选 uncovered 是手工登记的一行一条缺口，仅供阅读。失败组不进入成功分布，应在这里列出原始运行号和失败位置。
- 原件目录增删、摘要错配、混批、业务代次错误、同一报告重复入表、进程捕获 UTC 区间重叠、烟测或诊断宿主混入、计时和覆盖不一致都会中止。系统校时导致重叠时保留该批原件，另核时间源。不要直接修改原报告。

## 生成与复算

在仓库根使用 Python 3.11+。令 $index 指向上述清单，$out 为不在原件目录内的全新仓外目录。只看缺口时在生成与复算两条命令上均追加 `--partial`。

~~~powershell
$tool = 'tests/play/targets/windows/comparison'
python -I -B -S -X utf8 "$tool/aggregate.py" --index $index --out $out
if ($LASTEXITCODE) { throw '请核对原始记录与覆盖范围' }
~~~

单独保存终端打印的 comparisonPin，再交给复核人作为 $comparisonPin。复核只读。单测在系统临时目录内构建小型合成样例，未使用真实游戏记录作为测试成绩。

~~~powershell
python -I -B -S -O -X utf8 "$tool/aggregate.py" --index $index --out $out --verify-pin $comparisonPin
python -I -B -S -X utf8 -m unittest discover -s $tool -v
~~~

## 按索引逐份回放

交接时另存索引文件的 SHA-256。可用 `--index-pin` 在读入任何报告前核对索引原始字节。下列命令在已有汇总上做完整复验。要从头生成，改用新目录并去掉 `--verify-pin` 及其值。缺组仍须显式使用 `--partial`。

~~~powershell
$inputs = @(
    '--index', $index, '--index-pin', $indexPin, '--out', $out,
    '--replay', '--oracle', $cards,
    '--visible-pack', $packBuild, $packPixels,
    '--visible-preview', $previewBuild, $previewPixels
)
python -I -B -S -O -X utf8 "$tool/aggregate.py" @inputs --verify-pin $comparisonPin
~~~

每份报告经摘要、批次、清单与统计口径检查后，按索引顺序串行复验。冷启只需原件，连续运行另需原冻结卡目录。星港两档的参数分别指向构建和像素证据目录，对应摘要从已核对的报告中取得。原来没有可见链证据的记录不会因提供了这些目录而获得新的显示值。各驱动只接收 replay 参数。驱动失败、回执摘要或路线不符均停止，保留错误路径，不生成部分通过的全批汇总。成功时终端回执中的 `replayed` 为本次实际复验的报告份数。

## 如何阅读

- comparison.md 列出 8 组覆盖、冷启、短测三轮中位数、逐轮资源和帧间隔。comparison.json 保留索引和表格摘要、原报告摘要、冷启全部 20 次原值、各轮全窗和前台统计、缺口、对应版本和观察条件。completeMatrix 仅代表文件齐备。
- 冷启到首个正确输入反馈，系统缓存沿用原记录。分位数按最近秩，20 次的 P99 与最大值相同。B 冷启来自已确认的版本，连续运行的 B 含首次验证过程，两组分别解读。
- 同一路线分档比较 A 与 B。view 比较画布、客户区、缩放、DPI、时钟、输入和采图方式。actionsPin 比较动作、顺序与逻辑坐标，冷启允许匹配前取图次数不同。windowActionsPin 只计入起点落在固定窗口内的动作。workload 比较整轮局数、点击、取图、恢复数。另查板卡、输出采样、可见链依据和缓存口径。缺组时不判断可比性。动作匹配也不能证明设备相同、每帧负载相等或系统负载一致，需另审[现场快照](../environment/README.md)和预登记。
- 同组短测三轮条件一致且指标都有值时才汇总各轮指标的最低、中位、最高值。各轮 P99 的中位数不代表合并所有帧后的 P99。跨 A/B 条件不同保留各自成绩，不能据此断言性能提升。
- presentCall 是调用间隔，osDisplay 是有可见路径证据的系统显示间隔，output 是输出更新。物理扫描时间留空。空项和观测缺口不会补帧。板卡温度含其他进程影响，峰值工作集和提交量覆盖进程全程。采样间隔内 GC 暂停为累计值。没有自动发布阈值，分端与独立复核仍须单列。

## 星港缩放窗口

port_pack 和 port_play 各自使用[同档可见链复验](../../../desktop/display_timing/README.md)的构建及像素摘要。两档均核对 1080×1800 画布、540×900 客户区、原安装 A、实际执行的 A 或 B、零参数进程、加载模块和独立的三帧像素结果。零参数开发档还要核对 NovaDirectPreview.dll 与 NovaSurface.dll 的摘要。玩家档像素证据不能替代开发档。保留没有可见链依据的历史记录，原本缺少的 osDisplay 继续留空。缩放窗口在缺少同档依据时填入 osDisplay 会被拒绝。输出更新仍单列，像素结果不能证明物理显示时刻。
