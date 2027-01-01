# 星港操作表与 CPU 复验

[PLCASE-02](../../../../specs/012-game/work.md) · [玩法基线](../../../../specs/012-game/contracts/game.md#starport) · [首件试改](../../../../specs/012-game/contracts/first-run.md) · [喷焰标准](../../../../specs/012-game/contracts/view.md)

## 先按玩家的视口选坐标

在仓库根用 Python 3.11 以上运行。第一条命令给出五档操作卡。第二条适用于实际游戏视口为 432 × 720 的窗口。坐标原点在游戏画面左上方，已排除标题栏和边框。

~~~powershell
$test = (Resolve-Path tests/play/acceptance/starport).Path
python -I -B -S -X utf8 "$test/routes.py"
python -I -B -S -X utf8 "$test/routes.py" --viewport 432 720
python -I -B -S -X utf8 -m unittest discover -s $test -p "test_*.py"
~~~

| 视口 | 左键 | 右键 | 地面中心 Y | 升空中心 Y | 试改升空中心 Y |
| --- | --- | --- | ---: | ---: | ---: |
| 1080 × 1800 | (270, 1530) | (810, 1530) | 918 | 558 | 594 |
| 1080 × 2400 | (270, 2040) | (810, 2040) | 1224 | 744 | 792 |
| 720 × 1600 | (180, 1360) | (540, 1360) | 816 | 496 | 528 |
| 768 × 1024 | (192, 870) | (576, 870) | 522.24 | 317.44 | 337.92 |
| 393 × 853 | (98, 725) | (295, 725) | 435.03 | 264.43 | 281.49 |

1. 从英文地面开始。点左键看“星港、EN、升空”，点右键看“降落”。每次在原键按下和松开。
2. 等火箭稳定后点左键，核对 STARPORT、中文、LAND 和持续喷焰。点右键即显示 LAUNCH，记录此时仍在下降的画面。
3. 等火箭回到地面，观察残余粒子消散。固定火焰贴图仍在。直接再点右键应起飞。另试上升中降落、下降中升空。
4. 新开一局试跨键拖动和点两键之间的空隙。右键按下后失去捕获，再松开也应无动作。恢复后重新按下并释放应能起飞。

稳定中心需计入上下悬浮，幅度为 `6 × min(宽/1080, 高/1800)` 像素。表中 Y 是火箭绘制矩形中心。取证另记帧时钟、可见位置和贴图边缘，不能用单幅画面判定实际落地时刻。

## 再核对独立输入和绘制命令

[routes.py](routes.py) 只用标准库。加 `--full` 可取逐帧判据。各尺寸从独立实例复跑命中、完整起降、末段换语、末段反向和持续喷焰。按基线冻结的高度参数每 100 毫秒变化 6/25。归一化升程为 `p²(3−2p)`，悬浮为 `6 × 缩放 × sin(3t)`，t 为本实例已推进的秒数。绘制坐标容差 0.01 像素，仅适用 CPU 浮点命令。

1080 × 1800 原作完全升空后，接受降落当帧计第一步。四个 100 毫秒步后参数仍为 1/25，扣除悬浮仍离地 1.68192 像素。在这个时间点分别用零时长的一对按下、松开换语或反向。换语局再推进 100 毫秒才落稳。反向局应直接上升。另有一局只升一步就降落，此时已触地又仍有旧粒子。位置、按钮和粒子三个结果分别检查。

以下命令假定 `$project` 是已按 [PLCASE-01](../origins/check.py) 核验的仓外星港原作根，`$sdk` 是安装根，`$dotnet` 是 .NET 10 SDK 的 dotnet.exe 路径。使用可信副本和全新仓外输出目录。

~~~powershell
$out = Join-Path ([IO.Path]::GetTempPath()) ("星港 复验 " + [guid]::NewGuid().ToString("N"))
$language = Join-Path $sdk "kit/sdk/language/share/NovaLanguage"
python -I -B -S -X utf8 "$test/run.py" --project $project --language $language --dotnet $dotnet --out $out
python -I -B -S -X utf8 "$test/run.py" --check "$out/commands.json"
~~~

试改时换用已调用新增脚本的工程副本和新输出目录。生成操作表、采集和复查时都加 `--trial`，预期提升比例从 20% 改为 18%。本检查器不会修改工程。

[采集器](Capture.cs) 与工程的 C# 脚本和安装物的六份语言源在测试目录同程序集编译，沿用[模型回归](../../../library/starport/model/PortTests.cs)的帧构造方式。它经 `Game2D.Update` 送入 `inputs.json` 中的触点和时间，采集绘制命令，不读取游戏私有状态。核验原作来源、PNG 和正式玩家包另用 PLCASE-01。

[检查器](verify.py) 独立比对 `commands.json`，不从采集结果产生预期。成功时输出目录含 `expected.json`、`inputs.json`、`commands.json` 和带摘要的 `result.json`。失败返回 2，逐帧错误标明尺寸、场景和首个分歧。保留失败原件，修复后换目录重跑。命令复查覆盖同尺寸、同输入下的画面指令和时序，实际玩家窗口、图形设备、展示回执和触摸另验。
