# 星辉商店的四类 JSON 重开验证

[开发直读](../../../../specs/011-refactor/contracts/preview.md) · [双卡工程](../README.md) · [本包记录](../../../../specs/011-refactor/evidence/TASK-011-14.md)

## 两个操作

在开发试玩副本上，F5 仍只刷新右侧 Scene 覆盖，保留当前局。F6 在原来的固定工程、同一进程和同一显示设备重新开局。它重新读取工程，准备完整的场景、界面和效果，在确认源文件与首帧呈现后使用新局。新局默认可领取，进度重置。失败时保留旧局以及已领取状态，清除旧按压。两者都不能自己写回工程，也不授权模型执行任何操作。本例仍是指定结构的双卡游戏。只编辑普通数据，不改游戏代码、声明、图片、账本或节点关系。

## 不用手写四份文件也能试

[示例导出脚本](examples.py)可以从任一完整解压、未修改的初始 A 工程取出下列七组文件。已有样例时，直接复制即可。此步骤只用来准备一次练习，平常保存工程和重开都不调用它。下例的 `$project` 是初始 A 版的 project 目录，`$out` 是尚不存在的仓外练习目录。

```powershell
python -B -X utf8 tests/refactor/consumer/reopen/examples.py --project $project --out $out
```

复制一份完整试玩包，启动副本的 Play.cmd。每组都只有 scene.json、sword.json、panel.json、stars.json。选择一组，把这四份文件复制到正在运行的副本的 `project/assets` 内，保留其余文件，全部写完后按 F6。下一组只改变一份文件。若按顺序进行，最后一步可用 F5 保留领取进度。

| 目录 | 变化 | 看哪里 |
| --- | --- | --- |
| 00-original | 原始的四份文件 | 两把剑同样亮，右按钮写着“右卡” |
| 01-scene | 右卡覆盖为 0.5 | 右剑和宝石变淡，左卡不变 |
| 02-prefab | 模板值为 0.75 | 左侧跟随模板。右卡依然是 0.5 |
| 03-ui-text | 右按钮改为“星尘” | 按钮上方的卡片名保持不变 |
| 04-ui-width | 右按钮从 80 加宽到 120 | 新增的右侧区域也可以点击。成功时发射 12 粒 |
| 05-vfx | 成功时发射 6 粒 | 点击右侧领奖，等待半秒，确认星光消失 |
| 06-keep-progress | 右卡覆盖为 0.3 | 从上一组继续，单独复制 scene.json 并按 F5。右卡仍为已领取 |

用 00-original 的四份文件和 F6 可恢复初始画面。文件复原和清除当前进度是两次独立动作。

## 预先固定的顺序

从全新的 A 版 11 件工程开始。热身不改图。每个名字对应实际展示的一帧，960 × 540，RGBA8。除说明外，命令与采样逐行串行，步长为零。用同线程定向消息，按键为 256，鼠标按下 513、松开 514。按键防连发，右点 (704,262)，左点 (224,262)。下表中“保存”的行均先按帧名握手，只有外部测试驱动可在自己的新副本里改数据。每次仅一份文件，末行恢复四份。受测宿主不重建。

| 帧名，按此顺序 | 操作 | 判据 |
| --- | --- | --- |
| initial、held | 开局，右按下 | 两剑 1，右宽 80，标签“右卡”，每次成功发射 12。未领取 |
| scene、released | 保存 scene.json 的 17/4→9→11 覆盖 0.5，F6。右松开 | 两剑 1、0.5。新局，旧按压不计领取 |
| sceneBad、sceneFixed | 保存错误节点 "99" 后 F6，修回 "9" 再 F6 | 保留原局，修复后是新局 |
| prefab、prefabBad、prefabFixed | 保存 sword.json 节点 9 组件 11 的 fields.opacity 为 0.75、true、0.75。各 F6 | 左剑变 0.75，右侧覆盖仍胜出。中间一次拒绝 |
| label、uiBad、uiFixed | 保存 panel.json 的 174 文本为“星尘”、空串、再“星尘”。各 F6 | 按钮文字变，上方卡片名称不变。空标签不能呈现，要拒绝 |
| width | 保存 panel.json 的 17 宽为 120，F6 | (760,270) 由未命中到命中右卡，(780,270) 始终未中 |
| beforeDown、beforeBirth、beforeSample、beforeEnd | 右按、右松、125 ms、再加 375 ms | 一次请求、一次成功、一次发射。12 粒到期归零 |
| vfxBad | 保存 stars.json 的发射数为 −1，F6 | 拒绝，旧局仍为已领右卡且无存活粒子 |
| oldDown、oldBirth、oldEnd | 左按、左松、再加 500 ms | 旧局可再领取左卡，仍用 12 粒，已领合计 2 |
| vfx | 保存 stars.json 的发射数为 6，F6 | 重开，同局内无自动请求或历史粒子 |
| afterDown、afterBirth、afterSample、afterEnd | 右按、右松、125 ms、再加 375 ms | 一次领取，6 粒到期归零。与 before 组按同一时刻对照 |
| scoped | 保存 scene.json 右侧覆盖 0.3，F5 | 仍是上一局，领取进度保留。左 0.75，右 0.3，其他三类数据不变 |
| restored | 四件改动一起恢复为 A 版原字节，F6 | 又回到两剑 1，宽 80，初始文字，发射数 12。反馈条以外画面恢复 |

