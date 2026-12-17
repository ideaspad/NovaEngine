# Input Action System 加固与 C14-01 实施验收记录

日期：2026-12-16 · 切片：TASK-009-08 / C14-01（`engine/input/`、`tests/harden_input/`、`engine/runtime_2d/input_system_2d.{hpp,cpp}`）。遵循 [ADR-0012](../../docs/adr/0012-stl-boundary.md) 与 [ADR-0021](../../docs/adr/0021-drop-native-windows.md)，纯 Emscripten `wasm32` 三档（Release / UBSan / ASan）+ 根工程默认 64 KiB 栈 CTest 验收。

## 复现命令

在 `c:/AA/tools/GameEngine` 根目录执行（`PATH` 剔除 `w64devkit/bin`，独立 `EM_CACHE=C:/AA/.temp/NovaEngine/c14-input/em_cache`，Python 加 `-B`）：

```powershell
$env:PATH = ($env:PATH -split ';' | Where-Object { $_ -notmatch 'w64devkit' }) -join ';'
$env:EM_CACHE = 'C:\AA\.temp\NovaEngine\c14-input\em_cache'
$env:PYTHONDONTWRITEBYTECODE = '1'
python -B tests/harden_input/verify.py --output C:/AA/.temp/NovaEngine/c14-input/harden_input
emcmake cmake -G Ninja -S . -B C:/AA/.temp/NovaEngine/c14-input/root_wasm_input -DCMAKE_BUILD_TYPE=Release -DNOVA_BUILD_INPUT_TESTS=ON -DNOVA_BUILD_FOUNDATION_TESTS=OFF -DNOVA_BUILD_CAMERA_2D_TESTS=OFF
cmake --build C:/AA/.temp/NovaEngine/c14-input/root_wasm_input --target nova_input_tests nova_input_purity_probe --parallel 6
ctest --test-dir C:/AA/.temp/NovaEngine/c14-input/root_wasm_input -R nova_input --output-on-failure -V
```

## Emscripten WASM 三档及根工程 CTest 实测结果

| 目标 | 工具链与编译选项 | 耗时 | 组数 / 检查项 | 泄漏 / 热路径分配 | 指纹 (`overall_hash` / `adapter_hash`) |
| --- | --- | --- | --- | --- | --- |
| `wasm` (Release) | `em++ 3.1.41`, Node `v26.8.1`, `-std=c++20 -O2 -Wall -Wextra -Werror -fno-rtti -fno-exceptions -ffp-contract=off -sSTACK_OVERFLOW_CHECK=2` | 0.92s | 7 组 / 138,440 checks + Adapter 72 checks | `leaks=0`, `hot_allocs=0`, `steady_allocs=0` | `9e2a0b5db045e0ba` / `b74ebc3539bb1dd1` |
| `wasm_ubsan` | 同上 + `-O1 -fsanitize=undefined -fno-sanitize-recover=all` | 0.66s | 7 组 / 138,440 checks + Adapter 72 checks | `leaks=0`, `hot_allocs=0`, `steady_allocs=0` | `9e2a0b5db045e0ba` / `b74ebc3539bb1dd1` |
| `wasm_asan` | 同上 + `-O1 -fsanitize=address -fno-sanitize-recover=all` | 1.33s | 7 组 / 138,440 checks + Adapter 72 checks | `leaks=0`, `hot_allocs=0`, `steady_allocs=0` | `9e2a0b5db045e0ba` / `b74ebc3539bb1dd1` |
| 根工程默认 64 KiB 栈 CTest | `nova_input_tests` + `nova_input_purity_probe`（不传 `-sSTACK_SIZE`） | 0.68s | 2/2 Passed（10 组 / 799 checks + Purity） | `leaks=0` | `calibration=3e99999a`, `fingerprint=b14a8d5e85510038` |

三档标准输出逐字一致（`parity=IDENTICAL`），全部 6 组历史加固指纹与原基线逐位一致，`HeapAllocator` 退出审计满足 `ActiveBytes == 0`、`ActiveCount == 0`、`InvalidDeallocationCount == 0`、`CrossContextDeallocationCount == 0`。

## 覆盖矩阵与分项指纹

