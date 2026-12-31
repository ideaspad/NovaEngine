# RFSDK-03 · 可选场景框架的三种消费者

按 [TEST-011-06](../../../../specs/011-refactor/spec.md) 延续[托管生命期测试](../README.md)。用安装并搬迁后的 SDK 构建一个 [RFCORE-03 Direct 宿主](../../native/compare/run.py)，分别加载三个 `Managed.dll`。三者使用同一份语言程序集、输入、资源和绘制服务。

| 程序 | 托管依赖 | 每帧提交 N 个精灵 |
| --- | --- | --- |
| batch | Nova.Language | 直接从 Game2D 提交 N 个 |
| components | Nova.Language、Nova.Scene | 从 N 个组件的世界矩阵提交 |
| mixed | Nova.Language、Nova.Scene | 组件提交第一个，其余 N−1 个直接提交 |

[构建脚本](build.py)在编译场景 DLL 前先生成纯批次程序。缺基础库、缺场景库和应用直接访问两个程序集的内部成员都必须编译失败，恢复依赖后再编译正常程序。使用框架时，[组件样例](Actors.cs)另创建两个 SceneGame2D，交错更新、暂停、停止，通过相互独立的计数和销毁回调检查隔离性。

## 分两步复测

在 Windows x64 项目根执行。使用 Python 3.11+、.NET SDK 10、VS 2022 v143、Windows SDK、CMake 和 Ninja。将对应的 dotnet 放到 PATH 首位，选择仓外新目录。若未自动定位 x64 的 dxc.exe，在构建命令上加 `--dxc` 并指定其路径。

```powershell
$env:PATH="$env:LOCALAPPDATA/NovaEngine/dotnet-10.0.405;$env:PATH"
$out="C:/NovaSceneExample/consumer"
python -B tests/refactor/scene/consumer/run.py --out $out --vs-root D:/UnityBuildTools2022 --build-only
```

第一步记录 `build.json` 及其 SHA-256，尚未运行游戏。按协作规程登记 Windows-CoreCLR、Windows-D3D12 和实际设备的两项标识。确认摘要与构建输出一致后执行第二步，结束即归还设备。

```powershell
$sha=(Get-FileHash -LiteralPath "$out/build.json" -Algorithm SHA256).Hash
python -B tests/refactor/scene/consumer/run.py --out $out --replay $sha
```

每个构建目录只执行一次实测。输入变更、旧读回文件或已存在的 `replay` 目录会阻止复用。保留失败现场，在新路径重新构建。若从开始就已持有设备，可省略 `--build-only` 一次执行。

## 判定依据

- [宿主](host.py)沿用原有着色器对照测试，随后隔离 Graphics、World 和依赖 World 的资源库。验证最终使用的六个安装库、编译依赖、链接映射与导入符号。游戏通过同一个 Direct 可执行文件提交，禁止原生 World 参与。
- [游戏](Game.cs)沿用比较用例的逻辑宽度传入 3 或 128 个精灵，实际渲染尺寸始终为 64 × 48。状态 2 模拟完成后跳过提交，下一帧重新提交该状态，托管逻辑无额外更新。每个进程应有 140 次更新、140 次接受提交和一次恢复。
- [读回校验](pixels.py)检查每个进程的 120 条样本，核对每次更新的一次输入和一次输出、零原生实体、命令数及复制量。用独立计算的 RGBA8 逐字节检查状态 1、2、3、140 的四张图像。相同输入下三路结果必须一致。
- 查阅 `variants-build.json` 的依赖与负测、`replay/` 的命令和完整日志、`summary.json` 的六组收据和图像摘要。此处验证 Windows 实机的程序集边界和显示结果，不提供其他平台或性能预算结论。
