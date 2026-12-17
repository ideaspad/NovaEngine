# M1 多世界场景与 50K 实体高频结构变更压力验证（`tests/scene_stress`）

> 以下原始测试固定按默认 256 槽分片，50K 存活规模横跨多个世界。现行单世界容量可在创建时指定，新增 [257 与 1024 槽原生回归](../../engine/scene/evidence.md)。旧结果不能作为扩容后的吞吐或同一世界 50K 证明。

本轮将 CYCLE-02 限定为二维森林延迟成环和 JSON 恢复深环，保留两个场景的全部断言。下列运行数字为调整前记录，本轮仅静态复核，尚未按新范围重新构建。

2026-12-15 · 工作目录 `C:\AA\tools\GameEngine` · Git 根 `C:\AA\tools` · HEAD `339b0396f23a4b65b6634369a35c7524168d9f9b`。写入范围严格限定在新建目录 `tests/scene_stress/`（5 个文件：`CMakeLists.txt`、`stress_support.hpp`、`scene_stress.cpp`、`verify.py`、`evidence.md`），零改动 `engine/scene/`、基础层及内核层。

## 复现命令

在 `C:\AA\tools\GameEngine` 下用 PowerShell 执行；所有构建产物、日志与摘要写入仓外目录 `C:\AA\.temp\NovaEngine\scene_stress\run3`：

```powershell
$env:PATH = "F:\w64devkit\bin;$env:PATH"
$env:PYTHONDONTWRITEBYTECODE = "1"
python -B tests/scene_stress/verify.py --output C:/AA/.temp/NovaEngine/scene_stress/run3
python -B scripts/check_docs.py
python -B -m unittest discover -s scripts -p "test_*.py"
```

工具链实测版本：
- Python `3.11.0 (AMD64)`
- MinGW `g++ (GCC) 15.1.0`
- Emscripten `em++ 3.1.41 (71634e036d20209a5d81c2b2171e145b44de1e12)`
- CMake `3.27.0-rc4`，Ninja `1.13.1`，Node `v26.8.1`

有效编译/链接选项：
- Release（`native_x64` / `wasm32_release`）：`-std=c++20 -O2 -Wall -Wextra -Werror -fno-exceptions -fno-rtti -ffp-contract=off`；MinGW 使用 `-nodefaultlibs -Wl,--no-insert-timestamp`；Wasm 使用 `-sENVIRONMENT=node -sWASM_ASYNC_COMPILATION=0 -sEXIT_RUNTIME=1 -sALLOW_MEMORY_GROWTH=1 -sINITIAL_MEMORY=134217728 -sSTACK_SIZE=2097152 -sSTACK_OVERFLOW_CHECK=2`。
- Sanitizer（`wasm32_asan` / `wasm32_ubsan`）：`-std=c++20 -O1 -g -Wall -Wextra -Werror -fno-exceptions -fno-rtti -ffp-contract=off -fsanitize={address|undefined} -fno-sanitize-recover=all`。

## 静态门禁与活体自检

| 检查项 | 结果 | 说明 |
| --- | --- | --- |
| ADR-0012 自有 C++ 零 STL 审计 | PASS | 扫描 `stress_support.hpp`、`scene_stress.cpp` 共 2 文件，0 违规；负例自检成功拒载 `#include <vector>` 与 `std::string` |
| 独立头编译（`stress_support.hpp`） | PASS | `g++` 与 `em++` 均以 `-std=c++20 -O2 -Wall -Wextra -Werror -fno-exceptions -fno-rtti -ffp-contract=off` 通过 |
| 只读引擎源码漂移校验 | PASS | 测前/测后核验 `engine/{scene,foundation,platform/core,kernel}` 共 71 份文件 SHA-256 零变化 |
| Emscripten ASan 活体自检 | PASS | 注入堆越界读（`malloc(8)` 读 `[16]`）触发 `AddressSanitizer: heap-buffer-overflow` 并退出码 1 |
| Emscripten UBSan 活体自检 | PASS | 注入 `INT32_MAX + 1` 触发 `runtime error: signed integer overflow` 并退出码 1 |
| 导入与链接图纯净度 | PASS | PE x86-64 仅导入 `KERNEL32.dll`、`msvcrt.dll`；Wasm 仅导入 `env`（`emscripten_memcpy_big`/`_emscripten_get_now_is_monotonic`/`emscripten_get_now`/`emscripten_resize_heap`/`__handle_stack_overflow`）与 `wasi_snapshot_preview1`（`fd_close`/`fd_write`/`fd_seek`）；7 项禁止依赖注入负例均被拒载 |

## 四目标实跑矩阵与零泄漏结果

