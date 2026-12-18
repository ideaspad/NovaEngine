# N02 Windows x64 容器内存检测

在 x64 MSVC 开发者命令行中从仓库根目录运行。需要 C++20、Windows SDK 和匹配工具集版本的 x64 AddressSanitizer 运行库、导入库与符号解析器。输出目录必须在仓外且为空。

```powershell
python -B tests/asan_native/verify.py --output "$env:TEMP/nova-n02-asan-$([guid]::NewGuid())"
python -B -m unittest discover -s tests/asan_native -p "test_*.py"
```

默认从 `VCToolsInstallDir` 读取 ASan。使用独立解压的同版 MSVC 组件时，通过 `--asan-root` 或 `NOVA_MSVC_ASAN_ROOT` 指向含有 `lib/x64` 和 `bin/Hostx64/x64` 的工具集版本目录。指定路径无效、运行库缺失或使用 x86 环境时将失败。

入口复用 [SUST01](../sust01_container_san/verify.py) 源码。先运行干净样例，再分别触发堆越界写、普通堆释放后使用和 Nova 分配器释放后使用。每个故障进程都须以指定退出码 86 结束，并在日志中给出对应的 ASan 错误类型、样例源码位置和完整摘要。随后对比 Release 和 ASan 两档的八组容器用例、检查计数、分配账本和指纹。输出包含 `summary.json`、编译与运行日志、二进制及调试符号。

通过范围限于上述 Windows CPU 样例。游戏包运行、图形设备、调试层、GBV、DRED 和 Web ASan、UBSan、LSan 各自独立验收。
