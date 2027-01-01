# PLTYPE-03 双项目读取器对照

按[安装契约](../../../../specs/012-game/contracts/install.md)对照两条发行读取路径。星潮和星港的声明、绑定、工厂、场景适配、内容包及其校验规则保持一致。试验只改仓外 SDK 副本，生产端继续使用构建器生成的项目专用读取库。

## 复跑

在仓库根准备 Python 3.11+、[完整项目 SDK](../sdk/README.md)、.NET SDK 10.0.405、Microsoft.NETCore.App 10.0.16 和离线 Microsoft.NET.ILLink.Tasks.10.0.16.nupkg。工具包 SHA-256 从[既有类型裁剪试验](../../../refactor/types/run_selection.py)沿用。以下命令使用上一步得到的 $sdk、$pin 和 $net，分别指向已核对来源的项目 SDK、安装摘要和 dotnet.exe。

~~~powershell
$linker = Read-Host '离线 Microsoft.NET.ILLink.Tasks.10.0.16.nupkg 的完整路径'
$work = Join-Path ([IO.Path]::GetTempPath()) ('PLTYPE-measure-' + [guid]::NewGuid().ToString('N'))
$builds = Join-Path $work 'builds'
$report = Join-Path $work 'report'
python -I -B -S -X utf8 -m unittest discover -s tests/play/types/measurement -p 'test_*.py'
if ($LASTEXITCODE) { throw '检查测量器' }
foreach ($game in 'Starfall','Starport') {
    $dest = Join-Path $builds $game
    $cli = "$sdk/tools/binding_generator/project_types.py"
    $raw = python -I -B -S -X utf8 $cli --project "games/authoring/$game" --sdk $sdk --sdk-pin $pin --dotnet $net --profile pack --out $dest
    if ($LASTEXITCODE) { throw "项目构建失败 $game" }
    $buildPin = ($raw | ConvertFrom-Json).pin
    python -I -B -S -X utf8 $cli --verify $dest --pin $buildPin
    if ($LASTEXITCODE) { throw "原始构建摘要核对失败 $game" }
}
python -I -B -S -X utf8 tests/play/types/measurement/run.py --sdk $sdk --builds $builds --dotnet $net --linker $linker --out $report
if ($LASTEXITCODE) { throw "检查 $report/logs 中首个失败命令" }
~~~

测量器拒绝覆盖现有输出目录。summary.json 给出中位数和体积，measurement.json 包含逐次数据、程序集清单、错误位置、裁剪警告与恢复结果，logs 保存实参、工作目录、退出码、标准输出和错误流。输入快照与安装清单在结束时再次核对。共享开发机上的编译与进程调度会干扰耗时，判断方案时应同时查看原始样本、实际重编次数和字节差异。

## 哪些数据可以比较

- **构建**。每款各三轮，交错两方案。coldMs 包括新 bin、obj 和离线 restore，noopMs 在同一目录无改动重建。changedMs 用另一款真实声明 DLL 模拟声明切换，restoredMs 再换回。专用方案同时更新程序集元数据中的声明摘要，每轮核对结果与构建器生成的两份 Nova.Assets.dll 逐字节相同。通用方案不引用 Game.Types，四步的读取库内容和写入时间均须保持一致。计时范围仅为读取库的 dotnet build，未计入共同的声明提取、工厂构建和项目打包。
- **启动**。每组七次新进程，wallMs 计入 dotnet 进程创建、探针验证和退出。startupMs 从进入加载路径到首帧结束，包括通用表投影、两阶段资源读取、图校验、场景实例化和游戏工厂。startupBytes 为这一区间当前线程的托管分配。操作系统文件缓存保留。
- **解析**。另起七个进程，各预热十次后用相同完整文件字节重复 Decode 一百次。decodeUs 和 bytesPerDecode 分别为平均耗时与当前线程托管分配，再对七次结果取中位数。包读取和实例化开销计入启动。样本数可用 --trials、--launches、--iterations 调整。
- **体积**。readerBytes 仅计读取库。sixDllBytes 计六个运行程序集，含两款各自的 Game.Types 和 Game.Factory。probeBytes 另列，通用方案的注入逻辑在探针中。内容包按项目单列，运行时和宿主安装体积未测。

## 正反例和边界

