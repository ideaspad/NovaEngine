# R01 集成整改与实测

2026-12-30，基线 `22c2d9210b00ccef98041f6439591b8ba08c12de` 加开工时的 183 个已修改和 61 个未跟踪文件。32 名子代理与集成负责人按路径分工。原始差异和反例保存在仓外，未提交或清理其他人的工作。范围见[影响与迁移约定](../specs/010-library/contracts/integration-r01.md)。本记录沿用 SPEC-010 和上轮编号，不替代任务签收。

## 实测到的开发闭环

[五文件游戏](../tests/library/gameplay/Game.cs)由项目自写 Game.cs、Player.cs、project.h 以及安装 SDK 里的 [Nova.Game.cs](../sdk/csharp/Nova.Game.cs)、[Nova.Game.cpp](../sdk/csharp/Nova.Game.cpp) 组成。最后一个文件作为 project.cpp。开发者在 Game2D.Update 中按帧读输入，修改自己的对象，提交带标签、仿射变换和颜色的绘制命令，按需请求内容版本。示例没有自写 native.cpp。用鼠标分别点两个色块可让各自右移 4 像素，空格切换内容，再按一次切回。红色系与绿色系来自实际纹理版次。

| 验证层 | 在这台机器上检查的行为 | 结果与边界 |
|---|---|---|
| 仓外安装与消费 | [run.py](../tests/library/gameplay/run.py) 安装并移动 Runtime、World、Resources、Halo、Language 和 CoreCLR，构建独立 Game.dll 与[原生消费者](../tests/library/managed_game_host/main.cpp)，现烘 Windows Shipping ABI 3 首包 | 两次启动，6 帧共 12 条 SceneDraw。固定实体与组件身份，切片 7、首像素、标签和位置正确。重启后位置复位，注册号更新。错误兼容摘要和交付摘要各自被拒并完成清理 |
| Windows x64 | [窗口回归](../tests/library/gameplay/windows.py) 核验包清单和窗口 PID，在 125% 缩放下发送鼠标和空格窗口消息，核对桌面合成后 8 个像素、呈现记录与退出 | NVIDIA D3D12、应用本地 CoreCLR、Shipping Managed。33 帧，8 次输入与 8 条游戏回执，颜色由红到绿再到红。位置保持、资源引用归零、进程退出 0。消息注入不证明物理输入延迟 |
| 桌面 Web | [浏览器回归](../tests/library/gameplay/web.cjs) 在全新 Chrome 配置中仅提供回执锁定的构建结果，通过 Playwright 驱动未改写的游戏，按截图逐像素检测两段边界 | Chrome 159、WebGL2、Shipping Managed。初始 x 为 24、234，点击后依次为 28、234 和 28、238。首次切换时服务器对 q/startup.pack 返回 503，旧图仍在。500ms 重试恢复绿色，不需再次按键。调用 WEBGL_lose_context 丢失和恢复上下文，位置和版本未丢，下一次点击仍可移动到 32、238，再切回红色。第 88 帧退出成功 |
| 构建组合 | 另一个八文件嵌套项目，Windows/Web × Native/Managed × Development/Shipping | 8 包、515 个文件，通过编译链接、矩阵与归档复核。移除 C# 或 C++ 子依赖分别触发 CS0103、LNK2019，未发布残包。这组早于最后一次图形预算变更。上两行互动包均已按新图形库重建 |

两套平台包复用了同一组既有 V05 资源。独立消费者单独重烘内容，走 World 实体事务及 CPU 提交。正式平台走共享 [frame.cpp](../templates/library/shared/frame.cpp) 的 DirectDraw 和图形后端，不会自动把每个托管对象转换成持久 World 实体。原来只提交透明度的项目保留单个居中图元路径。

当前托管模板每帧要求 1 到 128 条精灵命令，成功请求退出除外。每个实例跟踪一项纹理键，使用两个兼容目录、单视口和内置资源。语言底层仍依赖 Halo。生成类型、注册组件、运行时挂载及正式模板有各自的支持范围。单独生成自定义类型不会赋予该模板任意脚本组件、物理、音频、UI 或多材质能力。CORE 的回归通过也不表示这些模块已全部接入新 LIB。

## 可复现问题和模块整改

下表的 01 到 32 对应审查方向，设备、CPU 夹具与源码检查分开计。相同测试在不同工具链下复跑不累加为独立用例。

