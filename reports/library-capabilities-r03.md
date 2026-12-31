# R03 从自有工程到发行的代码审查

2026-12-30，LBAUDIT-02-R03-a32。基线为 `22c2d92` 叠加已交接的 565 份工作区差异，再核本轮并发修改。范围是 [SPEC-010](../specs/010-library/spec.md) 的公开库、C# 游戏入口、生成工具和平台宿主。按[本轮约定](../specs/010-library/contracts/integration-r03.md)复查。“默认宿主”指 `nova_platform.py` 导出的模板。原生调用方可自行装配更多模块。

**结论**　普通开发者已能用自己的图片制作单版本内容，控制游戏流程，调用精灵、对象、按钮、粒子和坐标变换接口。适合以点击为主、画面规模可控的二维游戏。选择引擎前应先确认输入种类、文字需求、同屏对象数和发布目标。若需要连续拖动、多点摇杆、动态中文对话或实时开发检查，默认 C# 工程仍有接口缺口。跨端正式发行尚未通过。

## 一帧实际经过哪些代码

1. [内容构建](../samples/library/cook_game.py)读取自有 PNG 清单，生成 GUID、纹理表和目标档位的启动包。[平台构建器](../tools/project_builder/nova_builder/platform.py)核对源码、SDK、工具和内容，再调用对应平台编译器。应用源码与烘焙素材分开交付。
2. [应用启动](../templates/library/shared/application.cpp)的 `Open` 创建 Runtime，启动 Resources 和 World，挂载首版、打开显示设备、绑定游戏并跟踪纹理。[Circuit 入口](../samples/library/Circuit/Game.cs)用 `Desktop.Game.Enter` 注册工厂，实例持有解谜状态、控件和粒子池。
3. [帧执行](../templates/library/shared/frame.cpp)的 `Tick` 先检查目标，再开帧。输入经 `RouteInput → project::Play → NovaGameInput` 到达 [GameFrame](../sdk/csharp/Nova.Game.cs)。游戏自行推进规则。[原生桥](../sdk/csharp/Nova.Game.cpp)校验纹理槽、变换和对象号，随后宿主调用 [SyncWorldObjects](../templates/library/shared/world_objects.hpp) 更新实体。
4. 提交时按使用的槽借用资源，按提交顺序构造 `DirectDraw`，交给 [NovaGraphics](../engine/rendering/library/src/graphics.cpp)。绘制后释放借用，收帧并核对帧、目录、设备、目标代次、提交序号和呈现状态。图形提交发生在玩法更新之后，失败不会自动回滚业务状态。

## 能力矩阵

“接通”表示普通工程已有调用路径。“局部”表示仅有部分功能或原生独立消费者。下表基于实际代码，独立实测范围在后文分列。

