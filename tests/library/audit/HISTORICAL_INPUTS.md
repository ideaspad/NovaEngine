# SPEC-010 历史回归复跑

覆盖 LBSHIP-03、LBSHIP-04、LBSHIP-05 和 LBAUDIT-01 的 9 个 Web 方法及 5 个 Android 方法。仓库根用 Python 3.11+ 执行 [run_historical_regressions.py](run_historical_regressions.py)。输入须来自可信的独立交付，使用本地绝对路径，临时目录置于仓外。

## 两种输入

常规 `unittest discover` 不设置下文变量时沿用旧路径。Web 读取 `F:/NovaRuns/SHIP27/desktop-w2-b3/matrix.json`，原 SHA-256 为 `7d3c6ee8517a18310e8a46843c12a6c97a6f18ee3d431930c8c1130b2f632ec1`。Android 在 `F:/NovaRuns` 下读取 `LBSHIP04-android` 和 `LBPORT-04-toolchain`。原有缺件跳过逻辑保持不变。

专用入口只用于**独立重建**。它输出所选路径、摘要、方法、执行数和跳过数。只有所有指定方法通过且无跳过才返回 0。保留测试名称中的 frozen，表示复用历史断言。结果始终标明 `originalFrozenBytesVerified=false` 和 `deviceExecution=not_run`。不替代原批制品、签名身份、设备或移动浏览器验收。

## 准备并独立固定输入

- Web 的 `$matrix` 是四档 Web 或八档桌面部署矩阵，`$webPin` 是构建交付时单独记录的矩阵 SHA-256。旁边的 `packages/` 应包含矩阵列出的所有部署 ZIP。复用 [部署校验器](../platform/check_deployment.py) 核验归档、回执、成员和闭包。历史样本应复现来源映射缺陷，已修复的发行包会被这些负例拒绝。
- Android 的 `$runs` 保存重建的 `kit-3`、`kit-4`、`sdk-3`、`content-1/{dev,ship}-{p,q}`，以及 `apk3-gles3-sn`、`apk3-vulkan-sn`、`apk4-gles3-dm`、`apk4-vulkan-sm`、`apk-gles3-sn-2`。应用须带 `receipt.json`、`app/`、构建源和回执所指链接映射。最后一份用于同档对照。重建输入要求所有条件分支的样本齐全。
- `$tools` 按 [Android 矩阵工具](../platform/android/build_matrix.py) 的 `--toolchain-root` 布局保存 `android-sdk/`（含 `ndk/<版本>/`）、`jdk/<版本>/`、`dotnet/`。测试核对工具及干跑计划，不调用其中的编译器、签名程序或设备。

制品提供方在冻结两个互不嵌套的目录后单独登记摘要。下方命令只做清点，每棵目录树按相对路径排序，记录目录和普通文件内容 SHA-256，计算整个清单的 SHA-256。链接、重解析点和特殊文件不受支持。把输出中的 `runsSha256` 与 `toolsSha256` 通过独立交接交给复核人。复跑时不要现算现用。

```powershell
$runner = "tests/library/audit/run_historical_regressions.py"
python -B $runner --fingerprint-android $runs $tools
```

## 复跑

从独立记录取得 `$webPin`、`$runsPin` 和 `$toolsPin`，均为 64 位小写 SHA-256。可只给其中一个平台的完整参数组。标准输出为 JSON，标准错误为执行日志，分开保存到输入目录之外。

```powershell
python -B $runner --web $matrix $webPin --android $runs $runsPin $tools $toolsPin
python -B -O $runner --web $matrix $webPin --android $runs $runsPin $tools $toolsPin
python -B tests/library/audit/test_historical_inputs.py -v
```

常规发现或单个测试文件也可在专用子进程中设置以下环境变量。每个平台独立选择，同组缺项、空值或摘要错误导致导入失败。仅专用入口统一检查无跳过及运行前后摘要。常规全套另需项目测试指南列出的宿主工具链。

```powershell
$env:NOVA_REBUILT_WEB_MATRIX = $matrix
$env:NOVA_REBUILT_WEB_PIN = $webPin
$env:NOVA_REBUILT_ANDROID_RUNS = $runs
$env:NOVA_REBUILT_ANDROID_RUNS_PIN = $runsPin
$env:NOVA_REBUILT_ANDROID_TOOLS = $tools
$env:NOVA_REBUILT_ANDROID_TOOLS_PIN = $toolsPin
foreach ($suite in "audit", "platform/android", "platform/web", "platform/mobile_web") {
    python -B -m unittest discover -s "tests/library/$suite" -p "test_*.py" -v
    if ($LASTEXITCODE) { throw $suite }
}
```

结束该子进程即可恢复默认选择。负例包括历史原生包的 `sources.json`、托管包的 `shipping_coreclr_diag_bloat`（4,588,400 B，压缩后 1,667,744 B）和无实测时的移动门禁 `BLOCKED`。这些预期拒绝通过测试，不表示历史包可发布。
