# RFFX-02 · 共用布局和粒子快照的双卡合成

[TEST-011-09](../../../../specs/011-refactor/contracts/presentation.md) · [UI 布局](../../ui/README.md) · [发射与时间](../README.md) · [合成接口](../../../../sdk/presentation/vfx/compose/Nova.Composition.cs)

目标是在 Windows x64 的普通工程验证从真实资源、实例、输入到最后一个像素的关系。用相同游戏代码分别读取源工程与仅含启动包、按需包和目录的内容。两次进程各自调用公开 SDK，包版运行时只部署程序和所需数据。两端使用同一份独立图形资源交付。

## 每一帧由谁负责

1. [游戏](game/Game.cs)通过 Nova.Assets 读图。右剑透明度来自 Scene 的放置链 `[17,4]`、节点 9、组件 11，值为 0.5，左剑仍为 1。UI 里的 17 指向另一个根下的按钮。游戏向 `UiSession.Prepare` 提交样式、动作、图像和特效载荷。禁用、失败、成功三个尝试独立记录，只有成功事件触发右侧播放。
2. 游戏分别推进两张卡的 `EffectPlayer`。用 `EffectSlot` 把载荷、计划和本次读取的快照对应起来。载荷是宿主在本次布局中分配的非零键，图像表和特效表各自唯一。绑定哪个实例、代次与事件归宿主负责。合成器没有推进粒子或调用领奖动作的入口。
3. `Composer.Build` 按 `UiSnapshot.Rows` 的先后顺序输出 `PaintFrame`。按钮绘制底板，图像使用装备切片，Panel 和 Layer 只参与布局。EffectSlot 在当前行展开粒子，Text 使用独立字形掩码。每条 `PaintQuad.Row` 可回查 `Layout.Origins`，`Particles` 另记所属行、代次、tick、发射器、粒子下标和输出区间，包括贡献零像素的粒子。
4. [展示端](game/Display.cs)提交一批有序矩形。[项目宿主](gpu/host.cpp)通过已安装的 `Nova::Direct` 绘制到 D3D12 目标，报告提交、实际绘制次数、读回与展示。游戏通过 `PaintFrame.Present` 将展示结果和序号交回原始候选。命中布局仅在展示成功后切换。诊断重画直接借用 `Commands` 或取得独立的 `Quads` 数组，不能再次发布命中。

### 范围和像素规则

- 每个视图用同一份布局完成绘制和命中。布局变换为正的等比缩放与平移，裁剪由布局服务逐层求交。以目标像素中心取样，连续区间 `[lo, hi)` 对应像素索引 `[ceil(lo-0.5), ceil(hi-0.5))`。默认背景为不透明黑色。完全裁掉的粒子仍计入模拟。
- 本适配器接收单纹素切片。宿主将 `(0,0)` 映射到纯白画笔，图像及星光引用 `c300000000000012` 的切片 7。该片来自真实图集的一个红色像素。裁剪后直接缩短矩形不会改变采样。多纹素图案需要保留原始纹理坐标与裁剪关系，不能直接套用此适配器。
- 采用直通 Alpha。对叶节点使用已解析的 `Row.Opacity` 一次。非单位组透明度需要单独合成，本路径拒绝这样的父节点，也拒绝其他混合模式。右剑的 alpha 为 128。连续且同纹理的矩形可以合批，不允许跨层按纹理重排。
- 中文为独立 Text 行，单行左上对齐。以布局的语言、字体、字号、字重和目标像素尺寸批量调用 [DirectWrite](../../../../engine/rendering/glyphs/public/nova/glyphs.h) 取得 A8 覆盖率。每个扫描行合并相邻相同覆盖率的非零片段，用覆盖率调制文字 alpha。此法用于逐像素验证，未测字形缓存或图集优化成本。

## 冻结对照

固定 960×540、比例 1、Microsoft YaHei UI 24 像素、字重 400、语言 zh-CN。原点在左上，RGBA8 UNORM 编码域。按钮底色依次为 `0x183453ff`、`0x203048ff`，中文颜色为 `0xffc434ff`。右卡点击 `(704,262)`，星光和文字均穿透。按钮 739 处可命中，740 处不可命中。遮住特效的中文笔画仍可点击到底层按钮。

