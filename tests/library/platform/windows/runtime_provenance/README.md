# Windows 托管运行时来源复核

适用 SPEC-010 的 LBSHIP-01、FR-010-13 和 TEST-010-13。用 [verify.py](verify.py) 为 Windows 托管发行包中的 app-local `.NET 10` 核心本地运行时生成并校验 SHA-256 锁定的 `nova.library.runtime_provenance.v1` 清单。

## 设计边界

- Windows 托管发行打包（`tools/project_builder/nova_builder/platform_windows.py`）在 `shipping` 档自动剔除调试、诊断与未使用本地二进制（`createdump.exe`、`mscordbi.dll`、`mscordaccore.dll`、`mscordaccore_*.dll`、`Microsoft.DiaSymReader.Native*.dll`、`clretwrc.dll`、`clrgcexp.dll`、`msquic.dll` 及未使用的 `System.IO.Compression.Native.dll`），并在打包后强制确认 `app/dotnet/` 下不含任何已剔除项。
- 剩余核心 CoreCLR 本地二进制（`hostfxr.dll`、`hostpolicy.dll`、`coreclr.dll`、`clrjit.dll`、`clrgc.dll`、`mscorrc.dll`）由 Microsoft 官方构建并带 Microsoft Authenticode 签名，其内置上游构建路径前缀为 `D:/a/_work/1/s/src/runtime/`。本工具把这些文件逐字节绑定到隔离工具链 `--dotnet-root` 与独立清单 SHA-256，支持开启 `--verify-authenticode` 校验数字签名。
- 本工具仅使用 Python 3.11+ 标准库，不启动游戏程序、不修改输入目录，且默认拒绝符号链接、重解析点、重复 JSON 键和任何已禁用的调试工具。

## 命令

在仓库根执行：

```powershell
# 生成来源清单并记录输出中的 manifestSha256
python -B tests/library/platform/windows/runtime_provenance/verify.py generate `
  --dotnet-root $dotnetRoot `
  --app $appDir `
  --out $manifestPath `
  --verify-authenticode

# 使用独立冻结的 SHA-256 校验应用与工具链是否逐字节一致且签名有效
python -B tests/library/platform/windows/runtime_provenance/verify.py verify `
  --manifest $manifestPath `
  --pin $manifestPin `
  --app $appDir `
  --dotnet-root $dotnetRoot `
  --verify-authenticode
```

离线单元测试：

```powershell
python -B -m unittest tests/library/platform/windows/runtime_provenance/test_verify.py -v
```

## 判定范围

- 退出码 `0` 且 `status == "MATCHED"` 表示清单摘要、架构字段、禁用调试工具检查、应用与 `--dotnet-root` 逐字节哈希一致；启用 `--verify-authenticode` 时还证明每个锁定 DLL 的 Windows Authenticode 状态为 `Valid` 且签发主体为 Microsoft Corporation。
- 任何缺失、篡改、注入调试工具、错误摘要、重复键或符号链接均返回退出码 `1` 与 `status == "REJECTED"`。
- 本工具不替代应用回执核验、发行隔离全量扫描或桌面 D3D12 实测。