每个测试单元均独立构造 `nova::HeapAllocator`，结束前断言 `ActiveCount() == 0 && ActiveBytes() == 0 && InvalidDeallocationCount() == 0 && CrossContextDeallocationCount() == 0`。

| 目标 | 用例通过 | 堆活动泄漏 | Sanitizer 诊断 | 1,000 步全流字节数 | 1,000 步全流 SHA-256 |
| --- | --- | --- | --- | ---: | --- |
| `native_x64`（Release） | 8/8 | 0 allocs / 0 B | — | 9,420,620 | `0c50392320bd785f1769652b27c94a68ff5df9938f22c2ff6bd8993d289b47f4` |
| `wasm32_release`（Node） | 8/8 | 0 allocs / 0 B | — | 9,420,620 | `0c50392320bd785f1769652b27c94a68ff5df9938f22c2ff6bd8993d289b47f4` |
| `wasm32_asan`（ASan） | 8/8 | 0 allocs / 0 B | 0 错 / 0 泄漏 | 9,420,620 | `0c50392320bd785f1769652b27c94a68ff5df9938f22c2ff6bd8993d289b47f4` |
| `wasm32_ubsan`（UBSan） | 8/8 | 0 allocs / 0 B | 0 UB | 9,420,620 | `0c50392320bd785f1769652b27c94a68ff5df9938f22c2ff6bd8993d289b47f4` |

四目标全部 1,000 步 `TICK_HASH`（第 1–1,000 步逐帧字节数与 SHA-256）、累计全流 SHA-256、变异流 SHA-256（`cb776b831fcec1c2eb311be1eb01c5a118892ff2b3ac55bf12e5f4d0bc2dcdc3`）及 5 个检查点原始规范十六进制帧均逐字节完全一致，并经 Python `hashlib.sha256` 独立复算通过：
- Tick `1`：`d23d09bf74013b946d3dab879b5c9b1a67f633d59acd9b0fa969765844ad8191`
- Tick `250`：`6eee74d55837cd843fdd7a46ea24b12aab27b58d8ed3b9eb6c0a39e4f89381fb`
- Tick `500`：`1d4645c1180326fe4d0eab0bc65351051f2fc0c4c45bc135a4dc5bef31d22c45`
- Tick `750`：`801fb2648e474c582e02f27968d842edd084ab5945f65bc39f870ffc552c7a9b`
- Tick `1000`：`05ae4611d6f217d913d0769bab8bf19d2e2f00466ea13662db3d2a5b7c83a45b`

## 场景用例覆盖明细

| 编号 | 对应专项需求 | 四端 | 实测观测 |
| --- | --- | --- | --- |
| `SHA256-00` | 自研零 STL SHA-256 自检 | PASS | NIST `"abc"` 向量匹配 `ba7816bf...f20015ad` |
| `MULTI-01` | ① 8 并发独立世界交叉创建/销毁零串扰 | PASS | 8 槽满载且第 9 槽拒载 `OutOfCapacity`；8 世界同局部句柄逐位相同；8×7 交叉矩阵与会话/版本/旧代次共拒载 408 次；64 轮交叉 Stop/重建（累计建停 72 次）期间跨 Stop 持有 64 个 `SnapshotReader` 均零串扰；48 位 `kMaxWorldGeneration` 8 槽耗尽退休 |
| `SCALE-01` | ②A 50,000 并发存活 `SceneWorld` 实体高频变更 | PASS | 按 M1 单世界固定上限 `kMaxEntities = 256`，以 25 个 `WorldManager` / 196 个真实 `SceneWorld` 同时保持 50,000 存活实体，完成 10 轮高频换父/销毁/补刷（累计创建 65,680、销毁与精确单次回调 15,680、重设父节点 72,736、刷新 72,299），全量 50,000 节点层级不变量核对通过 |
| `SCALE-02` | ②B 50,000 并发 `ComponentPool` 稀疏反查与嵌套借用延迟提交 | PASS | 196 组分片池同时存活 50,000 非平凡组件，4 轮双层嵌套 `Borrow()` 遍历期间执行 18,816 次延迟换删与 18,816 次延迟添加，校验指针稳定、内层归还不提前提交、外层归还原子刷新、68,816 次 `Unbind` 严格先于析构、200,000 次稀疏↔稠密反查逐项一致及 18,816 次过期代次句柄拒载 |
| `SCALE-03` | ②C 单世界 50,000 累计实体生命周期回收 | PASS | 单 `SceneWorld` 完成 50,000 累计创建/建树/分批提交销毁，覆盖 256 实体与 32 延迟命令边界 `OutOfCapacity`、槽位代次循环至 196 代、精确 50,000 次销毁回调与 3,125 次过期句柄拒载 |
| `CYCLE-01` | ③A 256 节点最大深度链成环拒载零破坏 | PASS | 深度 255 单链执行 9 组自环/相邻环/中段环/255 跳深环（含 `SetParent` 与 `ReparentKeepWorld`），全部返回 `CyclicDependency`，256 节点全部 `HierarchyComponent` 字段及规范序列化字节 0 改动 |
| `CYCLE-02` | ③B 复杂森林多步间接延迟成环、JSON 恢复深环 | PASS | 256 节点 4 子树森林排队 12 条合法 `DeferParent` + 第 13 条间接闭环，`Commit()` 与 `StepFixedTicks(1)` 均在 `position=12` 返回 `CyclicDependency` 且前 12 条零泄露至 `m_tree`；64 节点 JSON 环 `Restore()` 拒载且原世界零破坏 |
| `DET-01` | ④ 跨端 1,000 步确定性指纹与吞吐 P95 | PASS | 64 实体 4 层级世界 1,000 步（9,420,620 规范字节、2,000 事实、400 次换父、100 次重建），反序句柄 + `Frame()` 分帧回放 1,000/1,000 步逐字节一致；第 500 步单比特注入精准定位至 `tick=500, field=Total(2)`；四目标 1,000 步逐字节完全一致 |

