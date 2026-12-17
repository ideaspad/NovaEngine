# PAL Clock / Input / FileTicket / Lifecycle 加固与性质回归验证证据（`tests/harden_pal/`）

2026-12-16（`TASK-009-08 / C05-01` 更新） · 对应 [平台抽象层规范](../../docs/platform.md)、[C++ 编码规范](../../docs/engineering/CPP_STYLE.md)、[ADR-0012](../../docs/adr/0012-stl-boundary.md) 与 [ADR-0021](../../docs/adr/0021-drop-native-windows.md)。本轮严格限定在 `engine/platform/core/` 与 `tests/harden_pal/` 范围内完成生命周期原因合并（`LifecycleCoordinator` / `SuspendReason`）、8 槽四态异步读状态机（`AsyncReadQueue`）、能力对齐校验（`PlatformHostServices::ValidateCapability` / `MeasureGlyph`）及停机重启路径加固；全部构建产物、日志与汇总位于仓外 `C:/AA/.temp/NovaEngine/c05-pal/harden_pal/`。

## 1. 复现命令与工具链环境

在 `c:/AA/tools/GameEngine` 下（`PATH` 剥离 `w64devkit/bin`，独立 `EM_CACHE`）执行：

```powershell
python -B tests/harden_pal/verify.py --output C:/AA/.temp/NovaEngine/c05-pal/harden_pal
```

| 工具 | 实测版本 |
| --- | --- |
| Emscripten C++ | `emcc 3.1.41 (71634e036d20209a5d81c2b2171e145b44de1e12)` |
| CMake / Ninja | `cmake version 3.27.0-rc4` / `Ninja 1.13.1` |
| Node / Python | `Node v26.8.1` / `Python 3.11.0` |

## 2. Sanitizer 探测器自检（ASan / UBSan）

`verify.py` 先独立编译并运行 [sanitizer_probe.cpp](sanitizer_probe.cpp)（含已知缺陷样本与 `-DNOVA_CHECK_CLEAN` 干净对照），实测结果如下：

| 目标工具链 | 检测器 | 状态 | 缺陷样本退出码 | 对照样本退出码 | 实测诊断原文 |
| --- | --- | --- | ---: | ---: | --- |
| Emscripten wasm32 (`em++ 3.1.41` + Node) | UBSan (`-fsanitize=undefined`) | **LIVE** | `1` | `0` | `sanitizer_probe.cpp:16:39: runtime error: signed integer overflow: 2147483647 + 1 cannot be represented in type 'int'` |
| Emscripten wasm32 (`em++ 3.1.41` + Node) | ASan (`-fsanitize=address`) | **LIVE** | `1` | `0` | `==42==ERROR: AddressSanitizer: heap-buffer-overflow on address 0x138007b4 ...` |

## 3. 三档 Emscripten WASM 实跑与逐位指纹一致性

使用确定性种子 `0x202612159A100006`、状态机模糊步数 `iters=2000`，三套构建配置（均使用 Emscripten 默认 64 KiB 栈限）全量运行 `pal_harden_runner`（对 `nova_foundation`、`nova_platform_core`、`nova_jobs`、`nova_kernel` 与 `pal_harden_runner` 施加相同编译与 sanitizer 选项）：

| 构建配置 | 总检查数 | 失败数 | Foundation 分配 / 释放 | 活跃字节 / 非法释放 / 跨域释放 | `overall_hash` | 耗时 |
| --- | ---: | ---: | ---: | --- | --- | ---: |
| `wasm` (Emscripten wasm32 `-O2`) | 7,992 | **0** | `209 / 209` | `0 B / 0 / 0` | `05b16e61e0db2875` | 0.48 s |
| `wasm_undefined` (wasm32 UBSan) | 7,992 | **0** | `209 / 209` | `0 B / 0 / 0` | `05b16e61e0db2875` | 0.42 s |
| `wasm_address` (wasm32 ASan) | 7,992 | **0** | `209 / 209` | `0 B / 0 / 0` | `05b16e61e0db2875` | 0.98 s |

分项 FNV-1a64 指纹（三档逐位一致）：

