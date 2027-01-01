# 用 C++20 绘出第一帧

在 Windows x64 的 MSVC 开发者终端中运行。需要 Windows SDK、CMake 3.23 或更新版、Ninja 和支持 Direct3D 12 的显卡。中文路径推荐使用 CMake 4.5.2。示例使用 Release 运行库，目标机需要对应的 Microsoft Visual C++ x64 运行库。

从解压后的 SDK 根目录打开 PowerShell。以下命令会把应用复制到临时目录，只在该目录写入工程副本、构建结果与像素文件。

~~~powershell
$sdk = (Get-Location).Path
$work = Join-Path ([IO.Path]::GetTempPath()) ("NovaFrame-" + [guid]::NewGuid().ToString("N"))
New-Item -ItemType Directory -Path $work | Out-Null
Copy-Item -LiteralPath "$sdk/native" -Destination "$work/app" -Recurse
cmake -S "$work/app" -B "$work/build" -G Ninja -DCMAKE_BUILD_TYPE=Release "-DNovaSdkRoot=$sdk"
if ($LASTEXITCODE) { throw "CMake 配置失败" }
cmake --build "$work/build"
if ($LASTEXITCODE) { throw "编译失败" }
& "$work/build/nova_first_frame.exe" "$work/frame.rgba"
if ($LASTEXITCODE) { throw "首帧失败" }
Get-Item "$work/frame.rgba"
~~~

程序在隐藏的 Win32 窗口上创建 D3D12 交换链，绘制一张纹理，同步读回并呈现后退出。成功时终端显示 `frame=1`、显卡标识、`draws=1` 和 `present=ok readback=ok cleanup=ok`。可选的输出路径必须指向新文件。原始像素为 64 × 48 的 RGBA8，左上角起逐行排列，共 12,288 字节。

要改位置，在项目副本的 `main.cpp` 中将 `Update` 的 `app.sprite.m02` 从 12 改为 4。重跑构建命令并换一个像素文件名，彩色矩形会向左移动 8 像素。程序自己处理窗口消息、开帧、更新、提交、关帧和退出。已开帧时即使更新失败也要关帧，设备清理完成后再销毁窗口。

`content.hpp` 内嵌按 Windows 发行档准备的纹理、目录和摘要。`content_source.hpp` 为资源服务提供只读访问。应用通过 `Nova::Direct` 使用 `Nova::Resources` 和 `Nova::Runtime`，构建只读取 SDK 中的 `native-sdk`。如需验证独立接入，可把这一整个目录复制到新根，在干净的构建目录将 `NovaSdkRoot` 指向新根。无需 C#、.NET、World 或场景框架。完整安装仍原样保留。应用可仅复制 `nova_first_frame.exe` 到符合前述运行条件的机器。