| 能力与用例 | 实际可用范围 | 最小反例或使用条件 |
| --- | --- | --- |
| 工程与资源，TEST-010-08/09 | **接通**。单张 PNG 即可冷构建，主版本 `p` 必需，可省 `q` 和 `onDemand.pack`。双版本须兼容且内容不同。[资源目录](../tools/asset_baker/nova_baker/library_catalog.py)保留完整分组语义。 | `cook_game.py` 面向新建纹理工程。未指定 GUID 时，改动键会改变初始 GUID。长期编辑需保存身份历史。每次按新键重建不能保证旧引用可用。 |
| 游戏源码与模块，TEST-010-01/03/04 | **局部**。[源码检查](../tools/project_builder/nova_builder/platform.py)支持嵌套源码，要求 `project.h`、`project.cpp` 和对应的 `Game.cs` 或 `native.cpp`。[类型生成用例](../tests/library/metadata/multiple/run_multiple.py)包含第二种类型。 | 源目录多一个 `game.csproj` 或 `data/rules.json` 即被拒。独立[轻量链接器](../tools/project_builder/nova_builder/library_export.py)的 `_plan` 只支持自定义 Host 下的 RuntimeCore 和可选 Resources。普通托管桥 `Supports` 固定返回 false，未自动注册项目组件类型。 |
| 语言与生命周期，TEST-010-02/06 | **接通**。[NovaLanguage 安装](../engine/scripting/language/CMakeLists.txt)可关闭 Halo。游戏通过 `Update`、`Deliver`、`Settle`、`Stop` 接收回调，可注册 `GameFailure` 异常报告。 | 去除 Halo 要用同版 `--no-halo` SDK 和匹配的托管、原生桥。默认保留旧消费者选项。异常回调不涵盖所有原生失败。 |
| World、层级与 Prefab，TEST-010-05 | **局部**。非零 `objectId` 连续提交时能保留实体并修改变换。原生 [World](../engine/scene/library/public/nova/world.hpp) 和 [Prefab](../engine/scene/library/public/nova/world_prefab.hpp) 支持组件、父子关系和实例化。 | 隐藏对象导致一帧漏交时，原生实体退役，重新提交同号会新建实体。C# 的 `GameObject2D` 没有暴露原生组件编辑、Prefab 实例化、快照或多 World 选择。矩阵相乘只组合坐标。 |
| 画面与相机，TEST-010-05/13 | **局部**。[Spatial](../sdk/csharp/Nova.Spatial.cs) 提供锚点、逆变换、设计视口和相机变换。[原生提交](../engine/scene/library/public/nova/world_draw.hpp)有分区和多视口。 | [模板协议](../templates/library/shared/project.hpp)每帧最多 128 个精灵、项目最多 16 个纹理槽。模板只建一个全屏 `DrawView`。坐标换算不产生独立裁剪区、离屏纹理或第二路相机输出。直接逐格画 12 × 12 个格子已需 144 条命令。 |
| 输入与 UI，TEST-010-02/13 | **局部**。[UiContext](../sdk/csharp/Nova.UI.cs) 支持覆盖命中、禁用、捕获和逐事件点击顺序。[Circuit 控件](../samples/library/Circuit/Controls.cs)按释放顺序处理方向、撤销和重置。 | `EdgeKind` 只有按下、松开、捕获、解除捕获。无法从按下抬起两点还原持续移动轨迹。64 条输入边沿容量不代表宿主已接通 64 个设备按键或多点触摸。 |
| 文字与布局，PRD-003 | **局部**。[Starport](../samples/library/Starport/Game.cs) 按语言挑选标题和按钮纹理。Circuit 用游戏侧图形绘制计数。 | 给定任意玩家昵称，默认接口没有从字符串到字体选择、断行、塑形与渲染的完整通路。`Session.CopyUtf8` 负责传输。旧 [complex_text.cpp](../engine/localization/complex_text.cpp) 和 [RmlUi 桥](../engine/bridges/ui_presentation/ui_presentation_rmlui_host.hpp)不能证明该宿主支持动态中文输入和排版。 |
| 动画、特效与表现，PRD-005 | **局部**。[VfxPool 与 VfxEmitter](../sdk/csharp/Nova.Vfx.cs) 支持 CPU 粒子、定量发射与绘制预算。[Starfall](../samples/library/Starfall/Flight.cs) 用游戏时间驱动旋转、闪烁和护盾。 | [World.Advance](../engine/scene/library/src/world.cpp) 校验并累加推进次数。未在这条默认调用链看到按 World 采样骨骼、挂特效并将相同姿态送入 RmlUi 预览。[已有 Spine 桥](../engine/bridges/spine_2d/spine_2d_bridge.cpp)与[产品表现目标](../docs/product/PRD.md)需另用组合消费者验收。 |
| 驻留、版本与失效，TEST-010-10 | **局部**。首版挂载、双版候选、过期检查、读者释放和版本拒绝均有代码。[共享帧](../templates/library/shared/application.hpp)保留切版结果。 | 单版游戏请求 `ContentVersion = 1`，宿主报告 `Rejected / Unsupported` 并继续画首版。C# 只能比较期望值和 `ActiveContentVersion`，分不清尚在等待还是确定拒绝。未见向普通游戏暴露任意目录列表或按需纹理流式请求。 |
| 开发会话与追踪，TEST-010-11/12 | **局部**。[独立 Trace 库](../engine/bridges/trace/CMakeLists.txt)和[消费端](../tests/library/trace/CMakeLists.txt)可显式启用观察、输入控制和区域回查。 | 四端普通模板即使选择开发档也拒绝 `NovaGraphics_TRACE`。另一路 [session.cpp](../engine/bridges/dev_session/session.cpp) 校验 `halo::kTypeGuid`。无 Halo 游戏能运行，不能据此推断外部工具可以直接改写任意 C# 对象或按帧反查来源。 |
| 成本与回归，TEST-010-06/13/14 | **待验**。[Windows 宿主](../shells/windows_dx12/library/main.cpp) 输出帧数、资源与若干成本字段。 | [旧测量工程](../tests/library/platform/project/project.cpp)显式累加 `sdkCalls`、复制量和计时。新游戏桥只累加 `game.frames`，不能把其余字段初值 0 当成零分配、零复制或零耗时的实测。 |