| 套件 | 检查数 | 失败数 | 关键统计 | 指纹 |
| --- | ---: | ---: | --- | --- |
| `SUITE_CLOCK` | 174 | 0 | `samples=46` | `be263f2180826af0` |
| `SUITE_LIFECYCLE` | 408 | 0 | `transitions=28` | `fa148e301cb4dcb2` |
| `SUITE_INPUT` | 267 | 0 | `releases=51` | `0efdcc04f2d4df7e` |
| `SUITE_VFS` | 120 | 0 | `malformed_rejected=49`, `oom_recovered=4` | `966beaf1b84fc893` |
| `SUITE_TICKET` | 136 | 0 | `delivered=19`, `canceled=6`, `discarded=7`, `reentrant=5` | `48c87efffc3ca9d1` |
| `SUITE_FUZZ` | 6,733 | 0 | `iters=2000`, `pause_toggles=202`, `clock_guards=182`, `tickets=229` | `e4fb03823ac6e7c3` |
| `SUITE_REASON_MERGE` | 52 | 0 | `reason_events=23`, `recovery_cycles=1` | `4cce0b926ba77c88` |
| `SUITE_ASYNC_SLOTS` | 102 | 0 | `delivered=14`, `retired_drops=4`, `duplicate_drops=7`, `restarts=2` | `3829bceca243b696` |

## 4. 加固覆盖矩阵

1. **单调时钟守卫与 `FrameClock` 纪元重置（`SUITE_CLOCK`）**：
   - 启动前与运行中注入 `NaN` / `-NaN` / `+Inf` / `-Inf`：始终返回 `0.0`，启动前不污染锚定状态，运行中保留高水位 `m_last`。
   - 负初值锚定、`-0.0/+0.0` 归一、倒退跳变与低于高水位的部分回升：全部返回 `0.0`，越过高水位后输出精确增量。
   - 挂起/恢复纪元重置、快速暂停恢复切换及 `EngineApp::Tick` 截断联测。
2. **宿主服务门禁、能力对齐与重复 Suspend/Resume 幂等性（`SUITE_LIFECYCLE`）**：
   - `static_assert` 锁定 `PlatformHostServices` 8 指针布局；穷举 5 项必填服务 `2^5 = 32` 子集与 3 项可选服务 `2^3 = 8` 子集。
   - 核对 `RequestImage()`、`ValidateCapability()` 与 `MeasureGlyph()`：明确区分 `Unsupported`（`UnsupportedPlatform`）、`Unavailable`（`SurfaceLost` / `InvalidState`）与 `Available`；声明 `Available` 但指针为空（如 `rasterizer == nullptr` 或 `vfs == nullptr`）严格报 `MissingDependency`，严禁假成功。
   - 重复 `NotifyPause(false/true)` 严格幂等。
3. **PAL 输入按键释放守卫与字形边界（`SUITE_INPUT`）**：
   - 50 轮 64 键位图“按住组合键 → 挂起 → 重复挂起 → 恢复 → 重复恢复”压测与 `IGlyphRasterizer` 非法码点拒绝。
4. **PAL 路径归一化、畸形输入、OOM 故障注入与 VFS 容量隔离（`SUITE_VFS`）**：
   - 49 组畸形路径（含非法 UTF-8、嵌入 NUL、绝对路径/盘符、反斜线、冒号、`<0x20` 及 `0x7F` 控制字符、空段/双斜线/尾斜线、`..` 穿越、尾 `.`）按精确 `ErrorCode` 拒绝且 0 泄漏；`TrackedAllocator` 注入 4 次 OOM 全部恢复；8 槽容量满载与 `res://` 只读拒写验证。
5. **PAL `FileTicket` 取消、所有者过滤与回调重入护栏（`SUITE_TICKET`）**：
   - `HeadlessHost` 回调 1:1 构造/析构平衡、伪造票据拒取消、满 8 槽复用单调序号、跨 `session/world/version` 丢弃及 5 类回调重入护栏。
6. **确定性属性状态机模糊测试与参考 Oracle 对拍（`SUITE_FUZZ`）**：
   - 2,000 步确定性状态机交错驱动挂起/恢复、时钟守卫、`EngineApp::Tick`、异步读提交/取消/所有者轮换/`Pump` 与 VFS 覆写。
