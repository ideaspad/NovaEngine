# Android Native 开发壳验证记录

按 [ADR-0020](../../docs/adr/0020-core-scope.md)、[ADR-0021](../../docs/adr/0021-drop-native-windows.md) 与 [平台规范](../../docs/platform.md) §2.1，开发壳仅验证移动端核心行为。Android 发行、移动浏览器 WebGL2 和 [Android Vulkan](../vulkan_android/evidence.md) 的验收均独立进行。

## 探针与覆盖范围

[开发壳](../../shells/android/android_shell.cpp) 在 320 × 192 设计视口中绘制背景、24 个径向星点和焦点标记。触控或 WASD 移动焦点，长按加速星点，R 重置探针。它直接调用 Graphics2D，APK 仅附带 20 字节的 `assets/probe.txt`，用于检查 AssetManager 读取结果。无需打包游戏工程或外部纹理。

| 层次 | 验证内容 |
| --- | --- |
| Node / WASM | 在模拟 GLES3 驱动上验证 60 Hz 步进、跨帧欠步、26 个图元、输入与生命周期。两轮各 70 步，每步按独立公式核对坐标、移动步数与星点相位，再以独立进程复跑。输入推迟一帧时，首次差异须位于第一轮第 10 步。 |
| 失败输入 | 资源缺失、非法路径、缓冲区不足、标签损坏、非法生命周期顺序、无效表面、倒退时钟、黑边触控、抢占和恢复后的过期抬起。重复后台通知只取消一次按压，裁剪内存后可重建图元，销毁时检查泄漏与错误释放。 |
| 双 ABI APK | 检查签名、对齐、Manifest、DEX、14 个 JNI 导出、EGL 与 GLES3 绑定、依赖库、公共头和自有符号。把 AArch64 库误放入 armeabi-v7a 的负例必须被拒绝。 |
| 真机 | 冷启动、真实 EGL 与首帧、右侧触控推进、长按后切后台、同进程恢复与首次点击、横竖屏切换与设置复原、内存采样、退出回收及 GL 错误计数。 |

## 复测

使用 Python 3.11+、Emscripten、Node、CMake、Ninja、JDK 17、Android SDK 35 和 NDK 28.2.13676358。在仓库根目录执行，每次指定仓外新目录。下列命令均不访问设备。

```powershell
$env:NOVA_TOOLCHAIN_ROOT = 'C:/AA/.temp/NovaEngine/TASK-008-03/toolchain'
python -B tests/android/verify.py --host-only --output C:/AA/.temp/NovaEngine/android_probe_host
python -B tests/android/verify.py --no-device --output C:/AA/.temp/NovaEngine/android_probe_apk
```

仅在已授权的专用测试设备上省略 `--no-device`。此时[验证器](verify.py)会使用 ADB 卸载并重装 `com.novaengine.android`，注入触控、切换前后台和旋转设置。请核查输出目录 `verification.json` 的设备记录与日志。

## 2026-12-16 验证状态

使用 `python -B tests/android/verify.py --no-device --output C:/AA/.temp/NovaEngine/cleanup-native-probe-1216-full2` 完整复测，退出码为 0。机器记录位于该目录的 `verification.json`，构建和回放日志保存在 `logs/`。

- 主机报告 `ANDROID_HOST PASS checks=911 ticks=140 leaks=0`。两次冷进程的 140 步完全一致，推迟输入后首次差异为第 1 轮第 10 步。
- 开发包 `NovaEngine Android Probe` 共 713,331 字节，SHA-256 为 `0f091865ad1b8d302e36755b541f80ace870f33ba4486129e9f10307a75bc78d`。签名、对齐及资源白名单通过。每次构建采用临时签名密钥，摘要只标识本次产物。
- `arm64-v8a` 和 `armeabi-v7a` 的 ELF 头、JNI、EGL/GLES3 绑定、公共头隔离与自有符号检查均通过，错误架构反例按预期被拒绝。

当前开发壳尚未进行物理设备复测。旧包数据不适用于此版本。主机模拟驱动和 APK 静态检查均无法证明真机画面、性能或生命周期通过。