## 采集约定

- 入口是开发版 `Counter.dll --exercise-assets --input <工程> --out <新目录>`。沿用 `Play.Session.AwaitSave(phase, session)`。phase 为表中以文件保存触发的帧名，握手包括 session、pid、qpc、revision。答复恰为 phase、session、sha256，摘要取该次保存的文件，restored 取 scene.json。宿主独立校验候选的完整读取，回信仅标记保存进度。因错误拒绝的回信也保留，不能当成已生效。
- 每帧以帧名写 `.rgba`，另有一份 `assets.json`。沿用 Play.Evidence 的 camelCase 与枚举字符串。根包含 schema=1、session、pid、frequency、width、height、frames。frames 依表排序，各项包括 name、file、sha256、receipt、input（无输入时 null）、ack（无保存时 null）、revision、hashes（活动源快照）、reads（开局或本次尝试实际读取的相对路径，其他为空数组）、error（正常为 null，失败含 code、file、path）、game（Shop.Snapshot）、mode、pressed、hover、feedback、live、leftClaimed、rightClaimed、left 和 right（两份 EffectSnapshot）、label（右按钮）、width（右按钮）、count（当前源发射数）、hits（依次为右点、左点、760 和 780 的按钮 ID，未命中为 0）、elapsedUs（本步指定值，领取另用 1000 微秒出生）。用首帧真实呈现回执，不用事后重画代替。每次 F6 的时间和状态独立于旧局。display 的帧号、设备、输入序号跨局连续。
- 脚本 project.py 提供 `STEPS`（顺序元组）、`SAVES`（帧名到主文件相对名的映射）、`variants(original)`（原始的相对路径到 bytes 词典，返回每个保存帧到所需写入的相对路径与 bytes 词典，绝不改传入数据，除 restored 外每步一件）。run.py 管理独立副本、原始握手、事件时间、写集与输入固定。verify.py 提供 `verify(root, original, trace)`，root 指向含 assets.json 和 RGBA 的目录，original 为原始相对路径到 bytes 词典，trace 为读取后的 assets.json 词典。pixels.py 提供 `verify(root, trace)`。两个检查各返回可序列化字典，失败抛 ValueError，均由 run.py 直接调用。不得依赖断言开关。

## 新录制与只读复验

普通试玩只用 [Play.cmd 和随包说明](../portable/README.md)。以下为验收人员用的外部驱动。它不会改动压缩包或原始工程。从 [14 包证据](../../../../specs/011-refactor/evidence/TASK-011-14.md#开发副本重开四类-json)取得带 F6 的构建所生成的两版试玩包及独立保存的清单摘要。采集前登记新的仓外目录和 Windows 主机、CoreCLR、D3D12、对应显卡。使用同机 Windows x64、微软雅黑 UI 和 Python 3.11+。复测时设置 `$kit` 为带 summary.json、offline、slim 和两份 ZIP 的根目录，`$kitPin` 为制作时得到的摘要。在项目根用 PowerShell 执行以下命令。

```powershell
$runner = 'tests/refactor/consumer/reopen/run.py'
$review = 'C:/NovaShopAcceptance'
$record = "$review/record"
$line = python -B -X utf8 $runner capture --kit $kit --pin $kitPin --out $record
if ($LASTEXITCODE -ne 0) { throw '保留失败目录，在新目录重试' }
$recordPin = ($line | ConvertFrom-Json).pin
$recordPin
```

采集一次启动离线版，使用新的独立工程副本和同一扇隐藏窗口。收尾时须已恢复 11 件原始输入。另存采集命令给出的 `$recordPin`。离线检查只需这份摘要、完整录制目录和版本一致的检查脚本，复核不启动游戏。下面两个输出目录都须尚未存在。重验已有记录时从采集者处取得 `$record` 和 `$recordPin`。

```powershell
python -B -X utf8 $runner verify --record $record --pin $recordPin --out "$review/verified"
python -B -X utf8 tests/refactor/check.py --out "$review/replay" --replay reopen $record $recordPin
```

`results.json` 中各阶段的 `handshakeUs` 从游戏请求保存计至驱动发回信之前，`saveToReceiptUs` 从驱动写完文件计至帧回执结束，含输入复核、回信及游戏处理，`drawUs` 为帧回执内的绘制区间。三个数是同一时钟上不同范围的测量，不能相加。拒绝阶段读回的是保留下来的旧局。F6 的成功判据含新局来源、进度归零、实际提交和画面，F5 保留原局，损坏输入要能拒绝、继续操作和恢复。不能从定向窗口消息推断真实键盘输入到显示器发光的延时。
