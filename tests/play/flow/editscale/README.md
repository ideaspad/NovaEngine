# PLRACE 在正式工程上衡量一次改值

[实施计划](../../../../specs/012-game/plan.md)要求在 08 接入两款游戏后，分开记录常驻会话与冷启。[编辑契约](../../../../specs/012-game/contracts/edit.md)沿用 PLEDIT-03 的扩大检查和失败恢复。这里从同一 SDK 的两个开发安装目录取场景文件与七个程序集，复制到独立目录，源游戏、安装物和原有[四档规模回归](../../edit/scale/README.md)均保留。

## 运行和复核

使用 Windows x64、Python 3.11 及以上、.NET SDK 10.0.405 和 .NET 10.0.16。在仓库根目录准备 PowerShell 变量。$sdk 是已核对的应用 SDK 安装目录，$pin 是交付方提供的 application-sdk.json SHA-256，$fall 与 $port 是未改过的 preview 可执行文件所在目录，$dotnet 是 dotnet.exe。$out 存报告和编译输出，$sources 存源副本，二者须为仓外未创建的互相独立目录。源副本放在允许读取每个文件 USN 的 NTFS 卷上，否则交易版本核对会明确拒绝。所有写入仅发生在这两个目录。

~~~powershell
python -I -B -S -X utf8 tests/play/flow/editscale/run.py `
  --sdk "$sdk" --sdk-pin "$pin" --starfall "$fall" --starport "$port" `
  --dotnet "$dotnet" --out "$out" --sources "$sources"
if ($LASTEXITCODE) { throw "Edit comparison failed" }
$reportPin = (Get-FileHash "$out/summary.json" -Algorithm SHA256).Hash.ToLowerInvariant()
python -I -B -S -X utf8 tests/play/flow/editscale/verify.py "$out" `
  --pin "$reportPin" --starfall "$fall" --starport "$port"
~~~

独立接收时用单独给出的报告摘要替代上例刚生成的值。若只需离线复算原始记录，可在 verify.py 上同时省去两款应用目录。快速自测在 run.py 上追加 `--counts 0 4 --turns 2`。尚在组合安装时也可将两份由正式工程 Application/Project 生成的 preview 会话目录作为输入，配套传 RuntimeSDK 与 runtime-sdk.json 摘要。报告保留输入类别，不能混用会话和应用。

## 怎样读数据

每款先离线编译一次控制台。每档只启动一次 .NET 工作进程。每次改动在同一 PID 中执行，星潮按放置号 18 单独往返调整 40 和 80，新增初始覆盖单列。星港切换 18 的中文地面宽度 378 和 420。16 与 17 的真实组件值及三架飞船半秒的位移必须保持预期。模板数默认 0 和 4,000。普通改值五次，保持长度和最后修改时间不变，按档取中位数，所有样本保留在 samples.jsonl.gz。

| 记录 | 实际边界 |
| --- | --- |
| processMs 和 cold.ms | 启动新工作进程到返回第一行，以及其中初次调用公开 ProjectScene.Load 和推进半秒的时间。每组合各一笔，没有清操作系统缓存 |
| clientMs | 在常驻进程中重新调用 ProjectScene.Load 生成一份新 World 的时间。这条高层入口每次重新创建读者 |
| csharp 和 csharpFull | 同一 PreviewLoader 使用有效快照或显式去掉索引。ScenePreview 在发布前校验，挂载生成工厂的组件，推进半秒。另报 prepare、verify 耗时和当前线程托管分配 |
| python 和 pythonFull | 同一 SourceSession 刷新，或先 clear_index 再刷新。包含字段解析，无物理帧 |
| checkedMs 和 scopeMs | 对刚通过验证且未继续写入的相同内容，分别做完整目录盘点与只复核选中读取集的诊断对照。后者会漏掉闭包外变化，不能用来发布普通编辑 |
| ledgerMs | 独立重读两次身份账并做摘要、比对的成本。未包括建索引和交易加锁，不能直接从总耗时相减 |

inventory 是每轮检查的文件及元数据项数，reads 含重复验证，parsed 单独计算结构化定义解码。原始记录保留每个文件的读取与解码顺序。没有收到变化通知时也检查同字节替换、目录移动、断引用、无关模板等长同时间戳越界及修复。等字节换版要让原交易版本失效，即便运行时内容摘要不变。坏候选保留旧实例，旧的发布请求同时失效。只有从新读到且验证成功的候选才能恢复。

该实验限开发档的 CPU 读取与逻辑步。运行宿主实际 F5、纹理更新、用户可见画面、发行安装、玩家玩法和异机复验另行取证。
