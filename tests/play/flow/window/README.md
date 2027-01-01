# 窗口层离线复核

[Windows 客户区](../../../../hosts/windows/application/window/README.md) · [原生调用边界](../../../../hosts/windows/application/native/README.md) · [可玩工程](../../../../specs/012-game/contracts/game.md)

在 Windows x64 仓库根目录使用 Python 3.11 以上和 .NET 10 SDK。选择同一版工程工具生成的开发档与玩家档 `Nova.Language.dll` 所在目录。原生输入是同时包含 `preview/` 和 `pack/` 的安装前缀。示例中的变量由本批构建设置，输出目录需在仓外且尚不存在。

~~~powershell
python -I -B -S -X utf8 tests/play/flow/window/run.py --dotnet $Dotnet --preview $PreviewClient --pack $PlayerClient --native $Renderer --out $NewOutput
~~~

两档各使用独立的包缓存、临时目录和构建输出。命令检查 C# 代码、输入库与复制后的原生库摘要。报告写入 `report.json`。不传 `--native` 时只执行托管检查。

- 复核绘制记录上下界、回执布局、创建线程、视口缩放和有符号输入坐标。按七种采样配置逐个核对输出颜色，包括 1080 × 1800 映射的两个按钮边缘。
- 对不持有 HWND 的窗口对象验证失焦、停用、隐藏、最小化和捕获中断。验证旧松开失效、新帧前拒绝按压、计时重置和 32 位消息时钟回绕。玩家档按元数据核对原图读取和开发输入入口未编入。
- 开发档在隔离目录构造字节输入，验证源图上传协议、同长度同时间戳换字节、坏批次、缺图、锁定与修复，失败不得更新旧摘要。字节夹具不替代 PNG 解码。
- 传入原生目录时，通过实际应用的 P/Invoke 声明逐档验证空 HWND 和未打开状态，关闭两次。运行期不创建窗口、不启动 GPU。完整展示与受理要另外运行应用，核对回执与客户区截图。
