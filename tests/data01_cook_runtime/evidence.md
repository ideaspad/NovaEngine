# DATA-01 · Web 资产烘焙与运行时恢复

2026-12-16。覆盖 [DATA-01](../../specs/009-industrial/work.md)、[REC-07 和 REC-08](../../docs/architecture/FAILURE_RECOVERY.md)。按 [ADR-0021](../../docs/adr/0021-drop-native-windows.md)，[验证器](verify.py)使用当前烘焙器接受的 `web_webgl2` 档和 Emscripten wasm32。首次复跑时旧 Windows 烘焙档被拒绝，退出码 2，已移出验证器。此处的运行时是 Node 与 NullDevice，GPU 围栏验证限于资源生命周期语义。

## 输入与断言

- [共享 MIT 纹理](../fixtures/pixijs/UPSTREAM.json)中的 `bunny.png` 与 `bunny_saturated.png` 作为 26 × 37 的 A、B 版本，直通 RGBA8 精确相差 748 像素。`circle.png` 作为不变徽章。截断版从 B 移除末尾 12 字节 IEND，保留真实拒载反例。
- GUID 7 由[烘焙工具夹具](../../tools/asset_baker/fixtures/demo.py)在仓外生成 `background.png`，宽高 108 × 135，像素为 (90, 60, 30, 128)。[运行时检查](test_data01_cook_runtime.cpp)同时断言首尾直通颜色及 NRG1 长度 58,328 B，保持大纹理的预算、租约、回收和失败注入边界。独立分支不再需要任何游戏工程资源。
- 冷烘焙构建全部 9 项，热烘焙全部命中。切换单张纹理后重建 GUID 1、3、4、5、6、8，命中 2、7、9，与独立干净重建的清单及产物树逐字节一致。破坏缓存后重建 GUID 1 和 2，提交前中断保留 B。
- [分配门控](allocation_gate.hpp)覆盖纹理载荷、上传期、硬预算和逐点失败。失败必须保留可读取的旧包及有效世界，解除后重试成功。消毒器另用[探针](sanitizer_probe.cpp)校验 ASan、UBSan、LSan 能否捕获故障。

## 复现与实测

从引擎根目录执行，指定仓外构建目录。完整运行会自动执行仓库级检查，在多任务集成期间可用 `--skip-repo-checks` 将其交由集成方执行。

```powershell
$env:NOVA_TOOLCHAIN_ROOT = "C:/AA/.temp/NovaEngine/TASK-008-03/toolchain"
python -B tests/data01_cook_runtime/verify.py --output C:/AA/.temp/NovaEngine/retire-cooker-1216/web --skip-repo-checks
```

此次使用 Python 3.11、Emscripten 3.1.41、Node.js 26.8.1。WASM Release、ASan 与 LSan 联合检测、UBSan 三档各通过 758 条断言，均为 0 失败、0 泄漏。三档输出逐字节一致，摘要为 `8c8ee58fbc60d5d9`，规范化输出的 SHA-256 为 `d77705a9aa46bcabc08b332b1af7cbb1fc0d4749e9363c3311d403679b218406`。三种消毒器的故障探针均触发了预期诊断。

缓存拒载、纹理差分及预提交中断均符合预期。旧包保留 70,504 B，释放重复租约后不变，依次释放主纹理、背景、图集与快照后为 66,424、7,872、264、0 B。预算失败扫描 71 个分配点，74 条失败记录，峰值 869,064 B。上述数值不证明浏览器 GPU 呈现或移动设备表现。

