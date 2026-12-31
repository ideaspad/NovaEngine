# SPEC-010 主机回归

[交接页](../../specs/010-library/plan.md)列出当前批次的工具和独立摘要。[verify_host.py](verify_host.py) 在仓库外记录命令、日志和结果。它适用于 Windows x64 主机，覆盖文档、脚本、项目构建器的 Windows 平台测试、终审工具自身的单元测试、库目录下各个测试根、CPU 契约、Node.js 对照和两种就绪检查。它不启动桌面应用、浏览器、ADB 或设备，不执行正式终审。

## 准备输入

使用 Python 3.11+、Git、MSVC x64 开发环境、Windows SDK、CMake、Ninja、.NET 10 SDK、Node.js 和 pngjs 7。工具链和输入放在仓外，进入本次独立的 PowerShell 进程后设置变量。涉及编译与资源时按[分端作业](../../tests/library/platform/README.md)准备依赖。

- 从保留 Git 历史的检出目录运行。[Android 体积回归](../../tests/library/audit/test_android_shipping_history.py)会从本地对象库读取修复前的工程，可用 `git cat-file -t f7e7a369b1ea3d510a73c1406cd56bd9364c3d2b` 确认输出为 `blob`。只有源码快照时该用例会跳过，主机检查会失败。
- `NOVA_LIBRARY_SDK` 指向本次源码构建的分发 ZIP，`NOVA_LIBRARY_TOOLS` 指向与其配套的内容工具目录。生成器或工程格式变化后，用同一 ZIP 重新生成[跟踪样本](../../tests/library/trace/fixtures.py)与[更新样本](../../tests/library/trace/updates/fixtures.py)，分别将输出目录设为 `NOVA_TRACE_DATA` 和 `NOVA_UPDATE_DATA`。
- `NOVA_TRACE_HISTORY` 指向本次编译的 `history_test.exe`，供[图像分片测试](../../tests/library/trace/test_image_parts.py)启动本地会话。构建步骤见[跟踪模块 CPU 回归](../../tests/library/trace/updates/README.md)。`NOVA_VMA_INCLUDE` 指向 Vulkan Memory Allocator 头文件目录。
- `ANDROID_NDK_HOME` 指向 Android NDK，`NOVA_ANDROID_CORECLR_PACK` 指向本档 Android arm64 运行时包。
- 按[历史输入说明](../../tests/library/audit/HISTORICAL_INPUTS.md)选择原批材料，或成套给出独立重建的 Web 矩阵、Android 运行目录和工具目录及其冻结摘要。每组变量缺项、摘要错配或回归跳过都会失败。回归方法保留原名，使用重建数据时不认定原批字节相同。

## 执行与交接

在仓库根运行。每次给出不同的全新仓外目录。`$pngjs` 指向含 package.json 的包根目录。优化模式用 `python -OB` 启动并核对两轮各组的用例数与名称摘要。输出目录可以包含中文和空格。

```powershell
python -B ci/library/verify_host.py --out "$out" --pngjs "$pngjs"
if ($LASTEXITCODE) { throw '主机回归有失败，保留原始输出' }
```

另存命令输出的报告 SHA-256。接收人用同一版源码、原报告和各步日志核对，`$pin` 必须取自独立记录。回读重建预期的步骤和命令，逐一核对日志摘要与判据，不执行日志里的命令。移动整个结果目录无需改写路径。

```powershell
python -B ci/library/verify_host.py --verify "$out" "$pin"
if ($LASTEXITCODE) { throw '报告与日志不一致' }
```

`PASSED_HOST_ONLY` 表示以上范围通过。工程检查须全部通过，发行模式若返回 2，必须同时有一致的受阻项及对应原因。发行就绪只表示可以进入独立复核。当前真实桌面运行、已签 APK 的只读核对、iOS 主机交叉构建与硬件缺口另见 [07](../../specs/010-library/evidence/TASK-010-07.md) 和 [13](../../specs/010-library/evidence/TASK-010-13.md)。
