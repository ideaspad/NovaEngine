# 保留原帧并调整显示表面

[TEST-010-12 与 V07](../../../../specs/010-library/contracts/README.md) · [基础追溯消费者](../README.md) · [验收记录](../../../../specs/010-library/evidence/TASK-010-12.md)

这个消费者在同一 HWND 或画布上依次提交 64×32、96×64、64×32。保留三个显示代次的真实截图，按原帧查询裁剪和来源。新提交使用新尺寸，旧帧的坐标和像素不随当前窗口变化。重配时已失效的旧重绘包不能再次提交。

## 复跑

先按[基础消费者的安装步骤](../README.md#从安装包复跑)准备普通开发档 SDK 和 A/M 夹具。以下 `$Out`、`$Wasm` 和 `$Chrome` 沿用该页，`$Port` 是此次已独占的回环端口。每一步都选全新的仓外目录，检查退出码后再继续。两个构建命令不启动窗口。

```powershell
$Surface = 'tests/library/trace/surface'
python -B "$Surface/test_host.py" --node $Node
python -B "$Surface/build.py" --target windows --sdk "$Out/wp/sdk" --out "$Out/wr"
python -B "$Surface/build.py" --target web --sdk "$Out/bp/sdk" @Wasm --out "$Out/br"
python -B "$Surface/exercise.py" --windows-build "$Out/wr/build" --web-build "$Out/br/build" --data "$Out/data" --chrome $Chrome --port $Port --out "$Out/resize"
```

`test_host.py` 以 Node 驱动与实窗共用的观察脚本。最后一帧与退出间若出现画布替换、尺寸变化或上下文丢失，必须记为失败。另测无关回调、迟到调度和恢复。此项仅核对控制流。

`build.py` 只复制实际消费的源码和已安装的包，分别记录源文件、SDK、编译命令、链接图和可执行文件的 SHA-256。运行时保留 build 目录及其同级的源快照、SDK、commands.jsonl 和 surface.json。变更可执行文件、源码、安装包或链接图后应使用新目录重建。保留原件供核查。

`exercise.py` 需要独占硬件与独立浏览器配置。先运行 Windows D3D12，再运行桌面 Chrome WebGL2。脚本分别核对运行前后的构建记录，检查每一帧的 RGBA8、原始区域、挂载、提交和设备代次。查看 `resize/summary.json`、每端的 `host.json`、`frames.json` 与三张 PNG。Web 仅能确认浏览器接受了提交。正式平台壳与屏幕显示时刻另验。