## 吞吐与延迟 P95 实测

以下为 `run3` 在同一宿主机实测结果（`det1000_pure_step` 为纯模拟步进不含规范序列化；`det1000_full_tick` 含 `scene::Canonical` 与 SHA-256；`scale50k_world_churn` 为单世界批量延迟换父+换删+补建+矩阵刷新，共 1,960 批样本）：

| 基准项 | 指标 | `native_x64`（Release） | `wasm32_release`（Node） | `wasm32_asan` | `wasm32_ubsan` |
| --- | --- | ---: | ---: | ---: | ---: |
| `det1000_pure_step`（1,000 步） | P50 / **P95** / P99 (µs) | 2.400 / **5.400** / 7.800 | 4.200 / **10.600** / 21.100 | 10.100 / **44.701** / 100.600 | 5.500 / **13.700** / 47.800 |
| `det1000_pure_step`（1,000 步） | 平均吞吐（ticks/s） | 347,439.4 | 151,747.0 | 48,295.4 | 103,029.0 |
| `det1000_full_tick`（含 Canonical+SHA256） | P50 / **P95** / P99 (µs) | 81.700 / **98.500** / 325.900 | 117.000 / **232.400** / 1,245.800 | 325.800 / **1,285.400** / 4,411.400 | 151.500 / **321.600** / 2,174.799 |
| `det1000_full_tick`（含 Canonical+SHA256） | 平均吞吐（ticks/s） | 11,202.0 | 6,070.7 | 1,856.6 | 2,041.8 |
| `scale50k_world_churn`（1,960 批） | P50 / **P95** / P99 (µs) | 18.600 / **25.700** / 108.700 | 25.300 / **50.400** / 289.200 | 66.500 / **100.500** / 349.500 | 35.700 / **71.800** / 909.800 |
| `scale50k_world_churn`（1,960 批） | 平均吞吐（batches/s） | 37,890.4 | 23,598.8 | 12,658.5 | 13,751.3 |

## 边界说明与仓库检查

- **M1 容量边界**：依据 `engine/scene/world/entity.hpp` 与 `engine/scene/evidence.md`，当前 M1 `SceneWorld` 单实例固定上限为 `kMaxEntities = 256`、`WorldManager` 为 8 槽、`DeferredQueue` 为 32 命令/批。在不改动 `engine/scene/` 的前提下，本套件通过 196 个真实 `SceneWorld` 与 `ComponentPool` 分片同时承载 50,000 存活实体（`SCALE-01`/`SCALE-02`）并叠加单世界 50,000 累计生命周期高压回收（`SCALE-03`），如实覆盖 50K 规模与单实例硬边界。
- **Native Sanitizer 说明**：当前宿主机 Windows MinGW `w64devkit GCC 15.1.0` 未随附 `libasan`/`libubsan`，因此 ASan/UBSan 实测在 Emscripten `wasm32` 双独立构建（`wasm32_asan`、`wasm32_ubsan`）上执行并通过活体自检，Native x64 叠加每用例 `HeapAllocator` 零泄漏/零越界释放校验。
- **仓库检查**：`python -B scripts/check_docs.py` 退出 0（`143 documents, 7 PRDs, 14 ADRs, 8 specs, 58 requirements, 58 scenarios, 58 tasks, 13 experiments, 446 execution units`）；`python -B -m unittest discover -s scripts -p "test_*.py"` 退出 0（`43/43 OK`）。
