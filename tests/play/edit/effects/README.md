# PLEDIT-04 特效发射与修复

[验收契约](../../../../specs/012-game/contracts/edit.md) · [E5 原始反例](../../../../reports/architecture-639675f/evidence.md#e5) · [Python 驱动](run.py) · [C# 消费端](Program.cs)

目标是确认 JSON 中写下的种子能在最终消费者里发射粒子。对[星潮](../../../../games/authoring/Starfall/nova.project.json)、[星港](../../../../games/authoring/Starport/nova.project.json)各取一对由[项目类型生成器](../../../../tools/binding_generator/project_types.py)构建的 `preview`、`pack` 产物。保留两次命令各自输出的 `pin`，用于校验输入目录。驱动在每个项目的仓外副本中注册同一份无纹理 `fx/stars`，保留项目各自的声明、场景和模板。

## 在 Windows x64 复跑

使用 Python 3.11+、与项目产物一致的 .NET 10 SDK，以及支持 CMake、Ninja 的 MSVC x64 开发环境。在仓库根执行。下面沿用本次验收的输入路径，将 `$out` 指向新的仓外目录。重建时将 `$inputs` 换成本批构建输出，按实际目录设置两档路径和命令回执。

~~~powershell
$inputs = "E:/NovaS2-FxRun/run03"
$out = "E:/NovaS2-FxRun/replay02"
$dotnet = "C:/NovaRFFlowRun/private/dotnet.exe"
cmake -S engine/vfx/library -B "$out/build" -G Ninja -DCMAKE_BUILD_TYPE=Release "-DCMAKE_INSTALL_PREFIX=$out/native"
if ($LASTEXITCODE) { throw "configure" }
cmake --build "$out/build" --target install --parallel 3
if ($LASTEXITCODE) { throw "install" }
foreach ($game in "Starfall", "Starport") {
    $preview = Get-Content -Raw -LiteralPath "$inputs/$game-preview.json" | ConvertFrom-Json
    $pack = Get-Content -Raw -LiteralPath "$inputs/$game-pack.json" | ConvertFrom-Json
    python -I -B -S -X utf8 tests/play/edit/effects/run.py `
        --dotnet $dotnet --native "$out/native" --out "$out/$game" `
        --preview $preview.out --preview-pin $preview.pin --pack $pack.out --pack-pin $pack.pin
    if ($LASTEXITCODE) { throw $game }
}
~~~

## 如何判读

1. 每案先编译两套消费端。预览进程依次接收 21 份原始 UTF-8 输入，从 `42` 开始，分别将 `-0`、`-1`、`0.0`、`0e0`、`4294967296` 修成 `0` 和 `4294967295`。每个坏值出现两次，每次都紧跟一次修复。全部改值完成后才调用[内容打包器](../../../../tools/asset_baker/nova_baker/ref_delivery.py)。
2. 检查 `summary.json` 的 `preview.requests`。初次打开解码 3 个定义，后续 20 次增量请求都只解码 `Assets/stars.json`。记录包括清单、身份账、类型目录和成功时的复核读取。独立冷读负责全量对照，未计入增量请求。10 次坏值均在构造效果前被拒绝，错误为 `invalid_emitter_parameter`，定位 `/emitters/0/seed`，本夹具字节偏移为 255。旧代粒子仍可读取。`publisherRejected` 和 `preview.rejected` 须一致，错误输入没有输出包。
3. 每次成功都从图构造 [EffectPlan 和 EffectPlayer](../../../../sdk/presentation/vfx/Nova.Effects.cs)，调用本地 `NovaEffects.dll` 的创建、推进、回读接口。首个非零事件请求 12、接收 12、丢弃 0。100 毫秒后重放同一事件，原粒子已移动且没有额外发射。预览目录移走后，发行进程仅从 `catalog.json`、`startup.pack` 读内容。比较 `preview.emissions`、`pack.emissions` 和冷启 `repeat.log`，每案每路各 11 组。相同种子的粒子数组摘要须一致，三个有效种子的摘要须各不相同。

2026-12-31 本机记录位于 `E:/NovaS2-FxRun/run03/result-Starfall/` 和 `result-Starport/`。两案均通过，另测交换档位、混用两案和错误回执摘要，均在运行前拒绝。环境为 Windows 10 19045 x64、Python 3.15.3、.NET SDK 10.0.405、运行时 10.0.16。共用项目 SDK 摘要为 `f633eafc32d6f1e6bd7c0f93be3a75e0efc2f77d930af6a59f61cf5257988b60`。

另在 `E:/NovaS2-FxRun/replay01/` 从头构建原生库复跑。两轮的 DLL 摘要随编译时间变化，差异限于两个时间戳字段。两案两轮的发射记录、粒子数组摘要和错误诊断均一致。本项覆盖两案独立类型工程的 CPU 发射和恢复。实际游戏窗口、画面合成、设备与异机验收另计。历史坏包的语义拒绝由[读包反例](../seed_cs/run.py)覆盖。
