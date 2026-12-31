# RFOBS-02 在 Windows 追踪一次点击

[TEST-011-10](../../../../specs/011-refactor/spec.md) · [业务层验收](../../../../specs/011-refactor/contracts/agent.md) · [无图形会话](../README.md)

先看同一次操作的两个事实。移动插座版 Circuit 第二次点击“右”时，输入布局仍有按钮 2。业务更新后本帧开始绘制“继续”，该位置对应按钮 7。只有读回图像无法还原点击了哪个按钮。原版在同样的操作后保留按钮 2。两版箱位相同，胜负不同。

## 复跑

在项目根使用 Python 3.11+、.NET 10 x64、Windows SDK、MSVC、CMake 和 Ninja。`$dotnet` 指向 `dotnet.exe`，`$kit` 指向 [RFBASE-01](../../../../specs/011-refactor/evidence/TASK-011-01.md) 的 a07 开发套件 `kit/`。同一轮的 `source.json`、`src/`、`windows/sdk/` 和 `windows/sdk.json` 保留原位置。`$sdk` 指向该 `windows/sdk/`。给各输出参数选择不同的仓外新目录。

**仅托管预检。** 运行原版与移动版的五组输入。检查 SDK 已变化和已插入观察代码两种拒绝，再按原游戏类逐帧检查控件、动作回执和绘制标签。这里没有原生注册，实例和帧号为 0。内容槽由用例提供，不声称设备完成挂载。

```powershell
$sdkPin = "6dadc5dace0c758f4a94ab627c34290456558be7cbb801aec2ecd15ae3f031f4"
python -B -X utf8 tests/refactor/session/windows/test_circuit.py --sdk $sdk --sdk-pin $sdkPin --dotnet $dotnet --out $cpu
```

**开发宿主构建。** 在 `$build` 下分别建立 `original` 与 `moved`。核对各自的 `report.json`、工程修改前后摘要、`package/receipt.json` 和最终链接记录。开发档重新构建启用 `DrawObserved` 的图形库。P 和 Q 保留同一组纹理身份，Q 只更换地板内容。

```powershell
python -B tests/refactor/session/windows/build.py --kit $kit --dotnet $dotnet --variant original --out "$build/original"
python -B tests/refactor/session/windows/build.py --kit $kit --dotnet $dotnet --variant moved --out "$build/moved"
```

**设备采集与离线复验。** 先按[协作规程](../../../../docs/engineering/COLLABORATION.md)登记 Windows-CoreCLR、Windows-D3D12、`device:gpu-10de-24c9` 和 `device:gpu-01`。本机采集脚本会核对显卡为 `10de:24c9`。只有 `drive.py` 启动游戏。它向当前进程自己的隐藏 HWND 投递客户区坐标消息，不移动系统鼠标。证据覆盖 Win32 输入路由、控件和设备渲染。物理鼠标、前台焦点、桌面合成后的可见性及正式发行包需另外验证。保存采集时的 `manifest.json` 和其 SHA-256，后续 `$pin` 使用这份已固定的摘要。

```powershell
python -B tests/refactor/session/windows/drive.py --build $build --out $runs
$pin = (Get-FileHash -Algorithm SHA256 -LiteralPath "$runs/manifest.json").Hash.ToLowerInvariant()
python -B tools/qa_cli/observe_frame.py --build $build --runs $runs --pin $pin --case original --tag 3002 --out $inspection
python -B tests/refactor/session/test_observe_frame.py --build $build --runs $runs --pin $pin --out $verification
```

单独检查构建、采集和查询工具可运行 `python -B tests/refactor/session/windows/test_build.py`、`python -B tests/refactor/session/windows/test_drive.py` 和 `python -B tests/refactor/session/test_observe_frame.py -v`。离线读回成功不授予源文件写权限。

## 证据如何对应

[准备脚本](prepare_circuit.py)先核对原样例、SDK 源文件及[单处覆盖](../../fixtures/circuit-b.json)。只在仓外开发副本的 `UiContext.Update` 中复制实际 `Hit` 的返回值。`Controls` 记录原调用的业务结果，保持原有命中、移动和撤销判定。`NOVA_DEV_WINDOW` 只供本次开发工程启用。

| 记录 | 直接来源 | 验收要点 |
| --- | --- | --- |
| `RF_GAME` | [控件与业务观察](CircuitObservation.cs)和[托管观察适配](../../../../engine/bridges/dev_session/WindowObservation.cs) | 以 `GameFrame.Session.Scope` 的实例、代次和帧号关联原生记录。区分更新前 `layout`、控件命中 `hit`、有效点击 `clicked`、实际动作 `action`、请求号、业务结果和更新后 `layoutAfter` |
| `RF_DRAW` | [开发绘制观察](capture.cpp) | 只复制实际提交路径上的绘制记录。按同帧提交、绘制次序、标签、变换和纹理身份查候选。重叠不等于可见 |
| `RF_PRESENT` 与 `.rgba` | [开发宿主](native_main.cpp)和设备读回 | 核对输入序号、原帧、目标、设备、围栏、内容挂载和提交。图像只支持对应帧的结论 |

`request=0` 表示本输入未派发业务请求。`result=rejected` 表示游戏已处理请求并拒绝。缺失记录无法证明请求未发生。托管布局代次随可命中控件、视口变换或内容槽变化递增。宿主另报挂载和显示目标代次，用于识别切回原版后的旧证据。

[查询工具](../../../../tools/qa_cli/observe_frame.py)将上次呈现的输入界面与本次业务处理后的画面分别放在 `prior` 和 `resulting`。像素值来自设备读回，候选图层的权重由绘制顺序、变换、封存纹理和透明度推算。仅对完全覆盖采样点且颜色与读回一致的绘制标记 `matchesOpaqueReadback`。同一位置的遮挡、标签歧义、未验证颜色和已过期身份都应保留在报告中。

| 场景 | 操作及判据 |
| --- | --- |
| `original`、`moved` | 两次点击右侧按钮，第二次释放时立即读胜负，再撤销。判定值来自独立的 [A](../../fixtures/circuit.json)、[B](../../fixtures/circuit-b.json) |
| `overlay` | 开发按键 Space 开关禁用的遮挡按钮 90。遮挡时命中并消费，业务请求为 0。解除后重新点击应移动一次 |
| `resize` | 视口缩放后按新尺度换算客户区坐标。旧视口下的证据只保留作回看 |
| `swap` | Space 请求另一内容槽。依次核对 P、Q、P 的实际激活版本。回到相同内容时仍须拒绝旧挂载证据 |

后两种 Space 实验由项目在 `NOVA_CIRCUIT_PROBE=overlay` 或 `swap` 时显式启用。它们只存在于实验副本。不要将控制请求当成挂载完成，也不要用重新派发业务补采丢失的画面。
