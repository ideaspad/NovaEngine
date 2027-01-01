# Windows 应用构建与导出复核

对应 PLRACE-01 至 03 的构建部分和 PLROUND-01 的安装输入。先用[安装内的命令](../../../../sdk/packaging/application/build/README.md)分别构建两款游戏的两种档位，保存构建返回的 `pin`。这里验证初始交付目录和归档的一致性，不启动游戏，不占用窗口，也不代替签发、实玩、异机或后制业务验收。

在仓库根执行。第一个命令只需 Python 3.11+。第二个命令读取已知摘要的应用 SDK 和单次构建输出，`$out` 是全新的仓外目录。

~~~powershell
python -I -B -S -X utf8 tests/play/flow/build/test_builder.py -v
python -I -B -S -X utf8 tests/play/flow/build/verify_export.py --sdk $sdk --sdk-pin $sdkPin --build $build --pin $buildPin --out $out
~~~

每个档位需重复第二条命令，传入其独立的 `build.json` 所在目录与 SHA-256。复核器先只读核对原件，再将 `app/`、ZIP 和 `build.json` 复制到一个含中文和空格的临时路径，不带工程、签发目录或 `work/`。逐件核对成功后，分别用错误收据摘要、缺失业务模块、改过的公开声明、多余 DLL 和夹带文件的 ZIP 尝试复验。每次恢复后继续，最后核对还原的副本和最初的源。所有变动仅发生在临时副本。

输出按顺序记录每一步的退出码和诊断，全部核对完毕才生成 `report.json`。原件和还原后的副本应返回相同的构建摘要与归档摘要，五个改坏的输入均应以退出码 2 和对应位置拒绝。故意改变预览档中的游戏值属于新的编辑状态，要保留初始交付副本供本测试使用。

## 从同一份源重编业务模块

另取一份与 `build.json` 完全同版的正式工程，`$project` 指向该工程，`$dotnet` 指向 .NET SDK 10.0.405 的可执行文件，`$compileOut` 为全新仓外路径。以下复核不需要签发密钥。

~~~powershell
python -I -B -S -X utf8 tests/play/flow/build/verify_compile.py --sdk $sdk --sdk-pin $sdkPin --build $build --pin $buildPin --project $project --dotnet $dotnet --out $compileOut
~~~

第一份隔离副本新增 `Scripts/Features/隔离编译验证.cs`，由 SDK 纳入实际编译集，须从该文件报出 CS0103 且不产出业务模块。另一份干净副本直接引用已核对的安装中宿主与同档位客户端 DLL，逐项核对 MSBuild 编译列表。恢复后的 `Game.Business.dll` 应与原始签发版逐字节相同。两次都不加载模块、不发布候选。最后重读原导出与源工程，报告和真实编译日志留在 `$compileOut`。