星潮两架飞船半秒各移动 20 px，星港两个按钮宽度 378，状态分别为 0、2。单独把模板速度改为 64 或宽度改为 460，只重出内容包，探针核对两架飞船半秒各移动 32 px 或两个按钮同步变宽且状态保持，全部程序集哈希不变。这里验证了发行消费，源编辑与预览另验。

跨项目读包必须报 incompatible_catalog，定位到 catalog.json 的 /declarations/sha256。交换专用读取库应在同一位置被拒绝。两个通用读取库必须字节一致，交换后仍可读取各自内容。通用方案从生成声明中仅取 Access 和 Field 结构，复制当前项目的只读行到私有数组，经参数传入读取器。此实验仍信任已验证的宿主生成权限、约束和默认值，未定义可加载任意外部注册表的公共接口。

ILLink 裁剪 Nova.Assets、Nova.SceneAssets、Game.Factory 和 Game.Types，以整份探针为根，保留 Nova.Language、Nova.Scene 和共享运行时。每次按裁后工厂摘要重新出包，再验证实际场景。遗漏组件的负例只保留类型表入口，构建回执校验须在 bin/Game.Types.dll 报 file_mismatch。测试探针读取元数据，指出缺失的完整类名。恢复原文件后，同一回执摘要须通过，原可用部署应能再启动。探针直接调用项目属性，反射消费的宿主须另验成员保留规则。

按 [RFLOAD 发行约束](../../../refactor/load/pack/build.py)，在裁剪前与裁剪后用独立进程读取程序集方法表，包含非公开方法。PreviewLoader 必须只留 Decode。SourceStore 必须只留 Parse、CheckName、ValidRect、ValidateImage，且不得含 Snapshot。检查器读取 PE 元数据，避免通过反射人为保留成员。探针用源生成方式输出 JSON。

首轮未修复的安装物保留了匿名类型反射序列化。仅该安装摘要额外复现标准裁剪失败、保留参数名仍失败、再保留匿名类型成员后恢复三步。新安装物必须通过普通裁剪。此试验覆盖 Windows x64 共享运行时下的托管发行路径，不能据此判定整包裁剪、NativeAOT、图形窗口、其他设备或平台通过。

随后安装摘要以 f633eafc 开头的版本能启动，但编译产物保留了开发用的私有 Catalog 方法。对两款游戏、两种读取库、裁剪前后共八份程序集复查，全部在方法表检查中被拒绝。修正后的实现把辅助方法限制在预览档，发行档直接在 Decode 内建立字段目录。

## 本机记录

2026-12-31 在共享 Windows x64 开发机上使用 .NET SDK 10.0.405、运行时与 ILLink 10.0.16，按默认次数交错运行。安装摘要为 539a60d28175b229fb823e585d44e8ea4074a5109869f95c3067a48fcb3b0d81。原始 measurement.json 的 SHA-256 为 67a66af010cab01a952cfbd3175d36820ec12617801372bb1929a928d11adacd。

| 游戏与读取库 | 冷建 ms | 空建 ms | 切换声明 ms | 恢复声明 ms | 进程 ms | 加载至首帧 ms | 解析 µs | 分配 B/次 |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 星潮专用 | 1,723 | 462 | 1,433 | 1,488 | 122.7 | 70.2 | 135.0 | 40,936 |
| 星潮通用 | 1,626 | 397 | 438 | 415 | 123.9 | 71.2 | 133.8 | 40,944 |
| 星港专用 | 1,728 | 462 | 1,403 | 1,466 | 122.3 | 71.5 | 158.0 | 45,344 |
| 星港通用 | 1,625 | 401 | 386 | 398 | 121.6 | 72.5 | 157.4 | 45,352 |

星潮通用读取库切换声明三次分别约 1,667、405、438 ms。共享机上的耗时有波动，应结合实际文件变化判断。通用读取库切换声明时无需重写，两个项目的读取库哈希相同。代价为读取库从 104,960 B 增至 109,056 B，裁剪后从 89,600 B 增至 92,672 B，解析每次多分配 8 B。两款游戏的试验宿主还各增加 1,024 B。

四组均通过普通裁剪、错包拒绝、原值变更和恢复。裁剪前后八份方法表均满足发行约束，四次普通裁剪和两次故意漏类型的裁剪均无警告。两种方案都要生成游戏工厂和绑定。要评估更换生产方案的收益，还需计入整套项目构建和注册表契约维护成本。