| 编号与范围 | 实现变化和验收证据 |
|---|---|
| 01 LBBASE | Web 验证宿主即使记录 firstError 也排空和释放，再查旧令牌 Stale。真实 wasm32 Runtime 与 Node 下 4 个旧失败场景复现，修复后含重启的 6 种场景通过。 |
| 02–03 LBFRAME | Android 原生与托管宿主在停止 Pending 时保留窗口所有权并让出执行，超过 1024 轮还能收尾。修复启动失败回收、输入满载和恢复。Windows 处理回执压力和正常请求停止，独立窗口试验 133 条边沿与回执对齐，错误取消仍以非零退出。 |
| 04 LBMOD | 注册生成器拒绝每个作用域分段中的 C++ 保留字。92 个关键字、736 个位置组合。修正模块清单和 CMake 组件导入失败后的残留，重测移除、缺链接与恢复。 |
| 05 LBTYPE | 按声明的十进制边界检查源值，再按字段类型编码。0.1 与 0.7 显式边界通过，0.70000000000000000001 越界。Windows/Web 同一合法 Prefab 字节一致，另做 3328 次边界比较。 |
| 06 LBWORLD | 新增 StageTransform，复用实体与组件，支持回滚。悬空弱引用不再阻断无关字段的编辑，主动写入失效引用仍拒绝。独立 SDK 消费者连续 240 次变换。槽索引、去重与稀疏字段事务减少全量复制。 |
| 07 LBWORLD / LBCOOK | v1 无法唯一寻址同型实例，烘焙与目录回读均拒绝同一节点上的重复类型，精确定位 nodes[0].components[1].typeGuid。已有歧义输入需要拆分并重烘。 |
| 08 LBWORLD | 同一来源租约、键和版本复用读取与持有。原来在第 4096 条前耗尽读者，新测覆盖 4096 和 65536 条的 CPU 直提。保留伪造、过期和回滚反例。 |
| 09 LBLANG | 支持 --types-only 生成独立 Marker。Session.HaloCreate、BeginRequest 的令牌从 out 改成 ref，首次调用先初始化 default。迁移调用方，复现旧令牌丢失后验证失败重用仍可销毁原对象。 |
| 10 CoreCLR | Windows 正常 RequestStop 和错误取消分别退出 0、5。新增通用游戏帧桥和异常隔离。托管夹具预热后 1 万帧当前线程分配 0 字节，未测整个进程的分配或全部跨界拷贝。 |
| 11 LBASSET | 引用索引与复制共用类型化字段路径，覆盖嵌套、重定向与跨命名空间。原例 image 指向尾号 0035，组件仍指向 0012。复测两处均指向 0035 且保留 localId 7。工具不追改旧副本。 |
| 12 LBCOOK / LBSHIP | Shipping 默认 ABI 3，Development 1。补空子目录变化检测。自有 Host 可用 application.sources 与 link --resources，平台套件按项目源路径与摘要构建。Windows 和 Emscripten/Node 挂载首包、读取纹理、拒绝坏包。Resources 单独安装，自有 Host 入口仍有模块限制。 |
| 13 LBRES 请求 | 首次包校验可被不同块的请求共享，同时保留取消和重试隔离。5304 字节冷包的 8 张票总读取从 42432 降为 5864 字节，另重复 12 轮。 |
| 14 LBRES 设备 | 首用记录只在成功提交后回收不再跟踪的历史，淘汰后查询返回不可用。6 槽循环 1 万轮无残留读者。SetUploadBudget 让同一轮预热、候选及按需上传共用字节和任务额度。限 2 个任务的 CPU 对照试验从 6 张变为 2 张共 12 字节。 |
| 15 LBDEV | 同一 Runtime 的控制者互斥。调试控制器断连只撤销对应注入输入，保留物理输入。验证独占和序号、取消与重连。 |
| 16 LBTRACE | v2 先取像素数，再按至多 4096 像素分块。保留单响应 65536 字节限制。C++ 通道实测 129×128 合成图、分块校验与区域反查。另以 Python 合成 1920×1080 分 507 次验证解码。大图仍须调整像素存储预算，移动目标元数据不代表设备读回。 |
| 17 Windows | 备用内容暂缺时按 125ms 至 2s 退避，避免无候选时持续整帧读回。真实 Runtime 与资源层执行 Windows/Web 两档重试，另测 D3D12 成功切换。 |
| 18 Android | build --application-id 可按项目指定包名并纳入构建与验包。原生 com.example.orchard 和托管 com.example.horizon 的未签名 APK 通过包名、启动类和最低 API 检查，复用既有 ARM64 宿主与内容。默认身份兼容，调试签名不计为发行。未并装或覆盖升级。 |
| 19 iOS | 三指关闭手势只在开发档启用，原生和托管入口同步。核对坐标、宿主、离线内容准备与完整工程清单。未在 Mac 构建签名或运行真机。 |
| 20 Web | 启动只取 P 的三份必需文件。旧反例缺 P 或 Q 的 onDemand.pack 时 0 帧，修复后两例均启动并运行 2 帧。另有上述真实浏览器延迟加载、503 恢复、重绑和重绘。未验证移动浏览器。 |
| 21 LBAUDIT | 仓库检查不能单凭 Done 放行。要求四端制品清单和摘要、移动 Web 8 格及退役后 13 项复跑记录和摘要，同步核对调用方、版本与输出。正向放行测试使用合成记录。 |
| 22 安装 | 修正 Shipping 来源解析裁剪与组件查找失败后的 CMake 目标污染。验证隔离安装、缺件、组合导入和符号。使用者仍需匹配平台、档位与 ABI。 |
| 23 Foundation | 归还失败先保留真实账本，成功重试只记一次。分配大小直方图、账本和快照对齐。Foundation 9158、Diagnostics 1058、带 UI 的 Wave 13082 项检查，使用 NullDevice。 |
| 24 CORE Jobs / PAL | 汇总指标先加锁，推迟的槽位公平调度，过期、取消和超额请求先校验再分配载荷。作业与平台测试通过。 |
| 25 CORE Runtime2D | 固定步提交、较新请求发布后拒绝旧结果。设备重绑须成功 RenderFrame 后恢复输入。无 UI 的 5 个目标与启用 RmlUi 的主套件、输入事务通过。 |
| 26 RHI | Vulkan 持有图像时保留可重试状态，重配和获取避免阻塞。实际 VulkanDevice 配模拟驱动，覆盖分配失败、同窗重配和交换链恢复，另编译 Android NDK 目标。 |
| 27 Renderer | 记录 drawCalls、vertexBytes、peakVertexBytes，减少重复顶点复制。65536 个四边形的 CPU 记录为 18 MiB。单纹理后端 A/B/A 仍是三次绘制，未实现跨纹理单次提交。 |
| 28 CORE UI | 候选语言、回退文案、模型和窗口更新在提交前验证。旧实现用同一反例失败。修复后缺键返回 NotFound，保留旧版本，补译后可重试。RmlUi 6.1 与独立栈 25 组 6863 项通过，daScript 关闭。 |
| 29 CORE 表现 | 按节点分开暂存粒子事件，复核从错误的 0、5 恢复为 2、3。CPU 路径不再以标签冒计 GPU 绘制。NullDevice 的桥接、回滚与等价性测试通过。 |
| 30 输入 | 校准按活动配置生效，整套替换失败保持旧配置。四端壳传递有符号像素与有效位，Windows 和 Web 验证真实画面，移动壳按宿主与编译证据计。 |
| 31 诊断 | 固定池跳过数量按实际事件统计。现行旧预算允许 3 个 RSS 点做离线诊断。保留该口径，新增中间峰值、间断与冒充设备结果的拒绝测试。 |
| 32 CI | 固定关键根目录、模块、测试和历史用例清单，验证删除或跳过无法静默通过。复测普通与优化模式。引擎主机检查、独立安装、真实呈现与设备签收分列。 |

