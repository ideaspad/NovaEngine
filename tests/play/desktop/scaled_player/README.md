# Windows 玩家包的整数缩放验证

## 兼容与迁移

本项覆盖 PLAY 的 Windows x64 玩家档。星港的逻辑画布保持 1080 × 1800，窗口客户区为 540 × 900 时，
每个客户区像素取对应 2 × 2 方格左上角的逻辑像素。输入坐标、纹理、游戏帧和完整 RGBA8 回读沿用原契约。
等大客户区走原有单次绘制路径。客户区必须在两个轴上按同一正整数缩小，窗口生命周期内比例固定。
非法尺寸由打开操作拒绝，尺寸变化后须关闭并重开。预览档继续支持独立窗口和采样相位。

玩家档在可见 HWND 上呈现。缩小时，D3D12 先绘制逻辑画布，再在同次提交中将画布无混合地复制到客户区。
额外开销包括一张逻辑尺寸 RGBA8 纹理、一个全屏四边形及相应的设备资源。
回执中的绘制次数沿用业务批次口径。显示间隔须在本版玩家包上另行实测，像素比对不证明显示时序。

仅玩家适配器调用源码内的私有 `OpenApplicationV1`。公开 Direct 入口仍要求窗口与画布等大。
不安装私有头，不增减 DLL 导出，不改预览、iOS 或公共头的调用契约。旧 SDK 不具备该私有链接符号。

1. 在干净的仓外前缀按同一源码版本通过 `sdk/packaging/package_windows.py` 重建 Windows SDK，
   同步生成绑定和运行时。按[同帧对照](../../flow/render/README.md)构建并验证两档适配器。
2. 用同源安装件完成应用 SDK 的组件校验、签发、安装和复核。重新构建两个游戏，记录新的构建与宿主摘要。
   原位更新沿用已有基线、信任和版本校验。旧 SDK 与旧签发物保持冻结，回滚时恢复整套匹配的安装件。
3. 在新产物上复测等大客户区、缩小客户区、像素和实际显示间隔。旧诊断构建的回执不得接续为新包的证据。

## CPU 回归

在仓库根运行。将 `$out` 设为全新的仓外目录，`$pack` 设为含 `build.json` 和 `app` 的星港玩家包目录，
`$pin` 来自该次构建的已知 SHA-256。CPU 负例覆盖三种错相位、最后一个像素被改写、无区分度的画面和错误回执。

```powershell
$test = "tests/play/desktop/scaled_player"
python -I -B -S -X utf8 "$test/test_pixels.py"
python -I -B -S -X utf8 "$test/pixels.py" cpu --build "$pack" --pin "$pin"
dotnet build "$test/ViewportAudit.csproj" -c Release --artifacts-path "$out/obj" -o "$out/bin" --disable-build-servers
dotnet "$out/bin/ViewportAudit.dll"
```

`ViewportAudit` 用宿主原有的 `Viewport.Project` 和指针坐标映射，核对像素中心插值和向下取整。
CPU 结果不涉及设备或桌面。

## 独占桌面实测与离线复验

仅在已登记独占 Windows 桌面和 GPU、允许出现测试窗口时运行 `live`。
它调用新包中的 `NovaSurface.dll`，创建不激活的可见客户区，核对两次非法尺寸拒绝，再按 16、128、16 条记录绘制。
每帧保存完整 RGBA8、桌面客户区 PPM 和回执。逐像素比对 RGB，要求三个其他相位均能被区分，末帧恢复首帧。
遮挡、输入、尺寸或归属变化会使该次测试失效。测试保留失败目录，重试需换用新目录。

```powershell
python -I -B -S -X utf8 "$test/pixels.py" live --build "$pack" --pin "$pin" --out "$out/pixels" --exclusive-desktop
python -I -B -S -X utf8 "$test/pixels.py" replay --build "$pack" --pin "$pin" --out "$out/pixels" --pixels-pin "$pixelsPin"
```

将 `live` 成功输出的 `pin` 独立记录为 `$pixelsPin`。离线复验重新核对包、驱动、测试脚本、输入记录、
回执和全部像素，不加载 DLL。该证据只覆盖本机的玩家适配器与桌面合成结果，物理屏幕时序另计。
