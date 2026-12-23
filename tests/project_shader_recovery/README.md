# C08 项目 Shader 实测

## 输入与边界

使用独立目录中的 Runtime2D 外部游戏。工程应有可导出的 `spritePng` 图集、`arena` 场景且未声明自定义 `shaderPasses`。本用例以 Starfall Survivor 为基准。导出器复制源工程，在副本添加两个不同的 Slang 材质，经正式 ProjectBuilder 导出 Windows D3D12 包。原游戏未自带这两个材质。测试脚本替代原游戏逻辑，用两个精灵验证同一份图集、相同 Alpha 混合和不同材质槽的实际结果。UI 关闭。

需要 MSVC x64 开发终端、Windows SDK、CMake、Ninja、Python 3.11+ 和工程工具链中的 Slang、SPIRV-Cross、SPIRV-Tools、DXC。先按协作流程预约 GPU，正式计时时避开并发编译。

## 复现

在仓库根目录运行。将 `$game` 和 `$out` 分别指向源工程和全新的仓外输出目录。

```powershell
New-Item -ItemType Directory -Path $out
$env:TEMP = $out
$env:TMP = $out
$test = 'tests/project_shader_recovery'
cmake -S $test -B "$out/build" -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build "$out/build" --target c08_project_shader -j 2
& "$out/build/c08_project_shader.exe" --transactions
python -B -X utf8 "$test/export.py" $game "$out/export"
python -B -X utf8 "$test/offline.py" "$out/export/inputs.json" "$out/offline" --repeats 10
python -B -X utf8 "$test/measure.py" "$out/build/c08_project_shader.exe" "$out/export/inputs.json" "$out/device.json" --generations 51
```

## 指标含义

### C10 / C22 项目纹理事务

运行时目录加载改用 Renderer2D 的批量接口。保留原单张注册与删除入口并共享准备和提交逻辑。新增函数不改变 Renderer2D 的对象布局或包格式，调用者需链接新版实现。候选纹理在两帧之间按所有者线程串行准备，提交前只供目录验证；图、视图缓存和设备恢复仍使用旧表。容量为 64，满表替换须先标记不再使用的旧 ID。同一 ID 只能出现一次，同 ID 换图直接登记候选。提交只发布已准备内容，回滚或设备切换释放候选。换图期间 CPU 和 GPU 同时保留旧与新资源。实际设备上传无法撤销，失败时销毁候选，不能以零上传作为判断依据。

按索引读取的已提交记录只在下一次变更或设备切换前有效，设备重绑后按 ID 刷新目录句柄。Null 测试覆盖满表替换、重复 ID、CPU 复制分配失败、末次提交拒绝、回滚、重绑与释放。

### C08 缓存与恢复

- `--transactions` 只使用 NullDevice，覆盖无身份拒绝、显式测试身份、驱动和设备变化、损坏包、索引重名、创建模块后索引内存分配失败、旧索引实际绘制与重绑。SPIR-V 头只供 Null 验证所有权，不用于硬件。接口与全量重编要求见 [C08 设备缓存身份与预热事务](../../specs/c08-cache-identity.md)。
- `offline/stages.json` 从单阶段 `Compiler.build` 开始，计至 `DxilCompiler.compile_stage` 返回。包含工具启动、前端、反射、验证、转换和 DXC。逐轮比较项目阶段键与正式导出包是否一致。未计入内置材质、链接、打包。
- `device.json` 和同名日志分别记录汇总和原始样本。专用目标独占的 `NOVA_C08_PSO_PROBE` 通过原有 `PipelineNowUsFn` 计量 `IDevice::CreateRenderPipeline` 的主机耗时，只采集两个项目标签。保留计时调用的平均开销，分位数使用最近秩法。
- 首轮执行 Initialize 与材质挂载。后续依次执行 OnDeviceLost、销毁并重建 D3D12 设备、RebindDevice。每轮校验首帧红绿两侧像素、交换槽位后的次帧、绘制过程未重建项目 PSO、释放后资源计数归零。额外对照轮人为重复两次查询并检查命中同一句柄，再提交截断包并验证原管线仍可绘制。对照轮不计入时间分布。
- 帧计时只覆盖 AdvanceFrame，后续 WaitIdle 和像素读回单列为正确性验证。设备切换由程序主动触发，未模拟物理 GPU 故障。未清理驱动缓存，未测 GPU 时间或整局游戏帧率。首次创建与设备重建分别报告。

## 项目图集读回

沿用上面的导出和构建命令。用同一组输入分别运行 Null 和 D3D12。硬件读回文件采用独占创建，每次 D3D12 运行都须使用新的仓外空目录。

```powershell
$p = Get-Content -Raw -LiteralPath "$out/export/inputs.json" -Encoding UTF8 | ConvertFrom-Json
$exe = (Resolve-Path -LiteralPath "$out/build/c08_project_shader.exe").Path
& $exe $p.prewarm $p.bundle $p.sprite $p.gameId $p.buildId --atlas-null
if ($LASTEXITCODE -ne 0) { throw 'Atlas transaction check failed' }
$frames = New-Item -ItemType Directory -Path "$out/atlas" -ErrorAction Stop
Push-Location -LiteralPath $frames.FullName
try {
    & $exe $p.prewarm $p.bundle $p.sprite $p.gameId $p.buildId --atlas
    if ($LASTEXITCODE -ne 0) { throw 'Atlas pixel check failed' }
} finally {
    Pop-Location
}
```

[用例](./project_atlas_probe.inc)使用自带的 2×2 四色 PNG 和两个精灵，检查初始切片、未知索引拒绝、交换、线性放大、显式 UV、改尺寸拒绝、同尺寸替换、无表整图、卸载后重用。共 9 组，每组分别保存 640×384 与 128×64 的 RGBA8 原始像素。每个精灵取四点，逐通道误差上限 2。拒绝时检查旧的离屏内容版本，恢复后检查递增。Null 入口只核对调用结果和状态。