### 性能读数

同机合成 Tag 场景，固定其余对象文件，仅替换 World 提交实现，交替测量。1 万实体的 9 次提交中位数从 133.5142 ms 降到 8.6257 ms，单字段更新的批内均值中位数从 1.3214 ms 降到 0.0409 ms。结构变更仍可能复制候选表，层级、移除和校验也可能遍历全局。该数字只描述本机 CPU 的提交阶段。

## 复核方式

工作目录为仓库根。Windows 10 x64，PowerShell 7，集成安装使用 MSVC 19.44、CMake 4.5.2、Ninja、.NET SDK 10.0.405 与运行时 10.0.16。局部分项另用 MSVC 19.52 和 .NET 11。脚本独立执行使用 Python 3.15，主机矩阵使用 Python 3.12。桌面浏览器由 Node 26、playwright-core 与 pngjs 驱动。

在带有 x64 v143、Python、CMake 和 Ninja 的开发环境执行下列命令。$work 指向新的仓外目录，$dotnet 指向含 dotnet.exe 的 .NET 10 SDK 根，$vs 是 VS 2022 安装根。复测须为每个构建选择新目录。

~~~powershell
python scripts/check_docs.py
python -B -m unittest discover -s scripts -p "test_*.py"
python -B tests/library/embed/run_isolated.py "$work/iso" --vs-root $vs
python -B tests/library/frame/lifecycle/run_lifecycle.py --sdk "$work/iso/Q" --out "$work/life" --vs-root $vs
python -B tests/library/modules/run_modules.py --sdk "$work/iso/Q" --out "$work/mod" --vs-root $vs
python -B tests/library/gameplay/run.py --out "$work/g4" --dotnet $dotnet
cmake --install "$work/g4/halo" --prefix "$work/halo"
python -B tests/library/language/run_isolated.py --runtime "$work/iso/Q" --halo "$work/halo" --work "$work/language" --vs-root $vs
$env:PYTHONPATH = (Resolve-Path tools/project_builder).Path
python -B tests/library/language/desktop/build_sdk.py --repo (Get-Location).Path --work "$work/desktop" --vs-root $vs
$pkg = "$work/desktop/installed"
python -B tests/library/language/lifetime/run_lifetime.py --runtime $pkg --halo $pkg --language $pkg --clr $pkg --vs-root $vs --work "$work/lifetime"
python -B scripts/library/check_lib_readiness.py --gate-mode release --json
~~~

