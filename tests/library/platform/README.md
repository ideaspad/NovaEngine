# 从公开 SDK 构建双语言桌面应用

[平台目标](../../../docs/architecture/target/platforms.md) · [任务 13](../../../specs/010-library/evidence/TASK-010-13.md) · [Windows 运行](windows/README.md) · [桌面 Web 运行](web/README.md)

本例的输入是一个外部游戏工程、按目标安装的 SDK 以及两份由 09 导出的同档 V05 内容。应用分别在 Win32 和浏览器中运行自己的循环。空格按下和鼠标按下均切换装扮。松开、失焦及恢复另有回执。检查中心像素前须等到新目录已实际使用。

## 准备输入

1. 从 [project](project/) 复制四个游戏文件到空白仓外目录。公共项目桥接为 `project.h` 和 `project.cpp`。C++ 入口使用 `native.cpp`，C# 入口使用 `Game.cs` 的 `Desktop.Game.Enter`。两个构建档均用同一份输入。这个入口针对随附双语言项目布局，额外文件或缺件都会拒绝。
2. 将匹配同版的安装前缀按以下布局装配到独立目录 `sdk/`。旁边的 `sdk.json` 是从 SDK 生产者取得的清单，键为相对于 `sdk/` 的 POSIX 路径，值为小写 SHA-256。生产者核对过的清单摘要另存。安装时对实际文件做全量比较。开发库不开故障注入或跟踪，发行库开启对应的发行选项。

| 路径 | 安装内容 |
| --- | --- |
| `runtime`、`ship`、`language` | Runtime、Halo、Language 和对应生成绑定 |
| `world` | World |
| `resources`、`resources/ship` | 开发、发行两套 Resources 及 WorldResources |
| `graphics/dev`、`graphics/ship` | 所选平台的两套 Graphics 安装 |
| `coreclr` | Windows 的 CoreClr 适配器 |

3. 使用 [09 的工程样例](../../../specs/010-library/contracts/project-sample.md) 构建 A、B 各一份。给每个目标和档位重新选择目录。两份必须有一致的目标、档位、ABI、内容构建计划和兼容摘要，目录版本须不同。分别提供发布时冻结的 `delivery.json` 摘要。开发目录还必须带有匹配的 `sources.json`，发行目录不得携带该文件。
4. 各次任务使用不同仓外目录，程序返回非零时保留现场。检查 SDK、源码、工具和编译环境的来源后再启动构建。摘要用来确认与之前冻结的输入一致。不要从待验证目录现场重算一个新摘要当作批准依据。

## Windows 和 Web 的资源库分档

本轮变动只涉及桌面 SDK 的安装布局、选库和核验。旧布局在编译发行应用时仍可能链接到能读取开发映射的资源库。新版把两档安装到同一 SDK 的不同前缀，两个语言入口采用相同选择。运行时 API、ABI 和部署清单格式保持不变。更换构建器或 SDK 后会产生新的工具包摘要和应用标识。

| 使用档位 | 从 SDK 根计算的安装前缀 | NovaResources 配置 | 两个链接目标 |
| --- | --- | --- | --- |
| 开发 | `resources/` | `NOVA_RESOURCES_SHIPPING_STRIP=OFF` | `Nova::Resources`、`Nova::WorldResources` |
| 发行 | `resources/ship/` | `NOVA_RESOURCES_SHIPPING_STRIP=ON` | `Nova::Resources`、`Nova::WorldResources` |

迁移时，使用同一源码、编译器、Runtime 与 World，在两个独立构建目录配置 `engine/asset/library`。两次均开启 `NOVA_RESOURCES_WORLD`、关闭 `NOVA_WORLD_UPDATES`，按上表设置裁剪选项并安装。裁剪属性由 `Nova::Resources` 导出。两个目标都应从档位所选前缀解析，桥接库本身的字节可以相同。重新生成并独立冻结整个 SDK 的 `sdk.json`，重新导出工具包，重建应用并逐端运行。

新版构建入口要求发行库独立安装。缺失、混档或把开发版核心库复制到发行前缀均应报错。保留旧工具包、报告及应用的原始摘要。复核旧归档可以使用下文的只读检查，也可以用与原包配套的 `verify`。历史实机记录继续绑定原应用，不能迁移到重新编译的制品。

## 导出、移位与编译

示例使用 PowerShell，Python 3.11 或更新。先在仓库根导出一个目标的工具包。下例变量均由本批任务提供。`$target` 可为 `windows` 或 `web`，`$sdk` 为上面的 SDK 目录，`$kit` 为新路径。

```powershell
$export = python -B tools/project_builder/nova_platform.py export --target $target --sdk $sdk --sdk-pin $sdkPin --out $kit
if ($LASTEXITCODE -ne 0) { throw '导出失败' }
$kitPin = ($export | ConvertFrom-Json).kit
```

将整个工具包复制到另一空路径 `$installed`。在仓外构建机运行下列命令。选择 `development` 或 `shipping`，以及 `native` 或 `managed`。按 [Windows](../../../ci/library/windows/README.md) 或 [Web](../../../ci/library/web/README.md) 准备编译环境和数组 `$toolArgs`。每组都需要独立的 `$package`。

