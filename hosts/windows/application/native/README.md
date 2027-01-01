# Windows x64 窗口的纹理与提交

[开发直读和发行挂包](../../../../specs/012-game/contracts/install.md) · [Direct](../../../../engine/library/direct/public/nova/direct.hpp) · [DirectPreview](../../../../engine/library/direct_preview/README.md)

## 影响与迁移

TASK-012-08 的正式窗口消费同版 C# 绘制记录。原先两档都读打包纹理，编辑源 PNG 后不能立刻复验。现在由安装工具按档选择 `NovaSurface.dll`，窗口、时钟和输入仍由托管宿主拥有。首次迁移需一起重建窗口、原生适配器、预览库和两档应用。旧验收窗口继续使用自己的 ABI。回退时按安装清单恢复整档。设备、来源和显示回执均限本次运行。

- **开发档**　在开发程序旁安装 `NovaDirectPreview.dll`。托管端按项目声明顺序读取源图。原生适配器调用 Windows Imaging Component 从内存解码为直通 alpha 的 RGBA8，交给 `OpenWithCapacity` 创建的 32 槽设备。16 个活动槽可与整组候选同时驻留。即使只改一张图，显示也始终使用完整槽表。普通源图重载无需准备纹理包。
- **玩家档**　直接链接安装前缀内的 `Nova::Direct`、资源与运行时静态库。只打开由安装清单指向的发行目录，绑定兼容摘要、交付摘要与首个纹理 GUID。从挂载版本取得连续 16 个纹理的租约，关闭时释放。玩家 DLL 不包含源图解码入口、预览库或开发命令。

## 调用边界

Windows x64，C 调用约定。每个进程同时只有一个活动的窗口适配器，窗口所属线程同步调用。外部指针只借用至返回。返回 0 表示成功。其余值为阶段乘 100 加状态。传递的窗口直到成功关闭后才允许销毁。

1. `LiveOpen` 绑定原生绘制窗口、画布宽高、绝对纹理目录、两个十六进制 SHA-256 和首 GUID。开发档只核对参数形状，源文件及其版本由项目读取端把关。玩家档通过同源 Direct 私有入口直接使用可见窗口，客户区允许两个轴同时按相同正整数缩小。设备以画布尺寸绘制并回读，呈现时取每格左上角像素。比例固定，尺寸变化须关闭重开。见[兼容、迁移与像素验证](../../../../tests/play/desktop/scaled_player/README.md)。
2. 仅开发档在首次绘制前和源图变更时调用 `ViewImages`。输入为 16 组连续的小端 32 位长度与对应的 PNG 字节，无尾随数据。零长度保留该槽已有图像，初次必须给出全部 16 张。每份 PNG 最多 16 MiB，单边不超过 4096，解码后最多 32 MiB，整批输入含长度最多 64 MiB。解码或暂存失败释放本批候选，旧槽表不变。2704 为输入或解码失败，2706 为超出容量，2809 为内部清理失败，出现该错误须关闭设备。
3. `ViewDraw` 接收 1 到 128 个 `GameFrame` 绘制记录，每条 10 个 32 位字，按提交顺序绘制。单位矩形到左上原点像素的六个矩阵值必须有限，第 7 字为 RGBA，第 9 字为零基纹理槽。标签和对象号仍归项目。提供足够的 RGBA8 输出空间与 64 字节接收结构。分别读取提交、回读和呈现结果。1701 表示暂时遮挡，恢复后只重画，禁止为补证重跑游戏逻辑。设备失败另行关闭和重建。
4. 开发档有独立可见客户区时，用 `ViewBlit` 将托管端已采样的紧排 BGRA8 自上而下复制到同线程的另一个窗口。只有该调用也成功才可确认本次客户区更新。玩家档保留此导出，正常呈现无需调用。设备提交不能代替显示证明。
5. `ViewClose` 结束绘制，归还纹理、挂载和设备，再释放文件。若尚在排空，保留窗口并在所属线程再次关闭。每档独立构建，修改输入或切档后重建并按同一清单复验。

**源图发布后的重画约束。** `ViewImages` 成功即更换整组槽位，并把旧纹理交还设备等待回收。调用前应完成项目候选的准备和验证。成功后禁止以新图重放旧视图的绘制记录或旧会话的截图请求。遇到暂时遮挡，窗口保留可见旧帧，帧循环只重试本次待显示的绘制记录。发布后无法配套提交项目状态或出现永久设备失效时，必须关闭并用完整有效的一组输入恢复。

## 单独构建

在项目根以 Windows x64、Visual Studio 2026 Build Tools 和 CMake 运行。下方的 `$sdk` 为包含 `native-sdk` 的已装 SDK，`$preview` 为[应用专用预览安装前缀](../../../../engine/library/direct_preview/README.md)，`$out` 为全新仓外目录。先配置预览库工程并传入 `-DNOVA_DIRECT_PREVIEW_APPLICATION=ON`，再用该前缀构建下方的开发档适配器。零参数预览直接使用可见窗口，受控会话的独立客户区继续调用 `ViewBlit`。

```powershell
cmake -S hosts/windows/application/native -B "$out/pack" -G "Visual Studio 18 2026" -A x64 -DNovaSurfaceProfile=pack "-DNovaSdkRoot=$sdk"
cmake -S hosts/windows/application/native -B "$out/preview" -G "Visual Studio 18 2026" -A x64 -DNovaSurfaceProfile=preview "-DNovaDirectPreviewRoot=$preview"
foreach ($mode in @("pack", "preview")) {
    cmake --build "$out/$mode" --config Release --parallel 2
    cmake --install "$out/$mode" --prefix "$out/install/$mode" --config Release
}
```

封装前按[同帧对照](../../../../tests/play/flow/render/README.md)逐档复建、检查导出与依赖、回放坏图和坏挂载。应用试验使用经过校验的这三份 DLL，并要求对应的 Microsoft VC++ x64 运行库。开发 DLL 不能覆盖玩家 DLL。