run.py 生成的 `g4/game` 是可直接传给平台工具 `build --project` 的五文件目录。平台套件另需与目标匹配的 SDK、两份兼容的 V05 内容、构建工具及各自摘要。用 [平台构建入口](../tools/project_builder/nova_platform.py) 导出并迁移工具套件，再用已导出套件的脚本构建。两个目录都需要相同纹理键和切片。示例按红色首包和绿色备选内容验证像素。

下列 $win 和 $web 是各自包含 receipt.json 和 app 子目录的完整包根。使用有图形的独占桌面，确保应用窗口可见。最后三个工具参数依次为 Chrome 可执行文件、playwright-core 包目录和 pngjs 包目录的绝对路径。Web 驱动创建临时回环服务，503 是故障注入的预期响应。

~~~powershell
python -B tests/library/gameplay/windows.py $win 815e532a4cf0cdbad8ab415f216f4529efd76ad11e8c1d2a94684a1ff5f35266 "$work/switchWin.log"
node tests/library/gameplay/web.cjs $web 493b76f110c108332846748a3ef4e8c6df6df0a2429e53381f5260cbfb05e588 $chrome $playwright $pngjs "$work/webDevice"
~~~

以上摘要只适用于本次两份包。另行构建后应从独立交付记录取新摘要。两份 ZIP 已逐项回读，将其解压到含中文和空格的异地目录后复跑，Windows 41 帧、Web 83 帧再次通过。测试关注可见结果、交互和收尾，帧计数仅表示各次运行长度，不能作帧率依据。早期自动化未定位到测试窗口，另有一次私有桌面提交但无法呈现。两次都不计为成功。正式测试校验所属进程和可见桌面像素，拒绝只看退出码。

## 集成结果与未关闭项

- 独立安装、生命周期、模块移除恢复、语言隔离和 CoreCLR 多实例及成本回归通过。隔离语言套件检查 22 个 V04、53 个 UTF-8 案例及取消清理。正常打包、故障注入、工具诊断均分开留证。
- 主机首轮 42 步中 6 步未通过，包含工作区文档计数变化、Resources 和历史测试程序缺失、Android 旧断言、iOS 调用已移除接口，以及更新数据与生成器版本不一致。保留原记录，按同版 SDK 重烘 10 份更新，保持资源包和目录字节不变。6 个套件加受影响的 2 个平台套件独立复跑 947 项全部通过。历史输入中 14 个案例使用重建材料。
- 随后在新目录执行 `& E:/NovaFix32-f17b/Use-NovaHost.ps1 -Work E:/NovaFix32-R01/verified -Run`。单次回归中的 21 套 unittest 共 1727 项通过，无跳过。其中 tests/library 为 1441 项。另行执行的压力测试为 Runtime 4157 项、World 20120 项检查。逐步记录在 `verified/host-20261230-110030`。主机回归预期发行检查保持阻塞。
- 工程检查 14/14 通过。发行模式返回 2、BLOCKED。仍缺 LBPORT-03、LBSHIP-02、04、05 的所需设备证据和同版四端清单。TASK-010-07、13、14 未关闭。67 个调用方待迁移，35 个待重定位。旧生产入口保持，缺少退役后 13 项复测与独立摘要。LBAUDIT-01 和 02 不能签收。
- 本次修改了公开结构与 SDK 调用方式。Runtime 版本升为 2，语言表 ABI 仍为 1，Shipping 内容 ABI 使用 3。头、库、生成代码、桥接、托管程序集和消费者须整套重建。CORE 部分统计与内存结构也改变布局。旧副本需显式核查引用。
- 一次 .NET 11 首次使用报告安装本地 HTTPS 开发证书，未执行信任操作。后续新增测试禁用自动生成。Android 参考程序集和托管构建仍观察到 CS1701、XA1040 警告。未动签名材料或执行设备部署。

本机证据根为 `E:/NovaFix32-R01`，分项目录为 `E:/NovaFix32-f01` 至 `E:/NovaFix32-f32` 及其后缀目录。仓外目录不作为仓库签收材料。交付版两端构建命令见 `E:/NovaFix32-f21-switch/commands.txt`，主机初次结果与独立复测摘要见 `E:/NovaFix32-f17b/42-steps.csv`。