### 设备和发布边界

| 目标 | 代码可达路径 | 尚缺的能力或证据 |
| --- | --- | --- |
| Windows | [Win32 消息](../shells/windows_dx12/library/window.cpp) 第 202–229 行处理空格和鼠标左键。[D3D12 模板](../templates/library/windows/CMakeLists.txt)可链接 CoreCLR。 | 无连续鼠标移动和任意键位映射。R02 Starfall 实测绑定旧包，不能代签本轮新包。 |
| Web | [页面宿主](../templates/library/web/main.js) 的 `keyboard`、`point` 处理空格和主指针，Esc 请求退出。[WebGL2 模板](../templates/library/web/CMakeLists.txt)与[构建器](../tools/project_builder/nova_builder/platform_web.py)支持 browser-wasm。 | 没有 `pointermove` 游戏事件。桌面成功不代表同一制品在 Android Chrome 和 iOS Safari 实测通过。 |
| Android | [托管 Activity](../engine/modules/managed/android/MainActivity.cs) 与 [NativeActivity](../shells/android/library/native_activity.cpp) 跟踪一个活动指针。[模板](../templates/library/android/CMakeLists.txt)可选 GLES3 或 Vulkan。 | 未见双指同时操作和持续移动。[构建器](../tools/project_builder/nova_builder/platform_android.py)显式标记 `signingMode = debug`，包括选择 `shipping` 编译档的路径。不能据此宣称完成正式签名或商店交付。 |
| iOS | [触摸入口](../engine/modules/managed/ios/AppDelegate.cs)按一个活动触点处理。[Metal 模板](../templates/library/ios/CMakeLists.txt)和 [NativeAOT、签名分支](../tools/project_builder/nova_builder/platform_ios.py)已有实现。 | 构建选项和宿主检查不能替代 Xcode 实编、合规签名、物理设备安装、输入和恢复验证。 |

历史结果参见 [R02 运行报告](library-integration-r02.md)。按 [LIB 任务表](../specs/010-library/work.md)，LBPORT-03、LBSHIP-02、LBSHIP-04、LBSHIP-05 和 LBAUDIT-01/02 仍需各自的验收证据。工程检查与[发行判定](../scripts/library/check_lib_readiness.py)分开。

### 明确由项目承担的能力

[架构 §4.2](../docs/architecture.md) 明确排除音频、二维物理、Tilemap、存档系统、自研动画等十类系统。它们影响选型，不作为本轮漏做的任务。需要音乐、跨会话保存、刚体碰撞或大型地图的项目须另行选择实现与验收方式。[Circuit](../samples/library/Circuit/Puzzle.cs) 把 9 × 7 地图放在字符串数组中，手写推箱规则，最多记录 256 步内存撤销。退出后不提供存档恢复。对现有 Spine 和 RmlUi 的接入要求另按产品范围评估。

