# 两档纹理的同帧对照

[正式窗口的原生边界](../../../../hosts/windows/application/native/README.md) · [开发与发行契约](../../../../specs/012-game/contracts/install.md) · [双工程玩法验收](../../../../specs/012-game/contracts/game.md)

本项检查相同绘制记录在两个窗口中的结果。CPU 验证不创建窗口。GPU 验证只驱动本进程创建的原生窗口。正式程序内的操作、业务追踪及玩家档隔离另行交证。

## 先确认构建与纹理输入

在 Windows x64 项目根执行。`$sdk` 和 `$preview` 含义见[单独构建](../../../../hosts/windows/application/native/README.md)。`$sdkPin` 和 `$previewPin` 分别从可信交接取得，指向 SDK 的 `sdk.json` 与 `NovaDirectPreview.dll` 的 SHA-256。需安装 Visual Studio 2026 Build Tools。用 `$dumpbin` 指定其 x64 `dumpbin.exe`，`$cpu` 选全新仓外目录。

```powershell
python -I -B -S -X utf8 tests/play/flow/render/verify.py --sdk "$sdk" --sdk-pin "$sdkPin" --preview "$preview" --preview-pin "$previewPin" --dumpbin "$dumpbin" --out "$cpu"
python -B scripts/library/check_lib_stl.py --target hosts/windows/application/native --target tests/play/flow/render --verbose
```

`surface.json` 记录输入、构建命令、安装摘要、导出、依赖及链接图摘要。两档各有独立 C 客户端，覆盖关闭、未打开和无效输入。CPU 行解析用替代提交函数覆盖上限、坏槽、非有限矩阵、重入和恢复。开发档将两个项目的 p、q 原图共 64 张交给 WIC 与安装物内的发行解码器，逐字节比对完整 RGBA8。另检查 28 个坏输入、原图恢复。槽表事务的 CPU 故障测试用替代设备验证第 16 张上传失败、旧图保留、局部换图、遮挡、读回失败、退役异常和排空重试。

## 再检查设备与实际可见结果

先按[协作规程](../../../../docs/engineering/COLLABORATION.md)取得 `Windows-GPU`。使用独占且无遮挡的 Windows 桌面。`$content` 下按 `Starfall-preview`、`Starfall-pack`、`Starport-preview`、`Starport-pack` 准备四份来自同一工程版本的内容输出。每份保留 `content.json` 与 `app/art`，将四份清单的可信摘要按此顺序传给命令。`$cpuPin` 是上一步输出的 `surface.json` 摘要。当前工程的 PNG 应与打包时一致。`$gpu` 选全新仓外目录。

```powershell
python -I -B -S -X utf8 tests/play/flow/render/gpu.py --cpu "$cpu" --pin "$cpuPin" --content "$content" --content-pins "$fallPreview" "$fallPack" "$portPreview" "$portPack" --out "$gpu"
python -I -B -S -X utf8 tests/play/flow/render/review.py "$gpu/gpu.json" --pin "$gpuPin"
```

首次命令输出 `$gpuPin`，复查只需保留的 GPU 目录和同版脚本。每档使用独立进程与 384 × 384 像素的不激活窗口，16 个槽各占一格。先绘制 16 行，随后满载 128 行叠加颜色和错切。在开发档拒绝空批和尾图损坏，旧图仍完整可见。仅用 q 主题中不同的一张替换对应槽，再整批恢复 p。发行档先传错交付摘要，再从完整挂载恢复。四窗共 16 帧，逐帧对照读回及实际客户区 RGB，两作共六对跨档图像逐字节对照。每个窗口另留 `observed.json`、RGBA、P6 和首个失败日志。见到遮挡、外部输入、其他设备或摘要不符就停止本批，保留现场，修正后以新的输出目录复跑。结束归还设备。
