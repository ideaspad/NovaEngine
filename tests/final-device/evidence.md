# TASK-006-02 · FINAL-01 至 03 设备复核

## 2026-12-16 独立设备负载

2026-12-16 本机 Emscripten 3.1.41 与 Chrome SwiftShader 软件 WebGL2 功能检查通过 8/8，输出 `C:/AA/.temp/NovaEngine/device-probe-retire-1216-A/final3/final_device_report.json`。Profile A 的 WASM 原始 12,624 B、gzip 5,700 B，Profile B 原始 372,638 B、gzip 135,695 B。600 帧完成，WASM 容量 33,554,432 B，GL 错误和销毁泄漏均为 0。软件绘制耗时 `over_reference`，性能 `blocked`。前两次 Profile B 冷构建超过 240 秒，单独将编译等待时间调整为 600 秒后在新目录重跑，未放宽任何性能阈值。

[验证器](verify.py)与 [DEVICE-01 至 04](../device/evidence.md) 共用独立星点轨迹、WebGL2 绘制代码和失败判据。Profile A 生成 `core_probe_webgl2`，启动后核对 140 步星点重放终值。Profile B 单独构建 `nova_bundle_host_web` 核对产物，不能把 A 的冷启动或指纹归给 B。两个产物分别记录原始体积与 gzip 体积。

FINAL-03 在 Profile A 进行 5 × 120 次 20K 精灵同步绘制与像素回读，保留每次耗时。校验轮次、帧数、GL 错误、活跃分配、WASM 内存容量与销毁泄漏。旧记录曾把每轮最大值标为 P99。当前按最近秩计算，并继续单列最大值与慢样本。

```powershell
$env:NOVA_TOOLCHAIN_ROOT = 'C:/AA/.temp/NovaEngine/TASK-008-03/toolchain'
python -B tests/final-device/verify.py --output "$env:TEMP/nova-final-replay" --swiftshader
```

输出目录须在仓库外且为空。移除 `--swiftshader` 时使用 Chrome 默认后端，以 `final_device_report.json` 的 `final03_endurance.renderer` 为准。软件绘制不采集硬件温度。600 次同步调用没有实际呈现时间戳，WASM 容量持平不等于进程内存稳定。真机冷启动、移动浏览器长稳、温升和实际帧率仍应独立实测。添加 `--require-performance` 保留性能未通过时的非零退出码。
