# TASK-004-04 · 同实例换包专项

2026-12-16。用 [verify.py](verify.py) 在仓外生成规则包，验证 [BundleHost](bundle_host.cpp) 与 [BundlePackage](bundle_package.cpp) 的装载、拒载和回滚。工作树未提供 Git 元数据。输入摘要见运行目录下的 `sources_before.json`，核验完成后更新本页。

## 两个测试输入

包 A 和包 B 共享 [SceneWorld、InputRouter 与固定步驱动](game_sim.cpp)，使用不同包标识、清单和胜负条件。规则均由封存测试壳之后产生的 NSC1 数据提供。无需示例工程及美术资源。

- A 为 `axis_quota`。八次移动内，向右净位移达六步算成功。最后一次移动达到目标仍成功。左右抵消八次则失败。等待不扣移动预算。超出预算的目标与混入 B 的字段应拒载。
- B 为 `zone_capture`。八步捕获三个区域，累计 30 分，达标即成功。首步向左后等待，40 步时超时失败。

## 验收与反例

| 任务 | 检查 |
| --- | --- |
| CROSS-01 | 先记录壳的 SHA-256，再生成规则包。缺少依赖、哈希不符及目录穿越分别拒绝，原激活状态不变 |
| CROSS-02 | 两个规则包分别执行成功和失败路径，核对步数、位置、分数及结束原因 |
| CROSS-03 | 在同一实例执行 A → B → A。A 迟到的上传须被拒绝且 B 的绑定和指纹完整。回到 A 后重放至第 4 步，得分 2、X 坐标 36，指纹相同。逐个拒绝三种坏包和规则绑定损坏的候选，随后仍可向左移动至 X 坐标 28，得分回到 1 |
| CROSS-04 | 浏览器单页换包，核对 WebGL2 清屏像素、四次提交共 128 字节、规范化状态轨迹、退出时泄漏及冻结壳摘要 |
| CROSS-05 | 按 [ADR-0020](../../docs/adr/0020-core-scope.md) 退场 |

## 复测

从引擎根目录的 PowerShell 执行。使用新的仓外输出目录，避免覆盖旧证据。

```powershell
$env:NOVA_TOOLCHAIN_ROOT = 'C:/AA/.temp/NovaEngine/TASK-008-03/toolchain'
$env:EMCC_CORES = '2'
$env:PYTHONUTF8 = '1'
$out = 'C:/AA/.temp/NovaEngine/bundle-quota-1216-' + (Get-Date -Format 'HHmmssfff')
python -B -u tests/bundle/verify.py --output "$out" --skip-repo-checks --software-webgl
```

首次运行 `C:/AA/.temp/NovaEngine/bundle-quota-1216-162132011/` 在 240 秒的 WASM 编译等待上限退出。将编译进程等待上限单独设为 900 秒，保留全部回放与失败断言。复测目录 `C:/AA/.temp/NovaEngine/bundle-quota-1216-163059341/`，用 MinGW GCC 15.1.0、Emscripten 3.1.41 与 Chrome 158.0.8127.108 Headless 的 WebGL2 SwiftShader，退出码 0。驱动 60/60 检查通过。两端共享 58/58 检查通过，三次切换成功、七次拒载后泄漏为 0，A 重放指纹 `a513fc7729a765e7`。页面加载一次、登记 24 份文件，回读像素 `[51,102,153,255]`，规范化轨迹逐字节一致。8 份自有 C++ 源码及头文件的 STL 扫描未见违规。编译参数、冻结摘要、执行输出与浏览器结果分别见 `verification_summary.json`、`shell_manifest.json`、`outputs/` 与 `web_result.json`。

本次仅验换包专项。桌面本机执行器是迁移期间的历史对照，按 [ADR-0021](../../docs/adr/0021-drop-native-windows.md) 不作为发布目标。SwiftShader 只用于浏览器功能核对。此处未验真实硬件性能、移动设备、daScript 游戏逻辑或正式游戏导出。仓库级文档与脚本检查由集成批次单独记录。

