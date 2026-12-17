# TASK-004-05 · DEVICE-01 至 04 设备验证

## 2026-12-16 独立星点探针

本机复测通过 15/15 项功能检查和 6/6 项离线单测。产物目录 `C:/AA/.temp/NovaEngine/device-probe-retire-1216-A/live2`，Emscripten 3.1.41 + Node/WASM + Chrome SwiftShader。两端 140 步均与独立参考一致，末值 `6605a82a1f1e7256`，累计上传 105,120,000 B，3 轮重置期间 WASM 容量保持 33,554,432 B，销毁泄漏 0。软件渲染耗时超出参考值，保留 `over_reference` 与 `performanceStatus=blocked`。首次运行 Chrome 退出超时，改用独立进程句柄并先保存原始页面结果后在新目录复测。

本专项使用 [Foundation](../../engine/foundation/) 的数组、分配器和哈希常量，输入完全由 [device_bench.cpp](device_bench.cpp) 生成。引擎不再通过设备验证器链接具体游戏。按 [ADR-0021](../../docs/adr/0021-drop-native-windows.md)，无窗口基准在 Node 上运行 WASM，浏览器运行独立 WebGL2 构建。

| 编号 | 实际覆盖 | 判据 |
|---|---|---|
| DEVICE-01 | Node 和 Chrome 分列，记录实际渲染器，移动浏览器和 Android 另验 | 软件渲染必须显式标识，不能替代硬件结果 |
| DEVICE-02 | 1,000 星点，固定种子，140 步。第 10 步起加速，第 35 步起转向，第 70 步恢复正常，步号从 0 开始 | Python 按初始位置和累计位移独立求解，[逐步对照](nova_device_performance.py)数字摘要，缺步、重复步、中间步错误或末值错误均失败 |
| DEVICE-03 | 1K、5K、10K、20K、50K 各 30 次实例绘制和中心像素回读 | 检查档位、耗时样本、中心 RGBA 和 GL 错误 |
| DEVICE-04 | 3 轮，每轮 120 帧 × 5K，重新构造星点并回放 | 每轮指纹、活跃分配数、WASM 内存容量、累计上传量和销毁泄漏均核对 |

在引擎根目录使用 Python 3.11+、Emscripten、CMake、Ninja、Node 和 Chrome。输出目录需在仓库外且为空。

```powershell
$env:NOVA_TOOLCHAIN_ROOT = 'C:/AA/.temp/NovaEngine/TASK-008-03/toolchain'
python -B -m unittest discover -s tests/device -p "test_*.py"
python -B tests/device/verify.py --output "$env:TEMP/nova-device-replay" --swiftshader
```

移除 `--swiftshader` 后按 Chrome 默认渲染器复测。用 `device_report.json` 中的 `web_result.gl.renderer` 核实实际后端。性能参考值保留单次 ≥8 ms、>16.67 ms 比例、>33.33 ms 比例和最近秩分位数，均为同步绘制与回读诊断。原先缺少 10K 档的实验未测实际呈现；旧结果不计入当前验证。独立探针无法证明完整游戏峰值、整局冷启、输入到呈现、温升或 60 fps，`performanceStatus` 保持 `blocked`，功能通过时附加 `--require-performance` 仍退出 2。此探针不测正式项目冷启动。
