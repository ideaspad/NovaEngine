# 在运行中的游戏里查询原帧

[TEST-010-12 / V07](../../../specs/010-library/contracts/README.md) · [实测记录](../../../specs/010-library/evidence/TASK-010-12.md) · [控制和观察边界](../../../docs/architecture/target/devtools.md)

这是安装 SDK 的外部游戏。入口、两个 World、输入规则、绘制顺序、UI 标签、可切换的交付和脚本处理均由应用决定。只有开发游戏显式链接 Nova::Trace。观察端通过本机管道或浏览器页面与活实例通信。读图和选区不重新绘制。

## 从安装包复跑

从仓库根使用 x64 MSVC 开发环境、CMake、Ninja、Python、Windows SDK 的 DXC、Emscripten 及匹配的 Node 和预热缓存。Windows 需可用的 D3D12 硬件和验证层。Web 需能使用硬件 WebGL2 的桌面 Chrome。先登记独占显卡和回环端口，两个运行命令串行执行。故障档会使本应用的设备或上下文失效，使用隔离的测试进程。

以下 PowerShell 变量为绝对路径。$Out 取仓外新目录，$Zip 指向 09 的工具 SDK 压缩包，$WinCPU 和 $WebCPU 分别为 10 移位后的 CPU 库根，含 runtime、world、resources 及配置依赖。保留安装目录同级的 sdk.json 和 inputs.json，Web 还需 consumer-sdk.json。$Dxc、$Node、$Chrome、$Nm 分别指向 DXC、Node、Chrome 和 llvm-nm，$Dumpbin 指向 MSVC x64 工具目录下的 dumpbin.exe，$Em 为 emscripten 目录，$Cache 为匹配缓存。各命令的输出目录须分开，有一步失败就保留原件，换目录重跑。保持生产、应用和验证的输入不变。

```powershell
$T = 'tests/library/trace'
$Wasm = @('--node', $Node, '--emscripten', $Em, '--cache', $Cache)
python -I -B -S "$T/fixtures.py" --sdk $Zip --out "$Out/data"
$env:NOVA_TRACE_DATA = "$Out/data"
python -B -m unittest discover -s $T -p "test_*.py"

python -B "$T/windows_sdk.py" --sdk $WinCPU --dxc $Dxc --jobs 4 --out "$Out/wp"
python -B "$T/windows_sdk.py" --from-sdk "$Out/wp/sdk" --apps --jobs 4 --out "$Out/wa"
python -B "$T/web_sdk.py" --sdk $WebCPU @Wasm --jobs 6 --out "$Out/bp"
python -B "$T/web_sdk.py" --from-sdk "$Out/bp/sdk" --apps @Wasm --jobs 6 --out "$Out/ba"

python -B "$T/session.py" --target windows --build "$Out/wa" --data "$Out/data" --out "$Out/win"
python -B "$T/session.py" --target web --build "$Out/ba" --data "$Out/data" --chrome $Chrome --port 49303 --out "$Out/web"
python -B "$T/verify.py" --windows "$Out/win" --web "$Out/web" --windows-build "$Out/wa" --web-build "$Out/ba" --data "$Out/data" --out "$Out/check"

python -B "$T/header_check.py" --sdk "$Out/wp/sdk" --out "$Out/wh"
python -B "$T/header_check.py" --sdk "$Out/bp/sdk" @Wasm --out "$Out/bh"
python -B "$T/shipping.py" --target windows --sdk "$Out/wp" --apps "$Out/wa" --fixtures "$Out/data" --tool $Dumpbin --out "$Out/ws"
python -B "$T/shipping.py" --target web --sdk "$Out/bp" --apps "$Out/ba" --fixtures "$Out/data" --tool $Nm --out "$Out/bs"
```

每档使用独立前缀和构建目录。禁止把不同安装的头、导出和库拼装进同一个前缀。交付前还需核对清单、链接命令和组合产物。CMake 查找成功只能说明该目录中的目标可解析。

## 取回一张图和一组候选

将以下 UTF-8 JSONL 保存到仓外的 $Steps。命令行控制者须显式允许控制。读者不拥有暂停、输入和单步权限。关闭管道会终止这次游戏进程。

```jsonl
{"op":"hello","role":"control","as":"c"}
{"op":"pause","session":"c"}
{"op":"step","session":"c","mode":"overlay","capture":"pixels","as":"before"}
{"op":"image","session":"c","frame":"before"}
{"op":"region","session":"c","frame":"before","x":8,"y":8,"width":1,"height":1}
{"op":"detach","session":"c"}
```

```powershell
python -B tools/qa_cli/nova_trace.py --host "$Out/wa/build-dev/nova_trace_app.exe" --data "$Out/data" --requests $Steps --out "$Out/query" --allow-control
```

1. [客户端](../../../tools/qa_cli/nova_trace.py)为本次启动生成运行号。以握手出的 Runtime、会话、序号和原挂载为准。显式拒绝也有回包。不要对失败的写操作自动重试。
2. 帧别名保存整张票据。同一 Game 帧能提交两次。选区和图片必须携带原帧、提交、目标及其代次、设备、完成票和两份摘要。历史失效、仍在途和来源缺失分别返回原因。不可拿最近一帧或当前来源补齐。
3. [查询脚本](exercise.py)使用左上原点的 64×32 RGBA8 原图。先把显示坐标按截图缩放和平移映射回原图，再按半开矩形和裁剪范围分页。一个区域可同时命中场景组件、应用直绘和透明 UI。返回绘制来源和不确定性，不能从包围盒推断唯一可见贡献。
4. [运行驱动](session.py)保存原请求、响应、事件、图像及运行身份。[复核器](verify.py)关联安装、源文件、两端会话、原像素与额外退出用例。故障档延后的是已回读数据的交付，用于检查乱序与旧票处理。主机计时包含同步回读，Web 回执仅证明浏览器端提交，不提供物理上屏时刻。
