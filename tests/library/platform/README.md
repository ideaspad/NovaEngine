# 从公开 SDK 构建双语言桌面应用

[平台目标](../../../docs/architecture/target/platforms.md) · [任务 13](../../../specs/010-library/evidence/TASK-010-13.md) · [Windows 运行](windows/README.md) · [桌面 Web 运行](web/README.md)

本例的输入是一个外部游戏工程、按目标安装的 SDK 以及两份由 09 导出的同档 V05 内容。应用分别在 Win32 和浏览器中运行自己的循环。空格按下和鼠标按下均切换装扮。松开、失焦及恢复另有回执。检查中心像素前须等到新目录已实际使用。

## 准备输入

1. 从 [project](project/) 复制游戏文件到空白仓外源码目录。根目录保留公共桥接 `project.h` 和 `project.cpp`。原生构建需要根目录的 `native.cpp`，托管构建需要根目录 `Game.cs` 的 `Desktop.Game.Enter`，双语言矩阵保留两者。其余 `.cpp` 在两种构建中递归编译，托管构建还会递归编译所有 `.cs`。可以按子目录拆分，例如 `actors/Player.cs`、`physics/Player.cpp` 和 `physics/Player.h`。支持 `.hpp` 头文件。文件和目录名使用文字、数字、下划线、加号、连字符、点和空格，不能以点或空格结尾，大小写折叠后不能重名。构建输出、资源和其他文件放在源码目录外。构建回执按相对路径记录全部源码哈希，含未启用语言的入口。修改源码后重新构建，更新平台模板后重新导出工具包。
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

如需只构建托管游戏，可将 [Game.cs](../gameplay/Game.cs)、[Player.cs](../gameplay/Player.cs) 和 [project.h](../gameplay/project.h) 放进同一个仓外空目录，再复制 [Nova.Game.cs](../../../sdk/csharp/Nova.Game.cs) 并将 [Nova.Game.cpp](../../../sdk/csharp/Nova.Game.cpp) 复制为 `project.cpp`。把下文的 `$game` 设为该目录，`$language` 设为 `managed`。这个五文件工程沿用下述两份内容，使用帧输入和精灵绘制接口。它没有原生入口，不能作为双语言验收矩阵的输入。

## 在仓外从当前检出目录生成桌面 SDK

[build_desktop_sdk.py](build_desktop_sdk.py) 逐件配置、构建和安装公开组件。使用 Python 3.11+、CMake 3.23+ 和 Ninja，从仓库根执行。输出目录必须尚不存在。Windows 需要 x64 MSVC 开发环境和 DXC，`$hostfxr` 指向 .NET 10 win-x64 宿主包中包含 hostfxr.h 和 coreclr_delegates.h 的 native 目录。Web 使用[配套工具和缓存](../../../ci/library/web/README.md)，本次验证使用 .NET 10 wasm-tools 提供的 Emscripten 3.1.56。

```powershell
$make = 'tests/library/platform/build_desktop_sdk.py'
python -B $make --target windows --hostfxr $hostfxr --out "$run/windows" --jobs 4
python -B $make --target web --emscripten $em --cache $cache --build-node $buildNode --out "$run/web" --jobs 4
```

每次成功输出的 JSON 中，`sdk` 是交给 export 的清单摘要，`languageBuildId` 是语言绑定标识。分别保存两次输出。安装树是目标输出目录下的 `sdk/`，同级保存 `sdk.json`、`commands.jsonl` 和 `logs/`。若 Web 链接器忽略 `-Map=nova.map`，保留失败日志并使用支持该参数的工具链重新构建 SDK 和应用。不要补写链接图。

Windows 配置从当前开发环境取得 `cl.exe` 的绝对路径。独立 Runtime 使用[单对象规则](../../../tools/project_builder/nova_builder/library_runtime.cmake)，其余组件由[多对象规则](windows_sdk.cmake)固定编译路径和归档成员次序。成员按序号分目录，保留原文件名，允许不同源码生成同名对象。编译器和建库工具均须支持确定性选项。安装后立即用分发器的路径检查核对 `nova_runtime.lib`，失败时保留日志并停止。无需手工重编或替换库。

中文与空格可直接用于工程根、SDK、输出目录和工具路径。[CMake 工作目录处理](../../../tools/project_builder/nova_builder/cmake_work.py)在 Windows 路径需要隔离时为子进程选择临时目录。源码、安装前缀、回执和实际部署目录仍按命令行选择。使用 `EM_CACHE` 时确保缓存已初始化，导出器在切换目录前解析相对路径。发生错误时保留日志和外部构建目录，另选全新输出重跑。复测默认的“重定位 SDK”目录时不要传 `--sdk-folder`。

从第三方工程直接执行 `cmake` 时，编译器发现早于 SDK 加载。Windows 实测版本和旧版启动方式见[直接调用 CMake](../../../specs/010-library/contracts/sdk.md#直接调用-cmake)。下方重定位测试同时覆盖无仓库依赖的外部消费者、同名包冲突、重复配置和恢复。

```powershell
python -B tests/library/build/test_cmake_relocation.py -v
python -B tests/library/platform/test_desktop_sdk.py -v
python -I -B -S tests/library/build/run_native.py --sdk $distribution --vs-root $vsRoot --out $nativeOut
python -I -B -S tests/library/build/run_web.py --sdk $distribution --toolchain $emscriptenCMake --node $node --out $webOut
```

上述 `$distribution` 是下节生成的两端最小分发 ZIP。`$vsRoot` 是带 v143 的 Visual Studio 安装目录。`$emscriptenCMake` 指向 `Emscripten.cmake`，`$node` 指向 Node 可执行文件。两端输出均为新的仓外绝对路径。

如需交付任务 09 的最小 SDK，将两端 Runtime 安装目录和同版工具前缀 `$tools` 交给[分发器](../../../tools/project_builder/nova_library_sdk.py)。工具前缀应包含 `share/NovaMetadata/library_metadata.py` 和 `share/NovaModules/generate.py`。固定工具链与源码，在两个新目录重复构建后比较 ZIP 文件的 SHA-256。完整应用 SDK 的清单摘要应分别记录。

```powershell
python -I -B -S tools/project_builder/nova_library_sdk.py --windows "$run/windows/sdk/runtime" --web "$run/web/sdk/runtime" --tools $tools --out "$run/sdk.zip"
```

## 回放历史重建与当前交付

[check_rebuilt_matrix.py](web/check_rebuilt_matrix.py) 读取两份独立冻结的矩阵及各自同级的 `packages/`。支持 Web 四包或 Windows 和 Web 八包。旧版使用包含历史缺陷的实际构建，新版使用修复后的构建。两次使用相同项目、工具及 P/Q 内容。每次重建保留独立摘要，原始 b3 回归仍使用其原始输入。

```powershell
python -B tests/library/platform/web/check_rebuilt_matrix.py --historical "$old/matrix.json" --historical-pin $oldPin --current "$new/matrix.json" --current-pin $newPin
```

脚本逐件回读 ZIP 和回执，并要求旧发行档重现原生 Wasm 中的来源文件名、托管 Wasm 和 JS 及其 gzip 副本中的四处来源引用。新版两份发行包不得残留任何发现。开发包必须触发开发接口和来源映射检查。移动侧只用合成事件复核 CDP、触摸、旋转及 WebGL2 的矩阵绑定，临时会话用完即丢弃。空设备矩阵仍返回 BLOCKED，新包须重新实测。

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
