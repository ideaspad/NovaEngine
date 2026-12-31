# 窗口暂时不可用时如何继续试玩

[普通启动的实测和限制](../../../../specs/011-refactor/evidence/TASK-011-14.md#普通启动首帧未呈现) · [可编辑的 C# 工程](../sourcekit/README.md) · [重开练习](../reopen/README.md)

打开 Windows 版星辉商店后，若控制台显示“等待窗口恢复”，可先恢复最小化的窗口并等待显示。等待时按 Esc 或关闭窗口可以正常退出。恢复后再执行点击、F5 或 F6。等待前按下、恢复后松开不会领到卡片。已经领到的卡片不会重复发放。F6 候选尚未显示时再次改动文件，本次候选失效，保留原局。可修好文件后重新按 F6。

## 一帧如何判定

| 发生了什么 | Counter 状态 | 下一步 |
| --- | --- | --- |
| 已显示 | 0，Submitted 和 Presented 都为 1 | 发布输入命中图，结算这次绘制 |
| DXGI 明确报告遮挡 | 5，Submitted 为 1，Presented 为 0 | 原提交已消耗序号。保留本次命令和候选纹理，用新序号再次提交 |
| 可见窗口已最小化，尚未提交 | 6，Submitted 和 Presented 都为 0 | 保留本次命令。帧号、完成标识等均为零，不消耗序号 |
| 未分类的呈现失败 | 4，已提交但未呈现 | 报错。设备、交换链、校验和读回错误均不能当成窗口遮挡 |
| 已显示但读回失败 | 3 | 成功的呈现不能撤回，采集不得冒充通过。见[重采规则](../interaction.md) |

仅[开发窗口](../game/Reopen.cs)在普通交互期间对 5、6 等待。首次间隔 80 毫秒，逐次加倍到 500 毫秒。循环处理退出消息，保留同一次 UI 布局、粒子步进和生成的命令。恢复后校正计时，不补发等待中的操作。初次打开或 F6 新局尚未呈现时重新核对文件集合和字节。F5 失败后保留的旧局可以继续显示。已发布帧的 Redraw 不能恢复尚未呈现的第一帧。回放即便有不读回像素的步骤，也不会进入普通窗口的等待分支。

## 测试方法

以下是验证工程的工具，试玩无需 Python。按[协作约定](../../../../docs/engineering/COLLABORATION.md)在项目根运行，准备单独的 Windows x64 .NET 10 SDK 副本，使用新的仓外目录。构建清单须由独立来源确认。脚本编译信任的游戏测试副本，不执行来自任务输入的代码。

```powershell
$runner = 'tests/refactor/consumer/wake/test_recovery.py'
$build = 'C:/NovaFlowWake-d39060c2/rev03/b03'
$pin = 'e21732e8f1ed0466dfa93b54d51d507791fca832c437659864c7ee593e13c69a'
python -B tests/refactor/check.py --group wake-guards --out C:/NovaWakeExample/guards
python -B -X utf8 $runner --build $build --pin $pin --dotnet $isolatedDotnet --out C:/NovaWakeExample/timing
python -O -B -X utf8 $runner --build $build --pin $pin --dotnet $isolatedDotnet --graphics --out C:/NovaWakeExample/frames
```

- **只查测试约束**可用第一条 Python 命令，不启动游戏。
- **时序测试**预约 Windows-CoreCLR。用 [recovery.cs](recovery.cs) 在新副本内给 Display 加一层测试适配器，游戏的普通循环、开局、加载、场景、布局、派发和领取代码保持原样。覆盖 24 条路径。核对提交序列、重试命令逐字节相同、旧局存活或已释放、事件和领取数。测试中的错误状态均为定向注入。
- **组合测试**额外预约 Windows-Host、Windows-D3D12 和同一 GPU。加 `--graphics` 后，所有实际消息在测试自己的隐窗走 CounterSend，所有预期成功的帧都必须通过真实 CounterDraw、呈现和 GPU 读回。每个用例留一份消息与回执清单，只为实际成功的提交保存 RGBA。注入的状态不会进入这些原生回执。它验证了受控时序下的结果，不能据此认定真实窗口已从遮挡中恢复。
- **真实遮挡**另用私有非输入桌面、不带回放参数，检查自有进程和 HWND、首帧等待、按键与退出。该桌面恢复尺寸后仍不能显示。只在该条件下得到了 5 → 6 → 5 的原生回执，没有测得 5 → 0。采集有像素和实际呈现分别判断。

`summary.json` 记录脚本、输入、编译文件、用例控制台记录和组合测试中逐件的 SHA-256。请保留所有原始记录和失败样本。实际硬件帧仅在同一字体、适配器与引擎版本上做逐字节复核。

## 复查录制

[集成入口](../../../../specs/011-refactor/plan.md#窗口恢复与晚到点击)接收 `--replay wake` 及组合测试的根目录和独立摘要。它只读复验新副本，确认 [Display.cs](../game/Display.cs) 仅保留原显示实现并增加测试适配器，其余游戏源码须逐件匹配。传入同版的 kit、code 或 reopen 还会分别核对安装件、全部开发源文件或初始与重开的画面。仅模拟输出的录制不足以通过此项。

[图像复核](graphics.py)按脚本检查每个消息、回执和画面。固定输入按原图或独立计算的结果逐字节比较。仅左卡刚领取后紧接失败 F5 的一帧使用真实时间，粒子位置可能变化。允许变化的区域限于左卡特效剪裁框 x 从 184 到 263、y 从 242 到 293，最多十二份星光各 21 个覆盖像素。提示文字与其余区域保持严格比较。
