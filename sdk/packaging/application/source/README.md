# 正式项目的输入边界

在一份完整安装中执行 `python -I -B -S -X utf8 source/project_source.py --project <游戏根>`。返回项目名、声明、相对路径与摘要。构建器也能调用 `inspect_project(project)`，失败抛出 `ValueError`，不会运行 MSBuild 或游戏。代码构建另行进行。

应用从原工程的 `nova.project.json` 继承项目身份、横竖屏、纹理槽和两套 PNG。开发方将 `Application/` 放进工程，使用 `application.json` 指定入口、设计尺寸、首发业务与默认权限，`Project/` 保存创作声明、C# 类型、JSON 和本地号历史。原工程和原作验收仍可单独导出。既有类型的 JSON 数值可从开发副本直接重读。源码、类型或公开声明改变时要重新构建并签发。

构建器从干净副本读取 [Business.csproj](Business.csproj)，用同一 SDK 校验编译声明，再把 `Scripts/` 和应用声明 `sourceRoots` 所列各目录下全部 C# 文件编为 `Game.Business.dll`。新增业务模块时，在 `Application/` 下新建一级目录并在应用声明中登记。项目类型由创作工具独立生成。纹理美术脚本不在编译集。请将 `obj`、`bin` 和安装物放到源目录以外。出现重定向、编译声明偏移、身份冲突或漏件时，恢复原输入后重新取快照。复制前后的相对路径和文件摘要必须逐项一致，实际编译集合仍需与声明核对。

两档共用 `Nova.Desktop.dll` 定义的 `Nova.Application.IApplication` 接口，以 `Project.Game` 为入口。构建参数 `HostBin`、`TypeBin`、`Presentation` 分别指向对应宿主、项目读取库与表现组件的隔离目录。传 `Profile=preview` 或 `Profile=pack`。后者同时设置 `NovaPackOnly` 和 `NOVA_PACK_ONLY`，不编译开发观察入口。签发构建还传 `NovaProject` 和 `NovaHostPin`，将项目命名空间、宿主程序集摘要写入业务模块。签发前核对两项及档位。源清单只描述项目约束，写入授权与实际运行证据分别核对。
