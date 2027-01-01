# 正式应用源输入检查

[星潮](../../../../games/Starfall/Application/README.md)和[星港](../../../../games/Starport/Application/README.md)各自持有应用清单、编译声明、业务模块和场景输入。这里验证[源读取器](../../../../sdk/packaging/application/source/project_source.py)只收集当前工程的有效输入，不执行游戏代码。见[工程接入契约](../../../../specs/012-game/contracts/application.md)。

在仓库根使用 Python 3.11 以上和仓外临时目录运行以下命令。

~~~powershell
python -I -B -S -X utf8 -m unittest discover -s tests/play/flow/project -p 'test_*.py' -v
~~~

用例核对两款工程导出到中文路径后的相对文件、全部编译项、声明摘要、两套 PNG、放置号和本地号登记。新增同名嵌套源码和任意业务模块后，模块须先在 `sourceRoots` 登记。错误的工程、主题、模块、档位、尺寸、授权、外部引用或链接应被拒绝，恢复原件后重新取到原摘要。将 SDK 工具单独移走后，调用方不得借用仓库里的同名工具。

另用解压后的同一份 Windows 应用 SDK 运行以下命令。先把 `$sdk` 和 `$pin` 设为安装根和交接的 `application-sdk.json` 文件摘要。

~~~powershell
python -I -B -S -X utf8 "$sdk/kit/verify.py" --sdk-pin $pin
if ($LASTEXITCODE) { throw 'SDK verification failed' }
foreach ($game in 'Starfall','Starport') {
    $result = python -I -B -S -X utf8 "$sdk/source/project_source.py" --project "games/$game"
    if ($LASTEXITCODE) { throw "Project verification failed for $game" }
    $result | ConvertFrom-Json | Format-List name,namespace,entry,business,sources,pin
}
~~~

实际编译见[单应用构建](../../../../sdk/packaging/application/build/README.md)。构建器用 MSBuild 导出 `Compile`、`NovaPackOnly` 和 `DefineConstants`，逐项核对编译集合及档位，再验证业务模块与宿主绑定。应用清单检查不代替装包、运行和输入验证。
