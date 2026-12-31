# 新 LIB 第三轮集成与实测

2026-12-30，lead-R03。基线 22c2d92 叠加进入本轮前已有的 565 份工作区差异。按 [集成与迁移约定](../specs/010-library/contracts/integration-r03.md) 并行审查，32 名协作者按模块交接。详见 [逐链路审查](library-capabilities-r03.md) 和 [Circuit 游戏与构建](../samples/library/Circuit/README.md)。

## 修复与复验

| 入口 | 最小反例和处理 | 本轮证据 |
| --- | --- | --- |
| 资源构建到四端宿主 | 只交启动包曾被迫制作第二套图片和预览。现可省略备用版本和按需文件，显式给出时继续验内容、摘要、范围和目录图。补上丢失数组、额外切片和未声明包的拒绝路径。 | 单张自有 PNG 独立工程、单包 Circuit、双版本 Starfall。CPU 宿主提交 5 次，缺失版本切换拒绝 3 次且实体未换。 |
| Runtime、Resources、World | 同 Runtime 两个 Store 的同序号借用可能误释放。改为共享发号。首轮 World 提交失败回收实体。保持世界坐标换父的 8 像素漂移和旧帧凭据同时复用均加回归。 | [资源回归](../tests/library/resources/startup_only/run.py)、[World 压测](../tests/library/world/test_world_stress_contracts.cpp)、[帧凭据](../specs/010-library/contracts/world-frame-r03.md)。 |
| C# 到宿主 | 修复启动期间重入 Stop、跨实例回调和异常报告路径。恢复焦点不继承整段挂起时间。增加方向、WASD 和操作键映射。 | Windows 原生桥和 CoreCLR 回归。12 种键的 24 条按下释放边沿与失焦取消分开验证。 |
| 视口、UI、VFX、渲染 | 同帧多次点击保序，视口变化撤销旧捕获。Spatial 随 SDK 安装。提取 Starport 的发射逻辑，修复 Circuit 已亮电池重复爆发。管线恢复失败保留重绘请求。 | [帧回归](../tests/library/circuit/frames/Frames.cs) 检验对象号、坐标、按钮、槽位和粒子。Starport 的本轮修改仅作组件级回归，未重新在手机通关。 |

## 独立工程

Circuit 由三个 C# 游戏文件、16 张纹理及随 SDK 提供的桥组成。Windows 两次冷建的 84 个 SDK 文件相同，SDK 摘要为 `daa6f4aeff8113f0d094ed2e38468695a8eed682d6289dd5a2e12026416d0982`。安装包不含 NovaHalo。Circuit 和 Starfall 共用工具包。前者只有 p 的 startup，后者保留双版本。关闭 Halo 后仍须使用同版源码、语言安装物及模板。

- Windows x64、Python 3.15.3、CMake 4.5.2、Ninja、MSVC 19.52、Windows SDK 10.0.26100.0、.NET SDK 10.0.405。游戏回归另用 MSVC 14.44 工具集。
- [游戏回归入口](../ci/library/verify_game.py) 完整记录 17 项。最终六种视口累计 5,938 帧，精灵峰值 108/128，粒子 15/16，UI 32/40。独立广度优先搜索得到 3、14、22 步，另测随机移动与逆序撤销。能力审查中的 5,218 帧为增加用例前的单次记录，两次不累加。
- Chrome 159.0.8154.112，RTX 3060 Ti，ANGLE D3D11。指针和键盘分别通关并重玩，含阻挡、推箱、撤销、重置、WebGL 上下文丢失与恢复。两份报告均无脚本错误。
- Redmi K20 Pro Premium，Android API 30，GLES3，4,074 帧，47 次点击产生 94 条边沿并收到 94 份回执。13 张截图检查，重置和重玩回到初始画面。
- 22041216C，API 34，Vulkan 1.1，10,873 帧。49 次 ADB 请求中第 1、26 次没有对应的游戏输入，原坐标重试后完成三关。实际接收 47 次，94 条边沿均有回执。11 个检查点的 212,809 个精灵采样点匹配。不能据此断定丢失位置或真实触摸成功率。
- 两个 Android 包均为开发签名，CoreCLR 仍有 XA1040 实验性提示。测试结束均正常释放，sourceReferences 为零。未验证移动浏览器、iOS 真机、商店签名或帧成本达标。

## 桌面边界与交付结论

Windows 两个 x64 包均已构建、校验和解压复核。Circuit 在 D3D12 实机进入棋盘，键盘运行 c8 的第 0 至 23 个检查点通过，包含撤销、重置、第一关和第二关完成画面。进入第三关时日志记录失焦并挂起。已把测试改为每个检查点一次截取客户端画面，保留所有采样、遮挡、前台和窗口尺寸检查。最终脚本仍遇到失焦，鼠标和键盘均未获得完整通过记录。Starfall 也未完成本轮桌面整局。按用户选择停止前台重试。设备结果不替代这些检查。

复验示例（在仓外准备干净的输出目录，Windows 先加载 x64 MSVC 工具环境，包路径指含 receipt.json 的解压目录）。Web 运行需要 Chrome、Playwright Core 及 pngjs 的本地路径。

```powershell
python scripts/check_docs.py
python -B -m unittest discover -s scripts -p "test_*.py"
python -B scripts/library/check_lib_readiness.py --gate-mode release --json
python -B ci/library/verify_game.py --suite circuit --dotnet $dotnet --out "$run/cpu"
python -B tests/library/circuit/windows.py $winPackage $winPin "$run/circuit.log" --keyboard
node tests/library/circuit/web.cjs $webPackage $webPin $chrome $playwright $pngjs "$run/web"
```

文档首轮缺失链接已补，重跑 230 项通过。工程检查 14/14 通过。发行模式返回 2，仍有 LBPORT-03、LBSHIP-02/04/05 等硬件验收项，旧入口退役、退役后复测及多端发行清单均未闭合。未把 sdkCalls 等缺失的计量视作零成本。

下一轮优先让托管对象生命周期独立于当帧是否绘制，并提供组件、Prefab 和快照的可测入口。随后验证连续指针、多点输入、动态文字、分批和裁剪。固定演示数据已从本次独立工程构建路径移除，历史样本、测试夹具和旧调用方尚在。
