# Android 双后端集成作业（LBSHIP-04）

对应 [LBSHIP-04](../../../specs/010-library/work.md)。前置为 `LBPORT-04`（07 Android 托管样本实机签收）及 06、10、12。

## 离线交叉编译与验包

使用 Android NDK r28c（`arm64-v8a`、`android-29`）、VMA 3.0.1、Android SDK Build Tools 36.0.0、JDK 21 及 .NET 10 Android CoreCLR 工作负载，在仓外独立目录执行：

1. 使用 [build_sdk.py](../../../tests/library/platform/android/build_sdk.py) 编译安装 Android arm64 公开 SDK（含 `graphics/gles3/{dev,ship}` 与 `graphics/vulkan/{dev,ship}`）。
2. 使用 `tools/project_builder/nova_platform.py export --target android` 导出可移位工具包，再以 `--backend gles3` 与 `--backend vulkan` 分别构建 `native`（无 VM）与 `managed`（CoreCLR）的 `development` 与 `shipping` APK。
3. 使用 [verify_apk.py](../../../tests/library/platform/android/verify_apk.py) 核验 APK 签名、包名与启动 Activity、`minSdkVersion=29`、`AArch64` ELF 依赖隔离、符号导出及内嵌 `p/`、`q/` 资产摘要。验签需要同时指定 `--ndk` 和 `--android-sdk`，核实每个包的 `toolchain.signatureVerified=true`。

可在仓库根目录用 [build_matrix.py](../../../tests/library/platform/android/build_matrix.py) 串联上述步骤。PowerShell 示例中，`$ndk`、`$sdk`、`$jdk` 是三套工具的根目录，`$dotnet` 是含 Android 工作负载的可执行文件，`$vma` 包含 `vk_mem_alloc.h`。`$content` 包含 `dev-p`、`dev-q`、`ship-p`、`ship-q` 四个 V05 目录。使用本轮独立的离线 NuGet 缓存，按[运行时来源说明](../../../tests/library/platform/android/runtime_provenance/README.md)提供来源清单及独立摘要。`$out` 必须是新仓外目录。

```powershell
$job = @('-B', 'tests/library/platform/android/build_matrix.py',
         '--ndk', $ndk, '--android-sdk', $sdk, '--java', $jdk,
         '--dotnet', $dotnet, '--nuget-cache', $cache, '--vma', $vma,
         '--runtime-sources', $sources, $sourcesPin, '--content-root', $content,
         '--cells', 'all', '--archive', '--out', $out)
python @job --dry-run
if ($LASTEXITCODE -ne 0) { throw 'Android 输入或工具链不完整' }
python @job
if ($LASTEXITCODE -ne 0) { throw '检查已保留的构建与隔离报告' }
```

保留 `apps`、`kit`、`archives`、`reports` 与各个中间构建目录。检查仓外 `$out` 的 `reports` 子目录中 `build-matrix-summary.json` 是否记录 `fullMatrix=true`、`status=PASSED_OFFLINE_ONLY`、`deviceExecution=not_run`。复核每个包的体积检查、四份发行隔离检查、两份托管发行程序集存储及来源检查。单独通过 `android-matrix.json` 或 `--compare-dir` 不能代替这些检查。

独立复核时用 [check_android_matrix.py](../../../tests/library/platform/android/check_android_matrix.py) 传入 `--kit` 目录与原摘要、八组 `--app` 目录与回执原摘要、`--project` 原项目、上述 NDK、SDK 和 JDK，以及新的 `--out` 文件和 `--archive` 目录。比对矩阵及八个 ZIP 的 SHA-256。模板变化时重新构包，保留旧批结果。仅做历史复查时，`--skip-template-check` 不验证当前仓库模板一致性。

## 物理真机验收边界

离线构包通过仅证明交叉编译、链接隔离与签名完整。关闭 `LBSHIP-04` 必须在独占预约的物理 ARM64 真机上分别验证 GLES3 与同一 Vulkan 包（1.1 基础档与 1.3 增强档能力协商，禁止静默切 GLES），覆盖触摸与取消、切后台、方向旋转、Surface 销毁重建与退出清理，并经独立复核。

按[设备矩阵步骤](../../../tests/library/platform/android/README.md#八个包的十二项实机复核)同时开启 `--require-vulkan-caps` 和 `--require-gles3-context`。八包共十二项，缺测退出 2，证据无效退出 1。合成日志、主机编译、单独的连续恢复及成本复核均不可填充缺失项。
