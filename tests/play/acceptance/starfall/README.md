# 星潮八波输入和 CPU 复验

PLCASE-02 以 `1dcaa0d` 的[玩法约定](../../../../specs/012-game/contracts/game.md#starfall)为准。先用 [PLCASE-01](../origins/check.py) 核对原版工程和两套 PNG。以下命令从仓库根执行。只交接测试时保留同级的 `starfall/`、`origins/check.py` 和 `origins/starfall.json`，把 `$flight` 指向副本。单独生成操作表只需 [routes.py](routes.py)。

~~~powershell
$flight = 'tests/play/acceptance/starfall'
python -I -B -S -X utf8 "$flight/routes.py" --route LRLRLRLR --pause
python -I -B -S -X utf8 "$flight/routes.py" --route midpoint
python -I -B -S -X utf8 "$flight/routes.py" --all
python -I -B -S -X utf8 -m unittest discover -s $flight -p "test_*.py"
~~~

**在窗口复跑**　按 `actions` 顺序点击。坐标以 960 × 540 为准。使用其他尺寸时等比缩放并加上居中偏移。`step` 是已经完成的战斗步数，每步 10 毫秒。看见战斗画面后才开始计时。第 0 步可以保持默认左道，之后每 300 步选一次。暂停时停止战斗计时，继续前按 `waitMs` 等待。等结果面板已展示再点 PLAY AGAIN。实际记录每次输入、显示帧、结果和第一处分歧，别把计划步数写成实测值。

| 路线 | 首次结算步 | 水晶 | 剩余生命 | 护盾 | 结果 |
| --- | ---: | ---: | ---: | --- | --- |
| `LRLRLLRL` | 2500 | 5 | 1 | 耗尽 | 负，亮 5 格 |
| `LRLRLRRL` | 2500 | 6 | 2 | 耗尽 | 胜，亮 6 格 |
| `LRLRLRLL` | 2500 | 7 | 3 | 耗尽 | 胜，另有 1 星 |
| `LRLRLRLR` | 2500 | 8 | 3 | 保留 | 胜，另有 2 星 |
| `LLLLLLLL` | 2300 | 4 | 0 | 耗尽 | 第八波死亡 |
| `RLRLRLRL` | 1100 | 0 | 0 | 耗尽 | 第四波死亡 |
| `midpoint` | 2500 | 7 | 3 | 保留 | 首波第 190 步切右，在中间错过两侧，之后全收集 |

**用同版 SDK 复验**　把 `$project` 设为仓外原作根，`$sdk` 设为安装根，`$dotnet` 指向 .NET 10 SDK 的 `dotnet.exe`，`$out` 选仓外新目录。另验 PLFIRST-02 时换成[标题改色副本](../../first/trial.py)和新目录，对两条命令都追加 `--trial`。

~~~powershell
$language = Join-Path $sdk 'kit/sdk/language/share/NovaLanguage'
python -I -B -S -X utf8 "$flight/run.py" --project $project --language $language --dotnet $dotnet --out $out
python -I -B -S -X utf8 "$flight/run.py" --check "$out/observed.jsonl"
~~~

[run.py](run.py) 核对工程与业务源摘要，先写 `expected.json`，再在独立副本中构建真实 C# 工程和 [CPU 采集器](Replay.cs)。`inputs.jsonl` 只提供局次、帧、时刻和操作。`Board.Update` 接收按下、释放边沿，输出绘制命令。独立的同版 `Simulation` 按相同时间表选道，记录命中事件、击毁数和战斗分。战斗分按预期水晶数乘 100 加实际击毁事件数乘 50 单独核算。该分数没有显示在结果面板上。

[判据](observations.py) 按输入顺序核对 256 局、另一次中间换道和一次暂停。先检查交会前一步，再看交会时刻。暂停前、暂停、等待一秒后和继续的飞行绘制命令须一致。每局重开要有新飞船，生命、护盾、水晶和分数复位。最后只在录制副本里制造错水晶、重复帧、串局和伪造分数等反例，原始录制保持不动。通过后看 `result.json` 中各项摘要及反例首次分歧。保留 `sources.json`、`build.log`、`replay.log` 和原始记录。

本项只检查 CPU 输入、模型和绘制命令。Windows 玩家包、断点和窗口截图按[首件操作卡](../../../../specs/012-game/contracts/first-run.md)另验。
