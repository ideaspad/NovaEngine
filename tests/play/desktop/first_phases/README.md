# PLFIRST-03 星潮首次入战的宿主分段

[任务](../../../../specs/012-game/work.md) · [原作验收](../../acceptance/play.py) · [托管预热对照](../launch_latency/README.md) · [运行时](../../../../engine/library/src/runtime.cpp)

本工具只适用于 Windows S1 原作的独立诊断宿主。它能复核按下和松开 LAUNCH 时的调用顺序，定位宿主、托管回调和图形调用各自占用的时间。运行时不修改游戏脚本和模拟时钟。诊断数据不能计入正式 B 包性能或视觉验收。

## 复现源文件

使用 Python 3.11+ 在项目根运行。$staged 指向原作构建产物 package/src 的只读目录，$fresh 指向仓外尚不存在的目录。省略 --src 时使用本仓库的宿主、共享帧和托管桥模板。

~~~powershell
python -I -B -S tests/play/desktop/first_phases/test_first_phases.py -v
python -I -B -S tests/play/desktop/first_phases/instrument.py --src $staged --out $fresh
~~~

生成器只输出四个文件和摘要。将它们放到新的仓外诊断工程中对应的 src 子路径。使用与原包一致的 x64 Release、managed、shipping、D3D12 和 SDK 静态库，原样沿用 game_identity.hpp、内容和托管程序集。为诊断宿主指定独立的 NOVA_LIBRARY_BUILD_ID 并单独留存，逐文件核对除可执行文件外的应用摘要。禁止覆盖原目录或复用原包回执为诊断件背书。测试保留实测版四个文件的摘要。模板发生变化时需要重新构建并独立取样。

探针在最多 128 次 Tick 内将 QPC 和调用线程周期保存在固定数组中，进程关闭时才输出 S1_PHASE。首次 PrepareFrame 可能在 BeginFrame 之前返回 Pending，产生编号 0 的起止对。不把它当成已呈现帧。其余帧依次检查全部 20 个阶段点。DispatchFrame 完成 work.game 后返回，随后 EndFrame 执行 work.submit 并关闭本帧。因此 dispatched 必须早于 submit、drawBegin 和 drawEnd。

## 离线重读

$log 指向独立诊断版 stdout.log，$sha 取自预先保存的桌面 trace.json 中 stdout.log 字段，$build 是构建时单独留存的诊断身份。此命令只读取日志，不启动窗口。

~~~powershell
python -I -B -S tests/play/desktop/first_phases/review.py --log $log --build $build --sha256 $sha
~~~

按第 2 个输入回执定位松开帧，要求其 WIN_PRESENT 与 WIN_SAMPLE 的起点、持续时间一致。逐点校验 QPC 和线程周期单调，逐帧验证阶段总量不超过主机实测。输出的 managed 覆盖 game.table.frame，gameBetweenCalls 为输入桥返回至绘制桥入口，含校验、组帧和游戏更新。graphics 覆盖 g::Draw，其中包含 GPU 提交、同步回读和呈现，不能分解出单独的 GPU 运行时间。residualNs 为宿主计时边界与首尾探针之差。各步骤以终止点命名，单位为纳秒和主线程周期。

早期只有 WIN_SAMPLE 的日志无法复原这些阶段。看到限幅只能确定对模拟步数的影响。即使后续诊断样本很快，历史异常的内部耗时仍需同类异常的分段记录才能确定。
