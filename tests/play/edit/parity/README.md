# PLEDIT-04 · 两款工程的直读与脱源包差分

[编辑契约](../../../../specs/012-game/contracts/edit.md) · [TEST-012-05](../../../../specs/012-game/spec.md) · [场景变体](parity_cases.py) · [实测入口](run.py)

在 Windows x64 上，用同一版 SDK 为 [Starfall](../../../../games/authoring/Starfall/Types/Thruster.cs) 和 [Starport](../../../../games/authoring/Starport/Types/LaunchButton.cs) 分别建立 `preview` 和 `pack` 两档项目类型产物。每档只编译一次[消费探针](../../types/consumer/Program.cs)，使用同一份[场景客户端](../../../../sdk/packaging/authoring/SceneClient/ProjectScene.cs)。两档必须具有相同的命名空间、SDK 摘要、声明摘要和工程源字节。

沿用 [SDK 发布器](../../../../tools/binding_generator/project_sdk.py)和[场景客户端入口](../../../../sdk/packaging/authoring/SceneClient/Program.cs)的标识约定。先验证发行档 `build.json` 和清单中的全部文件，再取其中 `bin/Game.Factory.dll` 的 SHA-256 作为 `buildId`。分别核对原库、发行回执、内容目录和实际加载目录的工厂摘要。每个内容包另用自己的 `catalog.json` 摘要作为 `contentRevision`。

## 复跑

从仓库根运行。需要 Python 3.11+、.NET 10 SDK、带工具的项目 SDK 和[项目类型构建器](../../../../tools/binding_generator/project_types.py)的输出。将 `$builds` 换成本次两个工程的四份构建目录和汇总回执所在位置，将 `$output` 指向新的仓外目录。循环中另由已安装的 SDK 发布相同基线，逐文件核对两次发布的摘要。

~~~powershell
$dotnet = 'C:/NovaRFFlowRun/private/dotnet.exe'
$sdk = 'E:/NovaS2-1dc/ProjectSDK2'
$builds = 'E:/NovaS2-1dc/types2'
$pins = Get-Content -LiteralPath "$builds/results.json" -Raw | ConvertFrom-Json
$output = 'E:/NovaS2-Parity-Repeat'
python -I -B -S -X utf8 tests/play/edit/parity/test_parity.py -v
if ($LASTEXITCODE) { throw 'Parity controls failed' }
foreach ($game in @('Starfall', 'Starport')) {
    python -I -B -S -X utf8 tests/play/edit/parity/run.py `
      --preview "$builds/preview-$game" --pack "$builds/pack-$game" `
      --dotnet $dotnet --out "$output/$game"
    if ($LASTEXITCODE) { throw "$game failed" }
    $pack = $pins."pack-$game"
    python -I -B -S -X utf8 "$sdk/tools/binding_generator/project_sdk.py" `
      --delivery "$builds/pack-$game" --pin $pack.pin --sdk-pin $pack.sdkPin `
      --out "$output/$game/official"
    if ($LASTEXITCODE) { throw "$game SDK delivery failed" }
    foreach ($file in @('receipt.json', 'sources.json', 'delivery/catalog.json', 'delivery/startup.pack')) {
        $base = Get-FileHash -LiteralPath "$output/$game/bundles/base/$file" -Algorithm SHA256
        $actual = Get-FileHash -LiteralPath "$output/$game/official/$file" -Algorithm SHA256
        if ($actual.Hash -ne $base.Hash) { throw "$game $file differs from SDK delivery" }
    }
}
~~~

## 如何核对

1. `direct/requests.jsonl` 和 `direct/responses.jsonl` 逐行对应。每份候选在同一个 World 中重开，脚本按预览的文件名和 SHA-256 规则独立重算源摘要。基线沿用原文件字节。后续候选在独立副本中加入放置 18 和身份账事件，保留 16、17。这里直接生成测试输入，编辑事务另验。
2. [发布器](../../../../tools/asset_baker/nova_baker/ref_delivery.py)读取刚才直读的同一目录。脚本核对发布前后的源字节和 `bundles/<用例>/sources.json`，再把所有预览请求路径移至 `archived/`。只有 `delivery/` 内的 `catalog.json` 和 `startup.pack` 进入 `runtime/packs/<用例>/`。声明和身份信息由包提供。
3. 独立的发行档进程用 [PackReader](../../../../engine/asset/preview/PackReader.cs) 读取这些包。`runtime/reader/` 保留发行档请求和回包。首次成功后保持内容摘要不变，把 `build.json` 摘要误作 `buildId`，要求在 `/buildId` 报 `incompatible_catalog`。从第二个有效候选开始，先传上一版内容摘要，要求拒绝并保留上一版实例，再传正确摘要。每个有效包另开进程冷读一次，排查是否依赖上一包的状态。`runtime/cold/<用例>/` 保存首个逻辑帧。
4. `result.json` 保存两档输入、场景客户端和探针源码摘要、两个探针程序集摘要、每个快照的摘要与核对后的实例观测。按场景顺序核对放置链、节点、组件号、类型 GUID、字段号、最终值和每层来源。仅把包内按 GUID 命名的文件映回对应源名。两路结果都要符合预期值，彼此相同还不够。

| 工程 | 有效 / 双路拒绝 / 旧内容摘要拒绝 | 关键判据 |
| --- | --- | --- |
| 星潮 | 11 / 4 / 10 | 缺省速度 15 对应半秒 7.5。模板和放置两处分别检验旧名 `velocity`。18 先移到首位，半秒位移依次为 30、20、20。新旧名冲突、重复覆盖和负速度须定位到源 |
| 星港 | 10 / 5 / 9 | 缺省宽度和显式 378 的来源不同。仅 18 为状态 1，改为 420 不影响状态 0 和 2。宽度 1、540 可用，0、541 和状态 3、1.0 拒绝 |

两款均让放置 18 引用旧键 `classic`，16、17 使用当前键。只翻转身份账的 `redirect`，停用后两路均应在 `/children/0/prefab` 报 `missing_target`。任一拒绝都保留上一可用实例和逻辑帧。错误位置按文件和 JSON 指针核对。新旧字段重名时，发布器可指向重复键首，预览可指向该键的值首，报告分别保存字节位置及其对应的词元。

[判定器测试](test_parity.py)使用合成观测验证上述断言。实际执行结果来自 C# 组件、业务半秒更新和逻辑帧。窗口展示、按钮命中、特效发射和另一台机器的离线复验各自独立取证。

## 2026-12-31 本机复验

Windows 10 19045 x64、Python 3.15.3、.NET SDK 10.0.405。四份构建回执与 `E:/NovaS2-1dc/types2/results.json` 一致，项目 SDK 摘要为 `539a60d28175b229fb823e585d44e8ea4074a5109869f95c3067a48fcb3b0d81`。两款基线由已安装 SDK 独立发布的四个文件与探针发布结果逐字节一致。上表的 21 个有效候选分别通过直读、连续换包和单独冷读。9 个无效候选均未生成包。另各拒绝一次把构建回执摘要当作工厂摘要的请求。星潮重名用例的 `velocity` 键位于字节 307，值位于字节 319。普通和 `-O` 两种模式的判定器测试各通过 7 项。

| `E:/NovaS2-Parity/sdk2-01/` 下的文件 | SHA-256 |
| --- | --- |
| `Starfall/result.json` | `e4f4f6171c8c47ca3da2468211ad709e6a1f048a7398a162030d3c96b9591686` |
| `Starport/result.json` | `9341be7c332cf1fade7b22eeb6b02ae2dfb36a8e2b5191f14354940458b03e1a` |
