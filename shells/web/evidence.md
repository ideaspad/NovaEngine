# TASK-004-01 Wave 2 · Web Shell (WEB-01..WEB-03)

2026-12-15，DSH。对应 [M3 工作项](../../specs/004-m3/work.md) 第 23–25 行、[平台规范](../../docs/platform.md)、[ADR-0012](../../docs/adr/0012-stl-boundary.md)。仅写入 `shells/web/` 与统一验证驱动/产物；未修改根 `CMakeLists.txt`、`engine/`、`tools/`、`specs/`、`docs/`、`probes/`、`tests/`或 `shells/headless/`。

## 复现与结果

```powershell
python -B shells/windows_vulkan/verify.py --output C:/AA/.temp/NovaEngine/TASK-004-01/shells-20261215
python scripts/check_docs.py
python -B -m unittest discover -s scripts -p "test_*.py"
```

环境：Emscripten 3.1.41（wasm32，单线程），Google Chrome 158 Headless，WebGL2 实测上下文 `WebGL 2.0 (OpenGL ES 3.0 Chromium)`，ANGLE NVIDIA GeForce RTX 2070 Direct3D11，`MAX_TEXTURE_SIZE=16384`，`MAX_TEXTURE_IMAGE_UNITS=16`。构建参数包含 `-sMODULARIZE=1 -sENVIRONMENT=web -sMIN_WEBGL_VERSION=2 -sMAX_WEBGL_VERSION=2 -sALLOW_MEMORY_GROWTH=1 -sINITIAL_MEMORY=16777216 -sMAXIMUM_MEMORY=268435456 -sABORTING_MALLOC=0`；自有 C++20 编译选项为 `-std=c++20 -O2 -Wall -Wextra -Werror -fno-exceptions -fno-rtti`。

| 编号 | 验收操作与实测 |
| --- | --- |
| WEB-01 | 浏览器壳在 Headless Chrome 158 中用真实 `requestAnimationFrame` 回调调用导出的 `nova_web_shell_tick`，驱动 `WebGL2Device` 清屏并推进固定 60 Hz `Timeline`：30 个真实 rAF 帧（`raf_frames=30`）产生 `sim_tick=32`、`render_calls=30`，默认帧缓冲回读像素 `(31,87,143,255)` 与清屏色一致。确定性泵送 60 帧、同输入日志下两组显示帧分组（1 tick/帧 vs 2 ticks/帧）得到相同权威状态指纹 `ee06796a9a3dc275`（`ticks=60 total=4`）；用记录的 `InputLog` 经 `StepFixedTicks` 权威回放指纹一致（`replay_match=1`）。模拟 `visibilityState` 隐藏→可见并跨越 5,000 ms 墙钟间隔：隐藏期间不推进，恢复首帧 `resume_advance=0`、`resume_delta=0`、`dropped_delta=0`，下一正常帧推进 1 tick（`visibility_gap_match=1`），无突进。 |
| WEB-02 | `web_bridge.js` 的 `LinearMemoryView` 以及 C++ 票据桥在每次提交前重新获取当前 `HEAPU8`。`ALLOW_MEMORY_GROWTH` 扩容实测 `old_len=16777216`，旧视图 `detached_len=0`（写旧视图抛异常 `stale_write_rejected=1`），刷新后 `new_len=43974656`，按新视图写入并提交 256 B 摘要一致（`bytes_ok=1`）。C++→JS→WASM 重入回调中再触发扩容 `43974656 → 77529088`，旧视图卸载、JS 用新视图写入 512 B 后由外层 C++ 提交摘要一致。会话 A→B 后 A 的过期异步句柄提交返回 `-27 (StaleLease)` 且不触碰 B 的结果（333 B 与摘要完整），过期句柄重复释放均安全返回 0，暂存缓冲区释放总次数恰为 4（无重复释放/双重提交）；另一会话更新不破坏新会话载荷。 |
| WEB-03 | 画布动态 DPR/尺寸通过 `camera::ScreenAdapter` 提交（rev 2→3→4）。逻辑/物理尺寸：DPR=1 时 canvas 800×600，DPR=2 时 canvas 1600×1200，同一 CSS 逻辑点 `(300,200)` 映射到相同设计坐标 `(480,320)`（`match=1`）；真实 DOM `PointerEvent` 经画布监听器进入映射。按下期间旋转到 600×800（DPR=2）触发 `midpress_cancel`，活动按压清零（`active_before=9 → active_after=0`，`capture_cleared=1`）；携带旧修订号 rev 3 的 move/up 均返回 `-27`（`stale_rejects_delta=2`），不产生点击；新修订号 rev 4 下新按压/抬起正常并映射为 `(640,853.333)`，点击计数 3。显式 `cancel_capture` 同样清空捕获并拒绝后续抬起（`capture_cleared_delta=1`、`clicks_after_cancel=3`）。 |

## 产物与边界

- 实现：`web_shell.hpp`（纯 Foundation 公共头，无 Emscripten/GL/STL 泄漏）、`web_shell.cpp`（`WebGL2Device`、固定步 `Timeline`、可见性/墙钟夹紧、线性内存桥、`ScreenAdapter` 指针映射与修订失效）、`web_bridge.js`、`harness.html`、`CMakeLists.txt`。平台/GL/Emscripten 头文件仅位于 `.cpp`。`scripts/check_docs.py` 通过 ADR-0012 扫描。
- 日志与产物：`C:/AA/.temp/NovaEngine/TASK-004-01/shells-20261215/web_result.json`、`web_logs.txt`、`logs/web_*`、`logs/chrome_*`、`serve/`、`verification_summary.json`。
- 限制：Headless Chrome 中使用固定测试时间戳验证确定性泵与隐藏恢复；真实 rAF 测试接受浏览器实际帧间隔（实测 30 帧推进 32 tick）。`devicePixelRatio=2` 通过画布 backing store 与 `SurfaceMetrics.rawDpr` 传入同一映射路径验证，未覆盖真实移动端浏览器布局缩放。WebGL2 上下文丢失恢复未在本壳重复测试（已在 M2 GL-11 专项证据覆盖）。
