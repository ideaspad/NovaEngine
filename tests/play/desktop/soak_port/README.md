# PLPORT-01 《星港》玩家档长稳动作

[正式目标契约](../../../../specs/012-game/contracts/targets.md)要求逐款至少 30 分钟长稳。该模块只负责 A 或 B 的真实玩家操作与画面复验。进程、版本、原始记录摘要、时长、性能与资源监测由公共驱动核验。

## 调用

默认复核零参数玩家档。测量零参数开发档时显式传入 `verify(folder, trace, oracle, profile="preview")`，同时要求对应的录制格式与健康回执。两档分别汇总。

从仓库根用 `runpy.run_path("tests/play/desktop/soak_port/workload.py")` 取得两个函数。参数 `oracle` 指向含 expected.json 和 actions.json 的[冻结卡目录](../../flow/oracle/README.md)。

- `drive(window, deadline, oracle)` 接收已进入的全新玩家[窗口](../../flow/player/player_window.py)。使用 PLCASE 的 1080 × 1800 逻辑画布，按原卡左键在地面切中文、右键升空、左键在空中切回英文、右键降落。落稳后才开始下一轮，因此适用于 B 的再飞规则。首轮和之后每 36 轮在悬停时最小化 0.8 秒再恢复。使用绝对 `time.monotonic()` 截止秒数，暂停和切换均计入总时长。至少完成一轮，在超过截止点的首个落稳等待结束后截尾图并返回。
- `verify(folder, trace, oracle)` 在窗口关闭、P6 写盘和公共[玩家记录复核](../../flow/player/verify_player.py)完成后调用。传入该次窗口证据目录与原始 capture.json 的解析值。对每个输入复核坐标、按压捕获、时序和暂停恢复。对采样轮检查落地英文画面及升空中文画面，复用[原画复核器](../../flow/player_port/visual.py)检查标签、船体、舷窗高度和喷焰。另验最终落地。返回 JSON 可序列化字典，`rounds` 中的时间仅表示实际松键记录，未截取的轮次不单独证明画面。
- `foreground` 覆盖从首张图开始采样到末张图采样完成的前台区间。每次 `pauses` 按最小化请求、已观察到最小化、恢复请求、恢复完成四个时间点记录为 `start`、`minimized`、`restoring`、`end`。两次窗口转换均归入暂停段，所有时间保留原接口的单调秒。

窗口夹具有 128 MiB 的单进程 P6 缓冲上限。常规缩放下每 9 轮约 46 秒保留两帧，1∶1 客户区每 36 轮保留两帧。两种配置都保存每次恢复后的悬停画面。按零调用开销的 1800 秒虚拟时钟测算，缩放因子 2 为 81 张约 113 MiB，因子 1 为 21 张约 117 MiB。

## CPU 回归

```powershell
python -I -B -S -X utf8 -m unittest discover -s tests/play/desktop/soak_port -v
python -I -B -S -O -X utf8 -m unittest discover -s tests/play/desktop/soak_port
```

虚拟时钟覆盖 15、30、150、1800 秒，检查截止行为、内存上限、输入、恢复、证据替换和卡摘要。测试用标记字节仅检查事件绑定，真实图像复核器必须拒绝标记字节。真实帧、机器性能及 30 分钟结果须以独占桌面的实测记录为准。
