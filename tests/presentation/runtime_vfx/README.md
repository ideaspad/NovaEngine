# Runtime2D 脚本粒子回归

以 Windows x64 开发者命令环境运行，要求 CMake、Ninja、Windows SDK 的 DXC 和 Python 3.11 以上。使用独立构建目录，因为此专项给 Renderer2D 启用 D3D12 后端，业务脚本位置由 C++ IScriptHost2D 测试宿主驱动。完整项目脚本和打包需要单独验收。

在仓库根用 PowerShell 设置 $out 为新的仓外绝对路径，再运行下列命令。每次重新烘焙用新的测试输出目录保留旧数据。

~~~powershell
cmake -S tests/presentation/runtime_vfx -B "$out/native" -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build "$out/native" --target nova_runtime_vfx nova_vfx_cook_cli --parallel 2
$cli = "$out/native/_r2d/engine/vfx/nova_vfx_cook_cli.exe"
$test = "$out/native/nova_runtime_vfx.exe"
$f = "$out/fixtures"
python -B tests/presentation/runtime_vfx/cook.py $cli $f
& $test "$f/quad/windows_d3d12" "$f/trail/web_webgl2" "$f/quad/web_webgl2"
~~~

最后一条是 NullDevice 运行。测试只用 CPU 版拖尾和 CPU 版 Quad 作为缺少 Compute 变体的输入。新版 Windows 拖尾已具备定时布局，不能用作该缺失反例。

## D3D12 真设备

按协作规程取得 GPU-01 后，在同一个 PowerShell 窗口把 $shaders 设为已导出 Windows 项目的 shaders/windows/D3D12 绝对目录。它需包含 pso_prewarm.json 与 shaders.nvsh。内建粒子 Compute 着色器另由 DXC 编入平台回调。

~~~powershell
$buildId = (Get-Content -Raw -LiteralPath "$shaders/pso_prewarm.json" | ConvertFrom-Json).buildId
New-Item -ItemType Directory -Path "$out/frames" -ErrorAction Stop
Push-Location "$out/frames"
try {
    & $test "$f/quad/windows_d3d12" "$f/trail/web_webgl2" "$f/quad/web_webgl2" $shaders $buildId "$f/wide/windows_d3d12" "$f/delayed/windows_d3d12" "$f/trail/windows_d3d12" "$f/ring/windows_d3d12"
    if ($LASTEXITCODE -ne 0) { throw "Runtime2D VFX test failed" }
} finally {
    Pop-Location
}
~~~

25 组覆盖 Auto、ForceGpu、CpuOnly、关闭计算、缺变体、无后端、超出 RT 上界、旧回调、延迟 Quad、历史保尾、满环淘汰、裸句柄停发与释放。历史比较读取已提交的真实 GPU 页，与同一 NEF1 的 VfxCpuEffectInstance.NodeTrailPoints 逐点比较出生步、宽度和位置。另注入计算成功而绘制前失败，随后重绑回放，比较恢复后的点和画面。定时用例默认关闭兼容发射器，另有显式开启并移出视口的对照。首发前和回收后均与空帧逐字节哈希比较。

操作 8 在同一步中先暂存粒子事件再生成挂点、请求质量档。缺失挂点、非法数值、无法表达的覆盖、错误资产、过量发射和后置失败均验证回滚。成功重试检查提交批次、回执次序、发射数量、变换后的目标区域和重复绘制。零 ID 样例单独核对着色后的脚本粒子和画面中央的常规粒子。独立粒子系统用例复用 P0 HUD 的初始方向与颜色，额外检查连续四帧的曲线、回收及复用。

候选加载在最后一个管线解析处注入一次失败，检查原有 13 个粒子、画面、模拟步和输出代次不变。重试成功的资产在第 1 层发射 3 个粒子，避免与挂点精灵第 0 层的普通排序组混用。另以同输入、无重试的实例做对照，逐项比较实例 ID、代次、状态指纹和能力报告，并覆盖固定步预备期间的冲突、最后可用代次和系统关闭。

输出 640×384 原始 RGBA8、帧哈希、设备信息、亮点和历史计数。D3D12 验证层错误、警告、泄漏及任何断言不符都会使测试失败。缺验证层时不得把输出作为开启验证的证据。生产构建不包含测试专用读回和故障注入。