```powershell
$driver = Join-Path $installed 'nova_platform.py'
$built = python -B $driver build --kit-pin $kitPin --profile $profile --language $language --project $game --base $a --base-pin $aPin --alternate $b --alternate-pin $bPin --out $package --jobs 2 @toolArgs
if ($LASTEXITCODE -ne 0) { throw '保留本次失败目录' }
$pin = ($built | ConvertFrom-Json).receipt
python -B $driver verify --package $package --pin $pin
if ($LASTEXITCODE -ne 0) { throw '回读失败' }
```

## 制品与复核

- 保存 `$export` 和 `$built` 的原始输出供另一人取得摘要。`kit.json` 固定 SDK、构建入口、后端和目标模板。`src/` 是本次编译输入，含项目源码与编入宿主的两个清单身份。`work/` 保留 `commands.jsonl`、日志、中间文件和链接映射。
- 只部署 `app/`。Windows 直接运行其中的 `NovaGame.exe`。Web 以该目录作为站点根，通过 HTTP 打开 `index.html`，Wasm 响应类型使用 `application/wasm`。包外 `receipt.json` 记录应用、语言绑定、内容和逐文件摘要。复核时将它和 `app/` 放回同一父目录。不要把编译目录、映射或工具目录作为站点根。
- `buildId` 是本次应用输入标识，`sdkBuildId` 与 `languageBuildId` 均是语言 SDK 的绑定标识，`inputs.sdkSha256` 指完整 SDK 清单。内容里的 `buildId` 仍是烘焙计划。P 和 Q 已在构建时指定，实例切换后看实际活动的内容版本和挂载代次。换掉任一清单需要重建。成功链接无法证明窗口呈现、页面执行、成本或退出。
- 在仓库根执行 `python -B tests/library/platform/test_package.py -v`。用例包括目录交换、同长度损坏、映射与目标不一致、发布前输入变化和移位。无编译器夹具只测试入参检查和发布，不计入平台运行。

## 检查单端四包和跨端同源

在本次源码仍可用的工作区运行 [check_matrix.py](check_matrix.py)。每个目标要提供一个冻结工具包和四份标准回执。每个 `--app` 指向含 `src/`、`work/`、`app/` 及 `receipt.json` 的原始构建目录。单交部署树时只使用上面的 `verify`。矩阵检查要求相同工程输入、匹配当前构建器和模板、真实链接输入及链接图、同端同档相同内容、跨端同版 V05 资源块。专用异常和半透明诊断包另列。

```powershell
python -B tests/library/platform/test_matrix.py -v
python -B tests/library/platform/check_matrix.py --project $game --out $report --kit $installed $kitPin `
  --app $nativeDev $nativeDevPin --app $managedDev $managedDevPin `
  --app $nativeShip $nativeShipPin --app $managedShip $managedShipPin
```

同时复核两端时，在同一条命令追加另一套 `--kit` 及四个 `--app` 参数。报告中的 `execution` 固定为 `not_run`，另需按平台运行并独立复验。本例只在两目标使用相同资源块编码时比较块摘要。每份包都保留自己的目标目录摘要。

可在同一命令追加 `--archive $zipDirectory`，输出到新目录。按目标、档位和语言各写一份 ZIP，仅含 `receipt.json` 和对应的 `app/`。报告的 `archives` 逐件记录文件名、字节数和 SHA-256。先用签收时保留的报告摘要核对报告和压缩档，再到独立空目录解压。将解压目录和报告内该组的 `receipt` 传给同一目标工具包的 `verify`。部署时仍只使用 `app/`。引用桌面 Web 包继续做移动浏览器验收时应一并核对站点实际返回的文件。

本样例中 `p/` 和 `q/` 分别是 V05 的 A、B 两份已烘焙内容，运行中切换共享目录。任务 12 的单预览实例局部覆盖使用另一套用例与证据。托管项目还有两组单独的诊断构建，分别改变透明度、触发异常并验证恢复。它们不进入标准四包统计。

## 在另一台机器核对交付包

将本次 `check_matrix.py --archive` 输出的报告和 ZIP 目录一起交付。复核人从签收记录取得 `$reportPin`，使用 Python 3.11 或更新版本执行下面的命令。只需 [check_deployment.py](check_deployment.py) 和 Python 标准库。工具只读文件，不解压到磁盘，也不启动应用。

```powershell
python -I -B tests/library/platform/check_deployment.py --matrix $report --pin $reportPin --packages $zipDirectory
```

默认要求 Windows 和 Web 各四份标准包。单端构建的报告需显式追加 `--target windows` 或 `--target web`。该选项声明报告的完整范围，不能用于跳过双端报告中缺失的包。若 ZIP 存在报告旁的 `packages/` 目录，可省略 `--packages`。

核对范围包括报告摘要、目标与档位、压缩档的文件名和字节、应用回执、工程与构建标识，以及每个部署文件的摘要。成功输出中 `files` 只计 `app/` 下的文件，`bytes` 是全部 ZIP 的字节总数。拒绝时退出码非零。交付物与清单相符时仍为 `execution=not_run`。构建来源检查、应用实跑、移动浏览器同版复验仍要分别完成。

可在仓库根用 `python -B tests/library/platform/test_deployment.py -v` 运行独立测试。
