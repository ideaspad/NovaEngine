# RFLOAD-03　同一游戏读源与读包

[验收边界](../../../../specs/011-refactor/contracts/preview.md) · [双卡样本](../../data/card_fixture.py) · [开发预览](../windows/README.md) · [读取器](../../../../engine/asset/preview/PackReader.cs)

本实验只比较 Windows 上相同游戏代码的两套输入。两路都用相同 a07 SDK、CoreCLR 和 D3D12 开发读回桥。测量程序保留固定输入序列和出站回执，正式发行程序、签名交付及设备覆盖另行验收。这里的目录版本由调用方单独固定，摘要本身不承担发布授权。

## 独立复测

使用 Windows x64、Python 3.11+、.NET SDK 10、MSVC、CMake 和 Ninja。保留 RFBASE-01 同轮 a07 的 kit、src、windows/sdk 与 sdk.json，以及 RFTYPE-03 完整 types.json 旁的 Nova.Types.g.cs。按[协作流程](../../../../docs/engineering/COLLABORATION.md)先登记新仓外目录。驱动运行期间独占 `Windows-CoreCLR`、`Windows-D3D12`、`device:gpu-10de-24c9`、`device:gpu-01`，自行复测时按实际设备核对。

```powershell
$test = "tests/refactor/load/pack"
$dotnet = "$env:LOCALAPPDATA/NovaEngine/dotnet-10.0.405/dotnet.exe"
$sdk = "E:/NovaRFGame-RFBASE-01/a07/windows/sdk"
$pin = "6dadc5dace0c758f4a94ab627c34290456558be7cbb801aec2ecd15ae3f031f4"
$types = "E:/NovaRefSelection/run2/full/types.json"
$build = "E:/NovaLoadCheck03/build"
$run = "E:/NovaLoadCheck03/drive"
python -B -X utf8 "$test/build.py" --out $build --dotnet $dotnet --sdk $sdk --sdk-pin $pin --types $types
$buildPin = (Get-FileHash -LiteralPath "$build/report.json").Hash.ToLowerInvariant()
python -B -X utf8 "$test/drive.py" --build $build --pin $buildPin --types $types --out $run
$runPin = (Get-FileHash -LiteralPath "$run/summary.json").Hash.ToLowerInvariant()
python -B -X utf8 "$test/inspect_pack.py" $run --pin $runPin
$env:NOVA_REF_TYPES = $types
$env:NOVA_REF_PACK_ROOT = $run
$env:NOVA_REF_PACK_PIN = $runPin
python -B -X utf8 -m unittest discover -s $test -p "test_*.py"
```

首次生成后独立留存两份摘要。复核已有归档时直接传入可信摘要。不得在来源、形状、时序或像素检查失败后重算摘要替代原证。

## 两端可以读什么

1. [构建脚本](build.py)从同版输入编出两套固定程序，记录命令、输入及实际部署文件，读取托管元数据检查隔离。源版不引用 PackReader。包版用 `NOVA_PACK_ONLY` 剔除工程扫描、文件读取与开发重载方法，保留字节解码、类型和图校验。两者都走 [Game.cs](Game.cs)、[CardGame.cs](../CardGame.cs) 和 [同一发射器](../PreviewBurst.cs)。[原生入口](native_main.cpp)只接受三个目录摘要和会话标识，控制管道只用于开跑前等待关闭，不能传入编辑或切包命令。
2. [驱动](drive.py)生成两个独立源快照，调用[交付工具](../../../../tools/asset_baker/nova_baker/ref_delivery.py)各自打包。临时源移除后先跑包版，再恢复原始字节跑源版。包版只部署 `catalog.json`、`startup.pack`、`onDemand.pack` 及程序和运行时。输入索引 `sources.json` 和打包回执 `receipt.json` 在外部归档。
3. 每次读包先按目录、平台、构建版、ABI 和声明检查身份。启动包内 5 个资产可独立求值 UI 17，经按需包补齐 Scene 和 Health 后才构造双卡。以 GUID 建立的虚拟路径仅在内存供共享图解析器使用。读集复核成功才上传纹理。坏块根据目录版本、GUID、分块与外置索引定位源文件。

## 版本、失败与恢复

先在独立的 `cold/` 部署中只放 A 的目录和启动包，须能查询 UI 17。缺少 Scene 所在的按需包后，只应收到一个 `RF_ERROR`，进程退出码为 3，零帧。再分别运行两个完整部署。每路只允许一个游戏进程。

A 移除右剑覆盖，按钮宽 80，发射数 12，Sprite 默认透明度 1。B 将右按钮改宽至 120，交换 Scene 挂点顺序，修改共享剑模板透明度为 0.75，给 Scene 的 17/4 放置层单独指定 0.5，发射数改为 8。两版都复用同一个原图切片。定位使用所属根与放置链，保证顺序变化后 UI 和 Scene 的两个 17 互不混淆。

| 首帧 | 包候选 | 预期行为 |
| --- | --- | --- |
| 1 | A | 完整创建游戏，布局 1 |
| 14 | B 缺按需包 | 首包可读，保留 A |
| 27 | B 配 A 的按需包 | 拒绝混版，保留 A |
| 40 | B 右剑覆盖的 0.5 被等长改成 0.4 | 拒绝坏块，报告 Scene 对应块起点，保留 A |
| 53 | 不兼容版本，另给匹配该目录的摘要 | 仍须拒绝，保留 A |
| 66 | 完整 B | 先刷新定义，再新建游戏，布局 2 |
| 79 | 完整 A | 重新验证并恢复 A，布局 3 |

源版在四次坏包尝试期间继续运行 A。两路都检查 `definitions.before`、`retained` 与 `created`。仅安装定义时原实例、点击数、透明度和发射量不变，新实例使用新定义，业务计数及粒子池重新开始。B 的两张新卡各发 8，与仅替换局部预览的 RFLOAD-02 分开验证。

## 事先固定的画面判定

每路 7 段，每段 13 帧，游戏时钟固定每步 125 ms。第一帧处理候选，接着以按下、释放两帧分别点击横坐标 760、780、240、720，纵坐标均为 270，余下四帧等待。每段第一个点击只在 B 生效，第二个始终位于边界外。只有实际点击成功才调用发射，核对请求、接收、丢弃、存活数量与绘制条数。

[像素对照](pixels.py)核对每个 960×540 RGBA8 同步帧，源和包整图逐字节一致。另独立计算绘制结果，按 1/256 像素格与像素中心判覆盖，左上闭、右下开。半透明混合的红色通道容差为 1，其余通道和不透明区域必须精确。[粒子视图](EffectDraw.cs)沿 Y 轴平移 16 像素让首圈避开同色的剑，保持种子、发射位置、模拟和颜色一致。发射后 125 ms 每粒都须提供独立改色像素，500 ms 到期，末帧恢复该段首帧画面。

[归档复核](inspect_pack.py)从冻结源、交付物、外置索引、事件和原始读回重建对照。跨进程比较稳定资产身份、输入序号、时间、字段来源与结果。进程、会话、设备围栏等临时身份只在各自记录内串联。
