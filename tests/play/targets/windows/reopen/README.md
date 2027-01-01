# PLPORT-01 同一游戏实例主动关闭窗口并重建

本用例为[Windows 目标](../../../../../specs/012-game/contracts/targets.md)补充有序释放与重建证据。每款使用一个独立进程、一个游戏对象，在同一线程正常销毁第一套窗口与设备，再创建第二套。两款分开运行。本用例不触发设备故障、驱动重置或系统配置变化。**不验证实际设备丢失后的自动恢复**，也不代表原启动器已接入恢复路径。

## 输入与执行

从仓库根用 Windows x64、Python 3.11+ 和项目锁定的 .NET SDK 编译。输入为同一构建的 matrix.json、两份 `<游戏名>-pack/build.json` 及其 app 子目录。使用独立交接的 matrix.json SHA-256。输出选择不同的仓外新目录。

```powershell
$dir = 'tests/play/targets/windows/reopen'
python -I -B -S -X utf8 -m unittest discover -s $dir -v
python -I -B -S -X utf8 "$dir/run.py" prepare --dotnet $dotnet --matrix $matrix --pin $matrixPin --out $cpu
python -I -B -S -O -X utf8 "$dir/run.py" verify --out $cpu --pin $cpuPin
```

`prepare` 在仓外重编译[同源入口接口](../../../../../hosts/windows/application/Entry.cs)和[窗口层](../../../../../hosts/windows/application/window/README.md)，使用 `NOVA_PACK_ONLY`。私有测试宿主与原包依赖、资源、Game.Business.dll、NovaSurface.dll 均存放在独立副本中，原安装目录只读。两作各实调一次游戏 Start，按固定步长调用 Update，检查两代输入和命令。CPU 模式使用合成边与序号，不创建窗口、设备或交换链。此阶段输出 `live=false`，不能用来签收真机结果。

由集成负责人登记独占桌面和 GPU 后，在解锁且无遮挡的 Windows 桌面上运行实测。执行时保持键鼠空闲，勿切换窗口。脚本只向自建 HWND 发送定向消息。每代窗口首张取样前使用玩家驱动的选位方法，在主屏工作区中选择无遮挡位置。原尺寸、窗口层级和焦点不变，记录并复核同代取样位置。失败时保留现场，复跑另用新目录。两条命令的 pin 分别取上一步成功时单独保存的 SHA-256。

```powershell
python -I -B -S -X utf8 "$dir/run.py" live --dotnet $dotnet --prepared $cpu --pin $cpuPin --exclusive-desktop --out $live
python -I -B -S -O -X utf8 "$dir/run.py" verify --out $live --pin $livePin
```

## 复验条件

1. 首个窗口显示后，记录正常画面与一直按住起飞按钮的画面。观察捕获仍归旧 HWND，随后直接 Dispose，确认 HWND 已销毁、捕获已释放，测试宿主显式通知游戏取消输入。
2. 不重启进程或游戏对象。重新打开同一份纹理和场景，检查新的 HWND、从 1 重新开始的原生帧号、同一硬件适配器，以及严格递增的 [RHI 设备代次](../../../../../engine/rendering/rhi/device/device_base.cpp)。原生 `device` 在不同 Display 中可能同为 1，不能单独用于证明重建。游戏收到的是跨窗口单调的测试宿主序号，原生 completion 仅在各自设备内比较。
3. 在新窗口投递旧松开，要求未产生释放边。重新完整按下和松开，随后重复松开，整个新窗口只允许一对有效边。每帧要求硬件提交、读回和呈现成功。两代正常画面与迟到释放后画面一致，两代按下画面一致，按下与空闲有可见差异。每张客户区 P6 均与该次 GPU RGBA 的整倍采样逐像素对照，另验星潮机库和战斗、星港地面和升空。
4. 原始命令摘要、进程信息、标准输出和各帧 GPU 回执保存在 runs 子目录。实测每款另留六组 RGBA 和 P6。画面一致性与设备代次共同支持重建后的资源可用性，未单独计量上传总字节。业务模块未开放内部点击统计，单次动作以正式输入边、绘制命令和最终画面联合判定。

[同帧纹理验证](../../../flow/render/README.md)覆盖低层合成记录。[原玩家窗口验证](../../../flow/player/README.md)覆盖独立部署和实际启动。本用例单列私有宿主主动重建，无法替代上述两项。