7. **生命周期原因合并、手动暂停独立性与设备/表面恢复（`SUITE_REASON_MERGE`）**：
   - `LifecycleCoordinator` 分别记录 `Blur`、`Hidden`、`PageSuspend`、`HostSuspend`、`DeviceLost`、`SurfaceLost` 与独立 `ManualPaused`；无效/多位掩码静默忽略。
   - 首次受阻关闭输入/推进并仅触发 1 次 `ReleaseKeys()` 与 1 次 `Revision()` 递增；重叠 `Blur | Hidden | PageSuspend | HostSuspend` 及重复通知不重复取消或递增代次；单独 `focus` 不能提前恢复；末项清除后仅恢复 1 次且首帧 `dt=0`；已运行态重复恢复不重置 `FrameClock`。
   - `ManualPaused` 与宿主原因完全独立：宿主失焦/隐藏恢复后不解除玩家手动暂停，仅显式 `SetManualPaused(false)` 恢复。
   - `DeviceLost` 两阶段恢复：`BeginDeviceRecovery` 保持 `DeviceLost` 与输入封闭；失败支持同代重试；重建中再次丢失（`deviceRecoveryAborted`）递增 `deviceGeneration` 拒绝旧候选；未验证重绘拒绝完成；与 `Blur` 交叠时仅清除 `DeviceLost`，直至 `Blur` 消除才单次恢复；另覆盖 `SurfaceLost` 与 `OnSurfaceChanged`。
8. **8 槽四态异步读状态机、退休槽保护、序号耗尽、换世界迟到与停机重启（`SUITE_ASYNC_SLOTS`）**：
   - `AsyncReadQueue` 8 槽严格流转 `Free -> InFlight -> Ready -> Retired`；第 9 次请求与超字节预算均返 `OutOfCapacity` 且同步销毁回调、0 调用；生产者载荷超过声明字节转换为 `OutOfCapacity` 交付不超支。
   - `UINT64_MAX` 序号耗尽后即使 8 槽全空仍返 `OutOfCapacity` 拒绝复用。
   - `Cancel` 首次命中 `InFlight` 立即撤销回调并转入 `Retired`，保留槽位与字节占用直至生产者归还（期间拒绝复用、重复 `Cancel` 返 `false`、伪造单字段票据被丢弃）；迟到完成仅释放各自载荷并回收槽位，复用后重复旧完成绝不触碰新槽。
   - `Pump` 先摘除并释放槽位再交付一次，支持每帧字节预算与回调内重入安全（新请求留待下一轮）。
   - 换世界（`SetOwner(..., retireExisting=true)`）立即撤销旧回调并将旧在途转入 `Retired`，新世界无法覆盖退休槽，旧世界迟到/重复载荷绝不写入新实例。
   - `BeginShutdown` 幂等关入口、撤销全部回调、释放 `Ready` 并保留 `InFlight` 为 `Retired`，未排空前 `Restart` 报 `InvalidState`；全部生产者归还排空后 `Restart` 保留单调序号，重启后同路径 `res://fixture` 正常可读（同步覆盖 `HeadlessHost::BeginShutdown/Restart`）。

## 5. 零 STL、头独立编译与依赖隔离核验

- 独立头文件编译：`engine/platform/core/host.hpp` 在 Emscripten wasm32 上通过 `-std=c++20 -O2 -Wall -Wextra -Werror -fno-rtti -fno-exceptions` 独立编译。
- 源码与符号核验：`verify.py` 静态扫描 `engine/platform/core/` 与 `tests/harden_pal/` 全部源码 0 STL 违规；`compile_commands.json` 核验自有编译单元均带 `-std=c++20 -Wall -Wextra -Werror -fno-rtti -fno-exceptions`；`nm -C` 确认 `libnova_platform_core.a` 与 `pal_harden_runner` 对象文件零 STL 容器/字符串/函数包装符号。
- 链接图与导入核验：三套 `.map` 链接图无窗口/GPU/音频/UI/脚本/物理/输入/场景库；WASM Release 仅导入允许的最小运行库导入项。

## 6. 边界与缺口说明

- **ADR-0021 目标范围**：按 ADR-0021 仅构建并验证 Emscripten wasm32（Release / UBSan / ASan 三档），不恢复 Native Windows / MinGW 目标。
- **宿主边界**：本套件验证跨端 PAL 核心（`engine/platform/core/`）契约与 `EngineApp` 集成；真实浏览器（桌面与移动 WebGL2）事件交错、WASM/JS 桥接回写与 Android 真机 `Choreographer`/`AAssetManager` 行为留待 C14-01、C22-03、C25-01 与真机批次独立验证，不以此单测外推产品放行。