| 画面 | 应验证的现象 |
| --- | --- |
| disabled、failed、ready | 禁用时无请求，失败时无发射。额外提交一次零条命令的拒绝候选，旧命中仍有效，迟到的成功回执不能生效。下一次真实成功只产生一个事件 |
| birth、sample | 右卡出生 12 颗。125 毫秒时重放成功事件，仍存活 12 颗。左卡始终无发射 |
| noFx、noText、wrong、restore | 从 sample 复用布局和粒子。依次移除右侧星光、移除右侧文字、把右侧文字调到星光之前、恢复原顺序。两次移除都要造成可见差异。错序首差只能出现在星光与真实笔画交叠处。恢复须与 sample 逐字节一致 |
| clip、expired | 出生后 375 毫秒，右槽裁剪范围为 `[664,740) × [242,294)`。12 颗中只有序号 0、3、4、6 各贡献 4、4、2、4 个像素。第 4 号跨越上沿，9 和 11 从 740 处开始，均被外层按钮裁掉。500 毫秒时归零 |

[独立像素检查](pixels.py)用布局判据、原始掩码和粒子数据重算矩形，分别检查提交顺序与全图颜色。通道参考值为 `(src × a + dst × (255 - a) + 127) // 255`。透明跳过，清屏和不透明写精确，叠加半透明层时按上下界分别混合再各放宽一个通道量化单位。几何不扩张，输出 alpha 恒为 255。源与包的对应读回逐字节相等。

## 隔离复测

使用 Python 3.11+、MSVC v143、CMake、Ninja、DXC、.NET SDK 10 和 RFTYPE-03 完整声明，`types.json` 旁须有 `Nova.Types.g.cs`。先按[协作规程](../../../../docs/engineering/COLLABORATION.md)登记全新的仓外输出目录。准备阶段登记 `Windows-CoreCLR`。采集期间另登记 `Windows-D3D12`、`device:gpu-10de-24c9` 与 `device:gpu-01`，其他设备按实际编号登记。离线复核不需要占用它们。

```powershell
$dir = "tests/refactor/effects/compose"
$out = "E:/NovaRefFx02/replay"
$dotnet = "$env:LOCALAPPDATA/NovaEngine/dotnet-10.0.405/dotnet.exe"
$types = "E:/NovaRefSelection/run2/full/types.json"
python -B -X utf8 "$dir/run.py" --prepare-only --out "$out/build" --dotnet $dotnet --types $types --vs-root D:/UnityBuildTools2022
$prepared = (Get-FileHash "$out/build/prepared.json").Hash.ToLowerInvariant()
python -B -X utf8 "$dir/run.py" --prepared "$out/build" --pin $prepared --out "$out/capture" --dotnet $dotnet
$summary = (Get-FileHash "$out/capture/summary.json").Hash.ToLowerInvariant()
python -B -X utf8 "$dir/run.py" --verify "$out/capture" --pin $summary
python -B -X utf8 -m unittest discover -s $dir -p "test_*.py"
python -B -X utf8 "$dir/test_pixels.py" --evidence "$out/capture/pack/evidence" --negative-out "$out/negative"
python -B -X utf8 "$dir/test_install.py" --out "$out/install-check" --vs-root D:/UnityBuildTools2022
```

示例按本机路径从源码重建。复现首轮冻结的 RFUI-01 原生服务时，在准备命令追加 `--ui-root C:/NovaUi1d01/RFUI-01-r01`。工具未自动找到着色器编译器时用 `--dxc` 指定位置。仅当上一阶段成功后才记录其摘要。复查已有结果时使用归档的原始摘要，不根据待查文件重新认证。

像素反例单独复制归档。把错序帧换回正常图、取消嵌套裁剪、改掉交叠处命中、改动恢复帧一个通道的最低位，都必须被识别。原记录仍须能通过复查。

本轮覆盖 Windows x64、DirectWrite 和 D3D12。显卡读回来自测试窗口，点击由程序调用 UI 会话。直绘 DLL 以及故障、原始像素和追踪的保存逻辑只用于样本。硬件输入、其他平台、有图案的多纹素裁剪、组透明和设备性能预算需分别验证。
