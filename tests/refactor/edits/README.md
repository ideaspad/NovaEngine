# RFEDIT-01 从画面定位局部覆盖

[TEST-011-11](../../../specs/011-refactor/spec.md) · [双卡约定](../../../specs/011-refactor/contracts/agent.md) · [放置链和求值顺序](../../../specs/011-refactor/data-model.md)

右卡按钮和剑图标共用一部分屏幕区域。预览项目把 UI 的按钮 17 显式绑定到 Scene 的放置 17。两个局部编号分属不同根，不能靠数字相等确定修改对象。

| 画面与坐标 | 实际命中与颜色 | 只读结论 |
| --- | --- | --- |
| 新采集 A，(680,258) | UI 按钮 17，红通道 255 | 绘制项 1017 对应右剑，默认不透明度 1。Scene 的放置 17 没有现成覆盖 |
| r08 第 1 帧，同坐标 | 与 A 图像相同 | 这是历史帧，保留来源，拒绝据此生成候选 |
| r08 第 33 帧 | 未完成提交与呈现 | 保留旧实例资料，不提供像素或候选 |
| r08 第 59 帧，同坐标 | 按钮 17，红通道 176 | 剑的覆盖为 0.5。按 8 位透明度计算，剑与按钮的贡献分别为 128/255 和 127/255 |
| 新采集 A，(720,270) | 仅按钮 17，红通道 96 | 未选到剑。不能从控件编号猜测剑的可写字段 |

选中右剑时，[静态分析](../../../tools/asset_baker/nova_baker/asset_impact.py)从十一份工程输入核对根 `c300000000000021`、放置链 `["17","4"]`、节点 `9`、组件 `11`、类型 `d100000000000001` 与字段号 `2`（`opacity`）。放置覆盖应位于 `assets/scene.json` 的 17 号放置，覆盖内的相对链为 `["4"]`。本例的剑模板只有一个直接引用点。展开后 Scene 内有两处，工程分组根共四处。对应右剑的完整放置只有一处，现场仍须单独核对存活实例数。

[查询工具](../../../tools/qa_cli/inspect_impact.py)给出的 `candidate` 仅说明在取证瞬间找到唯一的局部覆盖位置。新采集 A 和 r08 的预览宿主均已关闭，归档末帧也只能用于回看。所有报告都保持 `writesAuthorized=false`。后续提案需要在仍打开的预览上复核实例、帧与读集，不能用归档报告授权改写。

## 离线复验

从项目根使用 Python 3.11+。每个输出参数使用仓外新目录。下列 [Windows 预览记录](../../../specs/011-refactor/evidence/TASK-011-04.md)和新 A 采集的摘要分别来自各次运行时保存的清单。独立复跑时改用各自核准的 `summary.json` 摘要。

```powershell
$archive = "C:/NovaRFLoadDrive02/r08"
$archivePin = "67e1f774919d062c2ae78599e8119afdd54e6d1dadeadd9a72dfb3139ce15d02"
$current = "C:/NovaRFEdit01Live/r01"
$currentPin = "fd44752398cde04fbcc23b14fc4881cf5fa82c6c17b99b2af1a6ec33d2856ea2"
python -B -X utf8 tests/refactor/edits/run.py --archive $archive --archive-pin $archivePin --current $current --current-pin $currentPin --out $out
```

[入口](run.py)从 [observation.py](observation.py) 获取原始帧，重放核对命令、保存、布局、实际提交和完整读回。每个案例单独保存 `observation.json`、控制台输出和有效输入的 `inspection/report.json`。命令行退出码 0 表示可列候选，3 表示拒绝，2 表示输入无效。总报告 `summary.json` 记录输入摘要、工具版本、复跑命令和拒绝原因。入口执行前后核对两个原始工程及两个工作副本的路径、字节摘要和修改时间。

[接口反例](test_impact.py)只在内存改变前提，检查不可见的第二个实例、同值运行覆盖、字段权限收回、动态工厂、共享模板、错误读集、遮挡和错误字段等。它们不产生新的设备证据。可单独执行以下检查。

```powershell
python -B -X utf8 tests/refactor/edits/test_impact.py --current $current --current-pin $currentPin
$env:NOVA_REF_FRAME_ROOT = $archive
$env:NOVA_REF_FRAME_PIN = $archivePin
$env:NOVA_REF_LIVE_ROOT = $current
$env:NOVA_REF_LIVE_PIN = $currentPin
python -B tests/refactor/edits/test_observation.py -v
python -B tests/refactor/edits/test_current.py -v
```

## 重新采集 A

仅[采集脚本](current.py)需要设备。按[协作规程](../../../docs/engineering/COLLABORATION.md)登记 Windows-CoreCLR、Windows-D3D12、`device:gpu-10de-24c9`、`device:gpu-01`。在新的仓外目录使用已验证的 [RFLOAD-02 构建](../load/windows/README.md)及其 `report.json` 摘要，`$types` 指向对应的 RFTYPE-03 完整声明。

```powershell
python -B -X utf8 tests/refactor/edits/current.py --build $build --pin $buildPin --types $types --out $fresh
```

A 只执行打开、复核和关闭，无点击、无编辑。证据覆盖私有开发窗口单视口的 D3D12 读回。指针命中栈按该帧已核对的布局还原。源预览以工程摘要和实例代次标识版本，未发生发布包挂载。
