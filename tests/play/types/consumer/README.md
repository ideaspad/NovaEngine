# PLTYPE-02、03　从项目类型到运行实例

[ProjectScene](../../../../sdk/packaging/authoring/SceneClient/ProjectScene.cs) 是创作客户端与本组测试共用的 C# 加载入口。调用者持有 World，选择场景键，并在成功换入场景后推进逻辑帧。生成的 ProjectFactory 负责构造和赋初值。读取器、工厂、项目声明和场景适配器使用同一套项目构建结果。

## 脱仓单次读取

将 [SceneClient](../../../../sdk/packaging/authoring/SceneClient/SceneClient.csproj)、[入口](../../../../sdk/packaging/authoring/SceneClient/Program.cs)和 ProjectScene.cs 三个文件复制到同一空目录。用 .NET 10 SDK 以及 [project_types.py](../../../../tools/binding_generator/project_types.py) 生成的同项目、同档 `bin` 构建。目录参数使用绝对路径。示例中的 `$preview` 和 `$pack` 均指构建结果根，`$template` 为三文件目录，`$work` 为新建的仓外工作目录。

```powershell
dotnet build "$template/SceneClient.csproj" -c Release -p:TypeBin="$preview/bin" -p:Profile=preview --artifacts-path "$work/preview" --output "$work/direct"
dotnet "$work/direct/SceneClient.dll" --key starfall:hangar --project "$preview/project"

dotnet build "$template/SceneClient.csproj" -c Release -p:TypeBin="$pack/bin" -p:Profile=pack --artifacts-path "$work/pack" --output "$work/player"
$factory = (Get-FileHash -LiteralPath "$pack/bin/Game.Factory.dll" -Algorithm SHA256).Hash.ToLowerInvariant()
dotnet "$work/player/SceneClient.dll" --key starfall:hangar --delivery "$bundle/delivery" --pin $revision --build-id $factory
```

星港使用 `starport:port` 和自己的配套构建结果。先用发布者保存的 `build.json` SHA-256 执行 `project_types.py --verify <构建根> --pin <已知摘要>`。本客户端约定用 Game.Factory.dll 的 SHA-256 作 [REF 打包](../../../../tools/asset_baker/nova_baker/ref_delivery.py)的 `build_id`，用项目声明摘要作 `types_sha256`，目标 windows，ABI 1。将发布者返回的 `contentRevision` 作为 `$revision`，仅分发 `delivery` 内的目录和内容包。构建清单、包摘要、类型声明和工厂摘要各有用途。

程序每次打开一个 World，运行 0.5 秒逻辑时间，标准输出写一行 UTF-8 JSON，脚本诊断走标准错误。退出 0 时 `items` 每项对应一个具有 `read` 和 `prefab` 权限的声明字段。按 `rootGuid`、`placement` 字符串数组、`node`、`component`、`typeGuid` 和 `field` 字符串定位。字段 `resolved` 是解析值，`layers` 从声明默认到生效来源，`value` 通过生成的 `ProjectFactory.ReadValue` 读取实际组件本帧的值，`dx` 是对象的实际横向位移。仅支持工厂已实现的 int32、uint32 和 float32。失败退出 2，读取 `code`、`message` 及可用的 `file`、`path`、`offset`。此客户端会加载项目程序集并运行游戏代码，应使用受信任的构建结果。

## 双游戏交叉复验

在仓库根运行，`$a` 和 `$b` 分别为两款游戏名，`$builds` 下有四个已生成的目录。交换两个游戏名，再选空的输出路径复验另一侧。

```powershell
$a = 'Starfall'
$b = 'Starport'
python -I -B -S -X utf8 tests/play/types/consumer/run.py --dotnet $dotnet --preview "$builds/preview-$a" --pack "$builds/pack-$a" --other-preview "$builds/preview-$b" --other-pack "$builds/pack-$b" --out "$work/consumer-$a"
```

