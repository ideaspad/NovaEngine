# RFUI-03 · 两条 Windows UI 路径对照

[TEST-011-08](../../../../specs/011-refactor/contracts/presentation.md) 使用右侧“领奖”按钮。A 运行锁定的
RmlUi、旧适配器、NullDevice 和 DirectWrite。B 使用从独立安装前缀搬迁的 UiControls 与 UiTextWin32。
两个 Release 进程分别静态链接实现，都编译同一个 [输入驱动](driver.cpp)。测试不改默认路径。

## 先验证并短演练

在 Windows x64、VS 2022 开发工具、CMake、Ninja、Git、Python 3.11+ 与可用的微软雅黑字体环境下执行。
`--rml-root` 指向与 [锁文件](../../../../probes/common/baseline.lock.json) 相同提交的本地检出。
构建只使用该提交导出的文件。每次运行指定新的仓外绝对目录。短演练会用私有窗口与输入法上下文，登记
`windows-imm32` 后再执行。

```powershell
python -B -X utf8 tests/refactor/ui/compare/run.py --out C:/NovaUiProbe/trial --vs-root D:/UnityBuildTools2022 --rml-root C:/NovaRefLead1bc89d64/rmlui-58c75153
```

1. `build/build.json` 保存工具与源输入、RmlUi 版本、两个 EXE 的字节数、导入库、链接图和静态归档。
   归档已有部分代码链接到进程，不能把归档与 EXE 相加计算下载量。
2. 无参数运行两个进程，保留 `legacy.jsonl`、`candidate.jsonl` 各 68 行。
   `verify/summary.json` 比对版本、实测矩形、来源和动作。旧适配器读取 DOM 标识，
   例如 `comparison.rml#claim17`。候选直接读取已展示行的放置链、节点与组件，例 `17/4/9/11`。
3. `--interaction` 在不抢焦点的隐藏窗口重放相同坐标和定向消息，见 `interaction/summary.json`。
   私有 HIMC 先写入“你好”，用 IMM32 请求完成后实读结果。另测显式注入的“拼音”、Esc 取消和重新输入。
   系统非空预编辑、系统主动消息、物理键盘与软键盘出屏只能依各自记录判定。
4. `cpu/` 顺序保存八次演练。配对每次预热 1 秒，采样 2 秒。稳态演练各 3 秒。以上仅验证采集管线。

输入为 960 × 540 逻辑视口、DPR 1、微软雅黑 20 像素，右按钮起点 (660,238)，高 64，宽 80 → 120 → 80。
检查中线局部横坐标 −1、0、79、80、100、119、120。再验宽度变更被拒、遮挡、禁用、1.5 倍视口、
列表行从 17 换成 18 期间旧指针松手和恢复。A 没有展示回执，宿主对失败轮暂缓修改 DOM。
B 先 Prepare，再交付真实 `NotPresented` 结果。这里用 CPU 宿主回执，不能确认设备显示。

`passed` 表示录制完整且吻合锁定行为。另看 `semanticPass` 与逐条 `differences`。旧版把矩形右边界算入按钮，
在 8 个探针上发生额外动作，首差是第 4 行 (740,270)。按下第 17 项后重绑，旧版松手还会触发 1018。
候选遵循半开区间且拒绝旧捕获。私窗再次检查 (780,270) 的实际端点差异。新增差异或已有行为变化都要求复核。

## 正式计时

独占 `device:ref-host-perf` 时段并停下其他构建、设备实测和性能任务。用演练成功时打印的
`summary.json` SHA-256 代入下列参数。入口先核实同机、同输入、演练产物和原 EXE，不再重编或开窗。

```powershell
python -B -X utf8 tests/refactor/ui/compare/run.py --out C:/NovaUiProbe/full --measure-from C:/NovaUiProbe/trial --pin "填入演练摘要"
```

- 三组配对按 AB、BA、AB，各进程预热 30 秒，采样 120 秒。再分别启动 A、B 各跑 1,800 秒稳态，
  总时长至少 75 分钟。每轮固定每秒 60 次，交替提交宽度 120 和 80，随后在 (760,270) 按下再松开。
  每次宽布局必须收到 1017，窄布局必须收到 0。每边各 3 × 7,200 个固定档样本和 108,000 个稳态样本。
- 首次可用定义为 Open 开始到首个布局返回成功，不含操作系统创建进程、显示及下载。QPC 记录同进程的
  实际墙钟间隔，重算与按下至松手分别计时。每步结束后输出原始记录。晚到不跳步，另记迟到次数。
  A 包含 RmlUi 数据模型和事件队列，B 含控件树构造、DirectWrite 度量和直接派发，不换算相对提速。
- 每进程在初始化前、首次布局后、每秒第 60 步后及释放后记录工作集、私有提交量、
  进程工作集峰值与进程提交峰值，单位均为字节。进程峰值含初始化和预热，采样最大值另列。
  释放后的进程留存量包含运行库和分配器，不能据此推断单个对象泄漏。
- `report/summary.json` 保留每秒曲线、最近秩 P50/P95/P99、最大值、原始 QPC 频率和 SHA-256。
  顶层 `summary.json` 关联构建、正确性、交互与运行命令。未设此对照的预算阈值，不据此更换默认实现。

离线复算及错误用例不需窗口或 GPU。

```powershell
python -B tests/refactor/ui/compare/report.py --root C:/NovaUiProbe/full/cpu --out C:/NovaUiProbe/recalculated
python -B tests/refactor/ui/compare/test_oracle.py -v
```