| 编号 | 状态 | 确定性指纹 | 覆盖要点与边界条件 |
| --- | --- | --- | --- |
| `HARDEN-CHORD-01` | PASS | `4baf5be20a19a3f0` | 复合 2D/1D SOCD 抵消、4 排列绑定注册顺序不变性、三模式聚合仲裁与等值最小 ID 决胜、栈式组合键优先层与 `padSlot` 隔离。 |
| `HARDEN-DEADZONE-02` | PASS | `f31e963c6f2b06f9` | 畸形 `Calibration` 拒载矩阵、径向 16×29 扫描、轴向死区与 Y 剥离、滞回边界与 20 次带内防抖、`±1e9` 指针 Q24.8 饱和。 |
| `HARDEN-FOCUS-03` | PASS | `44ec3218a5e577e2` | 全设备单次 `OnFocusLost` 清除与时钟基准重置、未发布暂存按下丢弃、改键取消、多设备断连与 `Cancel(code=0)`。 |
| `HARDEN-CTX-04` | PASS | `e8529d1b9cf06376` | `INT32_MIN..INT32_MAX` 优先级与同级 LIFO、16 槽上限与 100 轮复用、64 动作位掩码边界、局部 vs 全局模态捕获取消、逐位/模拟锁存、`ContextToken` RAII。 |
| `HARDEN-MALFORMED-05` | PASS | `3520bc0a3cbe391e` | 畸形入参、16 设备/4 手柄/64 动作/256 绑定/32 捕获上限、逐点 OOM 回滚 0 泄漏、200 步热路径 0 分配（`hot_allocs=0`）。 |
| `HARDEN-PROP-06` | PASS | `e57d51ace70cb496` | 1,200 步确定性混沌压测 + 300 步三模（`Live == RawReplay == LogicalReplay`）锁步一致性。 |
| `HARDEN-C14-07` | PASS | `53639f8249722a76` | `docs/input.md §6` 全部 5 项反例：CE-1 全改控件/绑定/暂停键与 `ActionMap::LoadEmpty` 显式无绑定通用路由；CE-2 拖出移回（禁止按压期移动合并压扁中间采样）、次键释放不终止主键捕获、黑边零捕获、失焦/旋转/切语言/丢设备/同深度换窗/提前丢捕获单次 `Cancel` + 恢复后首击单次命中、多指独立区域与重入守卫；CE-3（REC-05）暂停前/中持键锁存、零步菜单可点、同帧 `Down->Up->Down`、`ComputeBufferTicks` 末步消费/过期/取消、`BeginStep`/`CommitStep`/`RollbackStep` 失败步不改已发布帧且重试不重做 UI 命中与无故障对照逐步一致；CE-4 容量 2 丢 3 条+1 次 Resync、4097 边沿含尾事件零部分提交、时钟回拨 `clockResets`、高低双 32 位微秒跨 `2^32` 单调递增；CE-5 30/60/120 Hz 交错回放一致与首个分歧定位、拒绝重号/串世界/同轮双重注入；成本账目与 200 绑定×256 事件/帧稳态 0 分配（`steady_allocs=0`）。 |
| `harden_input_adapter_tests` | PASS | `b74ebc3539bb1dd1` | `InputSystem2D` 显式映射策略（缺一半/冲突拒整表、`ExplicitRequired`、`ExplicitNoBindings` 通用路由）、高低双 32 位微秒跨 `2^32` 与真实回拨可观测、`PumpAndStep` 错误传播、`SetRouteHooks`、触控/手柄/取消、`BeginStep`/`RollbackStep`/`CommitStep` 与 `Shutdown` 重复初始化 0 泄漏 0 热分配。 |

## 内存与成本账目（200 绑定 / 256 原始事件每帧，WASM32）

- 限额：`16` 设备 / `4` 手柄 / `32` 捕获 / `16` 上下文 / `64` 动作 / `256` 绑定 / `4096` 边沿 / `64` UI 命令 / `4096` 队列容量；
- 字节数：`sizeof(RawEvent) = 120 B`，队列缓冲 `491,520 B`，`sizeof(RouterState) = 484,616 B`（含 `ActionFrame = 100,392 B` × 3：staged/candidate/published），路由总计 `989,740 B`；
- 稳态验证：预热后连续 10 帧 × 256 事件/帧（`high_water=256`, `bindings_visited=892,000`）严格 **`steady_allocs=0`**。

## ADR-0012 零 STL 与依赖隔离核验

- 静态零 STL 扫描覆盖 `engine/input/`、`tests/harden_input/` 与 `engine/runtime_2d/input_system_2d.{hpp,cpp}`：0 违规；
- 4/4 公共头（`input.hpp`, `raw_events.hpp`, `action_map.hpp`, `input_router.hpp`）独立编译通过；
- `llvm-nm -C` 核验 `libnova_input.a` 与 `harden_input_tests.o` 零 STL 容器/字符串符号；
- `.map` 链接图与 WASM 导入表纯净（仅白名单运行库导入，零 RmlUi / UI / RHI / OS 反向依赖）。

## 诚实未覆盖项

- 真实桌面/移动浏览器 DOM 指针事件、软键盘 IME 组合与 Android Native 触控/手柄真机行为，以及 `Runtime2D` 与 `UiWindowStack` / Web 模板的高低 32 位微秒与同步 `RouteHooks` 正式接线，待下游 **C16-01 / C22-03 / C25-01** 及真机批次独立复核，不以无头 WASM 夹具结果外推。