- 可用 `--preview-pin`、`--pack-pin`、`--other-preview-pin`、`--other-pack-pin` 传入四份已知的构建清单摘要。省略时脚本以试验开始时的本地清单作基线，在结束时复查。缺少其他游戏构建会跳过对应的跨项目负例，输出 `crossGame` 明列实际输入。
- [run.py](run.py) 对照工具查询、强类型组件、默认值、显式值、别名和放置覆盖，核对两条读取路径上的来源、状态与位移。无效输入须保留已加载的场景，错档、错库和缺件在独立副本里以新进程复现。再次打开原始组合后继续验证。
- [scene_client.py](scene_client.py) 在含中文和空格的独立目录仅用三个模板文件编译，逐字段对照强类型测试，另验缺件、混用参数、错误场景和过期包标识。查看 `report.json` 及每档 `scene-client/checks` 下的命令、回复和诊断。
- 打包路径在移走本次打包输入目录后，启动只读包的新进程。这里覆盖本机托管逻辑、无窗口场景和实际包读取。画面、输入、设备性能及异机安装分别验收。

## 发行读取库的裁剪复验

[trim_client.py](trim_client.py) 采用与[读取器测量](../measurement/run.py)相同的 .NET 10.0.405、运行时与 ILLink 10.0.16。传入已保存的 `Microsoft.NET.ILLink.Tasks.10.0.16.nupkg`。脚本在外部目录校验包摘要并解出工具，仅对比本次测量的四个程序集。模板单次构建和执行无须此工具。

```powershell
python -I -B -S -X utf8 tests/play/types/consumer/trim_client.py --dotnet $dotnet --pack $pack --pin $packBuildPin --linker $linkerPackage --out "$work/trim-$a"
```

保留宿主和基础库，链接 `Game.Types`、`Game.Factory`、`Nova.Assets` 和 `Nova.SceneAssets`，无额外保留描述。各自按链接后的工厂摘要重新打包，移走私有源副本，再逐字段核对两次真实运行。旧版宿主通过反射读取 `Width`，链接器可能删除游戏本身未直接调用的 getter。仅在有配套历史构建和原始模板副本时可用 `--baseline-template` 锁定这一反例。当前版本要求两款均成功。报告保留全部裁剪警告，覆盖范围限于上述程序集，未裁剪应用宿主或框架。

## 单行 JSON 兼容性复验

客户端使用 `Utf8JsonWriter` 在内存中完成整条回复，成功后才写入标准输出。当前裁剪用例会拒绝 IL2075 和 IL2026 再现。[check_protocol.py](check_protocol.py) 可用保留的上一版 SDK2 模板和本版模板独立构建，将同一组请求放到相同的绝对路径执行，逐字节比较标准输出和错误流，同时检查退出码。上一版 `Program.cs` 的摘要固定在脚本中。

```powershell
python -I -B -S -X utf8 tests/play/types/consumer/check_protocol.py --dotnet $dotnet --previous $previousTemplate --sdk $sdk --sdk-pin $sdkPin --cases "$work/consumer-Starfall" --cases "$work/consumer-Starport" --out "$work/wire"
```

两个 `--cases` 对应前述双游戏复验的输出。额外三个用例在私有星潮副本上重新生成声明和工厂，验证 int32 两端、uint32 最大值和 16777217、float32 舍入和原始 JSON 数字。最后一次在前两项已写入缓冲区后让第三个成员的 getter 抛出含引号、中文和换行的异常，应只得到一条完整错误回复。

## 同进程编辑测试

[probe.py](probe.py) 单独编译 [Probe](Probe.csproj)，直接链接与模板相同的 ProjectScene.cs。该测试宿主通过标准输入逐行读取请求，每行写一个结果。预览输入传 `{"project":"…","session":"a"}`，包输入传 `{"pack":"…","pin":"…","buildId":"…","session":"a"}`。调用者从配套发布回执提供包标识。缺省会话名为 `main`。每个会话独占一个 World，成功打开推进半秒，`{"observe":true,"session":"a"}` 仅重新观察当前实例。

测试程序保留机库、按钮用例需要的响应形状。每个主字段一项，`placement` 是以斜杠分隔的字符串，星港同时读取实际 State。星潮可在打开请求中附带 `"argument":{"placement":"18","speed":40}` 观察临时实例参数。先核对工厂生成的源值，再通过 SceneNode.Evaluate 验证并施加临时值。即使两值相等也保留 `argument` 层及 `runtimeOverride` 标志。未知目标或越界参数拒绝候选。测试宿主用 `ok` 报告每条请求的结果，确保同进程可以在拒绝后继续重试。