## 本轮独立复核

Windows x64，Python 3.15.3，MSVC 14.52，Windows SDK 10.0.26100.0，.NET SDK 10.0.405。以下命令从仓库根执行，`$work` 为本轮独立仓外目录，`$net` 是 .NET 10 SDK 根目录。自建清单 `reed.json` 内容为 `{"namespace":"reed","textures":["green.png"]}`，同目录放一张独立生成的 2 × 2 RGBA 绿色 PNG。

```powershell
python -B samples/library/cook_game.py --manifest "$work/reed.json" --target windows --profile shipping --out "$work/cook1"
python -B -m unittest discover -s tests/library/gameplay -p "test_cook_game.py" -v
python -B -m unittest discover -s tests/library/platform -p "test_single_package.py" -v
python -B -m unittest discover -s tests/library/platform -p "test_platform_pack_slots.py" -v
python -B tests/library/platform/run_single_content_host.py --out "$work/single-host2"
python -B ci/library/verify_game.py --suite circuit --dotnet $net --out "$work/circuit1"
```

- 自有工程生成一个 `p` 目录，只有 `delivery.json`、`catalog.json`、136 字节的 `startup.pack`。没有额外的预览图、备用版本或按需包。平台预检接受。双版重复内容与只给备用目录缺少摘要均被拒绝。源码预检接受嵌套 C# 和头文件，拒绝额外的项目文件和 JSON。
- **发现并复测修复**。在两个独立副本中分别省略 `catalog.graph.startup` 或 `catalog.graph.onDemand` 数组，重新生成配套的目录版本和交付摘要。原 `platform._pair` 接受两份，`library_project.inspect_delivery` 对两份均返回 `catalog_invalid`，[原生图解析](../engine/asset/library/src/catalog_graph.cpp)也明确要求两个数组。修订后 `_check_pack_graph` 对原始工程仍通过，对两份缺项均报 `inconsistent catalog pack graph`。可省略的是按需文件，空分组仍须保留。
- [烘焙测试](../tests/library/gameplay/test_cook_game.py) 5 项、[单包测试](../tests/library/platform/test_single_package.py) 2 项通过。图校验刚更新时，旧 `test_single_content.py` 的简化夹具出现 1 项失败和 2 项错误。夹具更新、测试更名后重跑 [test_platform_pack_slots.py](../tests/library/platform/test_platform_pack_slots.py) 7 项通过，含重新生成目录的缺项反例。
- [CPU 宿主](../tests/library/platform/single_content_host.cpp)首次编译环境没有 UCRT 头文件。补齐 Windows SDK 头和库目录后编译运行通过，五次提交成功，三次请求缺失版本仍保持原实体，非法槽被拒，退出引用清零。此用例使用独立夹具、真实 Runtime、资源和 World，显示端为 CPU 捕获实现。
- [Circuit 规则和帧测试](../tests/library/circuit/frames/Frames.cs)通过。三关最短步数为 3、14、22。六组尺寸共 5,218 帧，最大 108 条精灵命令，峰值帧剩 20 条。测试核对命令和输入，不测实际 GPU 像素、帧率或设备延迟。本项未运行完整发行矩阵。

## 建议优先级

1. **发行前必须补证**。锁定同一工程和各目标回执，补齐 iOS、Android 双后端、移动 Web 与发行隔离。区分调试签名和发布签名。在真实新游戏桥上采集成本，未采集值显示为未知。
2. **扩大游戏类型前优先验证**。用单指持续拖动、双指分别操作、键盘改绑和动态中文昵称作为最小输入与排版场景。明确单版可用槽和切版终态，避免调用方无限等待。以无 Halo 工程检验同一实例的开发检查、追踪与发行剔除。
3. **扩展内容规模前先测边界**。用自定义类型的 Prefab、战斗与预览双视口、动态替换和资源丢失恢复组成一个普通托管消费者。记录精灵峰值、批次数、占用和失败时的对象状态，再判断是否需要调整接口和预算。
