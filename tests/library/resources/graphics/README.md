# 两个 World 的资源换版与设备恢复

[资源服务与版本](../README.md) · [图形接口](../../../../engine/rendering/library/public/nova/graphics.hpp) · [验收记录](../../../../specs/010-library/evidence/TASK-010-10.md)

## 最短接入路径

1. 用独立资源 SDK 安装 Runtime、World、Resources 和 WorldResources。图形库需要支持纹理接点 1 的同版包。通过 [独立构建](../../../../engine/rendering/library/CMakeLists.txt) 安装一个后端，外部应用只需要 `find_package(NovaGraphics 1.0.0 EXACT CONFIG REQUIRED)` 和 `Nova::Graphics`。一个构建目录对应一套 SDK 和一个档位。替换前缀时应重新配置干净目录，避免旧版 CMake 包缓存。不要把发行前缀覆盖在带测试头的目录上。
2. 由应用提供原生窗口或 WebGL2 画布，按 [suite.cpp](suite.cpp) 的顺序启动 Runtime 和两个服务。首次挂载后启用维护，登记 Worlds，再在 Ready 调用一次 `graphics::Open`。配置、窗口和画布标识须在排空期间保持有效。宿主按事件机会调用维护。处理候选要检查 `InspectChange`，准备可以跨多帧。
3. 在游戏回调中调用 `FrameMount` 取得本帧版本，在提交回调中把同一帧、构建、资源代次和非零提交序号交给 `Draw`。同帧后续提交须增加序号。场景引用用快照，直接提交由应用持有租约。持续跟踪的批次通过 `Output.batches` 关联原始视图、段和项。看 [scene.cpp](scene.cpp) 和 [direct.cpp](direct.cpp)。
4. 提交成功后分别核对 `Receipt` 的读回、呈现与队列令牌。需要截图时由调用方提供按左上原点排列的 RGBA8 空间。当前读回是同步操作。延迟处理必须保留当时的回执和像素副本。同目录再次挂载也有新代次，设备重建后旧令牌过期。用 `First` 区分资源、组件字段和直接批次的首次使用。
5. 确认失效后调用 `Recover`，继续维护并等待旧内容重建。若之前有同版有效帧，可 `Redraw` 而无需重跑游戏。遇到不确定的提交进入隔离，停止时只接受可信的丢失或独立队列收尾信号。不能靠等待固定帧数释放。归还在途工作、快照和读者，停止后继续泵送至 Stopped，再释放 Runtime 和窗口。

## 从独立安装包复验

在仓库根使用 PowerShell。使用 Python 3.11+、MSVC x64、Ninja、CMake、Windows SDK 的 DXC、D3D12 验证层、具有 WebGL2 的桌面 Chrome 以及同版的 Emscripten、Node 和缓存。先按[资源服务说明](../README.md)生成输入和 CPU 安装树。参数均为绝对路径。下例的变量指向各自文件或目录。

| 变量 | 输入 |
| --- | --- |
| `$root` | 本次仓外工作目录。以下各输出子目录事先不存在 |
| `$toolsZip`、`$data` | 09 的离线 SDK ZIP 和 [make_inputs.py](../make_inputs.py) 输出根，后者含 argv.json 和 out 目录 |
| `$win`、`$web` | 两端当前 10 CPU 验收的 retired-P、consumer-sdk 目录，各带六个安装前缀 |
| `$oldWin`、`$oldWeb` | 之前不含纹理接点的同布局安装，用于验证旧包拒绝与恢复 |
| `$dxc`、`$em`、`$node`、`$cache` | dxc.exe、含 em++.bat 的目录、node.exe 和同版预热缓存目录 |
| `$chrome`、`$port` | chrome.exe 和已预约的回环端口，图形设备须独占 |

```powershell
$test = 'tests/library/resources/graphics'
python -B "$test/make_atlas.py" --sdk $toolsZip --out "$root/atlas"
python -B "$test/build_windows.py" --sdk $win --old-sdk $oldWin --dxc $dxc --out "$root/w"
python -B "$test/build_windows.py" --apps --from-sdk "$root/w/sdk" --out "$root/windows"
python -B "$test/build_web.py" --sdk $web --old-sdk $oldWeb --emscripten $em --node $node --cache $cache --out "$root/b"
python -B "$test/build_web.py" --apps --from-sdk "$root/b/sdk" --emscripten $em --node $node --cache $cache --out "$root/web"
python -B "$test/browser.py" stage --build "$root/web" --data $data --atlas "$root/atlas" --out "$root/site"
python -B "$test/run_windows.py" --build "$root/windows" --data $data --atlas "$root/atlas" --out "$root/win-log"
python -B "$test/browser.py" run --window --site "$root/site" --chrome $chrome --port $port --out "$root/web-log"
python -B "$test/verify.py" --windows "$root/win-log" --windows-build "$root/windows" --web "$root/web-log" --web-build "$root/web" --data $data --atlas "$root/atlas" --out "$root/compare"
```

按顺序执行并检查每一步的退出码。构建器复制安装树，分开配置开发、发行及故障变体。只有测试变体显式打开 `NOVA_GRAPHICS_TESTS`。Windows 的丢失用例使用当前进程的隐藏窗口，只移除本应用创建的测试设备。Web 使用独立用户目录、真实桌面窗口和浏览器的上下文丢失扩展，等待可信事件。若实际显卡无法识别，保留失败回执。

## 要核对的记录

| 入口 | 观察点 |
| --- | --- |
| [switch](switch.cpp)、[invalid](invalid.cpp) | 缺切片、最后上传失败、坏包、错误版本和输出容量均保留上一幅有效图。修复后同帧双 World 切换，另验故障档隔离退出 |
| [hidden](hidden.cpp)、[control](control.cpp) | 首次生效与离屏实例首次提交分开记录，取消一方不改变另一方 |
| [atlas](atlas.cpp)、[direct](direct.cpp) | 切片边界、镜像旋转、透明混合、显式子项零、占位身份、同帧重放 |
| [retire](retire.cpp)、[loss](loss.cpp) | 分开观察最后读者、最后提交与实际回收。记录真实完成顺序。丢失时另验重绘、旧票、旧图像的应用层迟交及新请求 |
| [load](load.cpp) | 65 张纹理按需加载、复用和换版。每帧记录读量、上传量、峰值及采样区间 |

验收图固定为 64×32。普通点和所有 alpha 分量精确检查。图集半透明源在不透明黑底上的 RGB 仅允许相对最近整数差 1。两端分别比对后另算端间差异。计时包含同步回读、日志和呈现，不含外层等待，不能当作常规游戏帧率。测试覆盖桌面 D3D12 和 WebGL2，移动端与正式应用交付按各自工作包复验。
