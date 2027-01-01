# 双作玩家档的结构定义解码次数

按 [PLROUND-03](../../../../specs/012-game/work.md) 和[构建与运行](../../../../specs/012-game/data-model.md)分游戏、阶段和 A/B 记录。仅针对 Windows x64 独立试验身份 pack。复用 [v2 诊断件](../performance/README.md) 的业务 DLL、宿主契约、签名和同批 SDK。原件只读，无须签发、启动宿主或访问窗口、GPU。

## 计数边界

- 两款游戏的 SceneClient 通过 PackReader 分别取得启动和完整内容，均调用 PreviewLoader.Decode。即使两次输入相同，也分别记录实际解码。已知调用点只用于定位，后续阶段不预设应有次数。
- 按 SDK 清单校验七份读取器源码，以原 NOVA_PACK_ONLY 配置和配套 Game.Types.dll 编译仓外 Nova.Assets.dll。仅给 [AssetGraph](../../../../engine/asset/preview/AssetGraph.cs) 的完整定义循环插入内部记录。遵循 [PreviewLoader.Decoded](../../../../engine/bridges/resources/PreviewLoader.cs) 的定义边界。在非 meta 定义的 SourceJson.Read 前记尝试。JSON 和 AssetReader.Read 及收录均成功才记成功，异常记失败并原样抛出。重复解码计入，排除目录、身份账、清单、声明、PNG、meta、存档和错误定位扫描。跨定义校验失败不能推出单份定义解码失败。
- [独立 CPU 驱动](Measure.cs) 沿用[帧输入协议](../port_rules/Program.cs)和[星潮受控路线](../badge_early/Early.cs)。每版本独立进程、独立存档。调用现有业务 DLL 的 Start、Update、Presented 和 Dispose。固定 10 ms 逻辑步，回执为驱动递增序号，校验精灵命令。受控进程没有实时展示时钟。插桩采集调用栈、QPC 顺序及文件散列，只用于定位，不能据此推断正式帧耗时或长帧原因。
- 星潮分别计 Start、首次 Update、出击按下与松开、场景切入、战斗 1 至 2499 步。LRLRLRLR 路线第 2500 步单记结算，检查返回按钮和徽章面板，随后按下、松开返回按钮并确认机库。未领取徽章。星港分阶段覆盖首次逻辑、换语、起飞、飞行、下降。每个阶段从对应标记起到下一标记前，含本阶段的 Update 和 Presented。
- 对照夹具只接受一个 startup 场景和一个 startup 预制体。每张图逐文件核对散列。启动须解码两张图。游戏释放后才跑负例，在独立内存字典把排序第二份定义换成单字节左花括号。要求第一份成功、第二份报 invalid_json 并定位准确，读包器复查磁盘输入。负例单列 negative。

## 运行与复核

仓库根使用 Python 3.11+、Windows CNG、.NET SDK 10.0.405、10.0.16 引用程序集和运行时。每次运行使用仓外新目录，失败目录原样保留。以第 96 轮独立交接的 verified.json 摘要为例。

~~~powershell
$tool = 'tests/play/desktop/parse_cost/run.py'
$pin = 'b809304489871e92553ead417b0ed87f07a6b0bdc78064717de939d8523edd28'
$game = 'Starfall'
$out = "E:/Nova96-parse/$game-01"
python -I -B -S -X utf8 $tool $out --game $game --verified E:/Nova96-perf/verified.json --pin $pin --sdk E:/Nova96-build/kit02/NovaApplicationSDK --dotnet C:/NovaRFFlowRun/private/dotnet.exe
python -I -B -S -X utf8 $tool $out --check $reportPin
python -I -B -S -X utf8 tests/play/desktop/parse_cost/test_parse_cost.py
~~~

星港将 $game 改为 Starport 后重新设置 $out。独立保存每次记录打印的 pin，复核时作为 $reportPin 传入。查看 report.json 的 cases.A.phases 与 cases.B.phases，逐阶段列 graphs、frames、attempts、succeeded、failed 和 definitions。A.log、B.log 保留完整解码事件、堆栈、输入点、精灵证据和帧号。回放核对签名、模块、SDK、插桩、原始事件顺序、路线、状态和文件摘要。仅需保留的整组目录、工具及外存报告摘要，无须原安装或 .NET 进程。

[编辑态增量对照](../../edit/scale/README.md)另按[编辑契约](../../../../specs/012-game/contracts/edit.md)对 Python 和 C# 分列读盘、解析与无关定义数。上述受控 pack 数据不可代入编辑、长稳实窗或其他平台。
