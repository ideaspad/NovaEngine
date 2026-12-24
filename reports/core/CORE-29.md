# CORE-29 任务证据记录：异步资源取消、同 GUID 热换与槽位复用隔离

对应 [CORE-29 验收条目](../../docs/engineering/CORE_ACCEPTANCE.md#core-29)、[核心研发派工台账](../../specs/core-work.md)、[证据模板](../../docs/templates/EVIDENCE.md) 与 [完成标准](../../docs/engineering/DEFINITION_OF_DONE.md)。

**结论摘要（2026-12-24 · 基线 `b5680c0` · 只读验证，未修改源码）**

- **总评：PASS（全部 CORE-29 工程验收判据零缺陷实测通过；`tests/asset_stress/verify.py`、`engine/asset/tests/test_asset.cpp` 与仓外零 STL C++20 探针 `probe_core29.cpp` 在 Native MSVC x64 与 Emscripten WASM32 Release / UBSan / ASan 全档通过，零泄漏）**。
  - **既有压力与单元回归全绿**：
    - `tests/asset_stress/verify.py`（`C:\nv41sdk\emsdk` `emcc 3.1.41-git`）：Release / UBSan / ASan 3 档 `asset_stress_runtime`（`checks=154,812`、共同指纹 `5f97b8161861e6c1`、`leaks=0`）+ WASM 5 次复跑逐位一致 + 21 资产 DAG `web_webgl2` 增量/冷全量烘焙 SHA-256 匹配（`6/6` C++ 读者指纹 `a20b566cd297252c`）+ 5 类环依赖精确路径拒载，全部 `ALL PASS`（退出码 `0`）。注：未将 `emsdk` 置于 `PATH` 时，`verify.py` 回退至 `.NET` Emscripten 3.1.56 包并因缺少 musl 源码在 `run_sanitizer_selfcheck` 退出 `1`（环境回退观测，详见 `RUN-C29-01a`）。
    - `engine/asset/tests/test_asset.cpp`：WASM32（`engine/asset/verify.py`：`groups=15`、`checks=96,382`、`leaks=0`、`NOVA_ASSET_PURITY ok`、`symbols_clean=1`）与 Native MSVC x64（`groups=15`、`checks=96,412`，含多线程 `ASSET_PENDING_RELEASE` 竞态、`leaks=0`）双端全通过。
  - **CORE-29 专属零 STL C++20 探针（`%TEMP%\nova-core-29\probe_core29.cpp`，7 场景 S1–S7）**：
    - 实测覆盖**读前取消**（`InFlight` + `producerAborted=true`）、**读中取消**（`AsyncReadQueue` `Retired` 槽退让 + Native 多线程 `AssetManager::Complete` `CopyBytes` 中途竞态 3 子场景）、**回调前取消**（`Ready` 队列在 `Pump()` 前取消、同一 `Pump()` 内由前一回调取消兄弟 `Ready` 槽、以及多读者已暂存候选在 `Publish()` 前取消）、`HeadlessHost` 取消与代次切换、GPU `TextureHydrator` 取消与换代、满槽背压（`8/8` PAL 槽 + `16/16` Asset 读者）以及 `200` 轮同 GUID 取消-热换-释放-复用循环。
    - 全部断言证实：**同 GUID 热换释放后精确复用原 `AssetManager` 槽位（`index` 相同、`generation` 严格递增）与原 `AsyncReadQueue` 槽位（`slot 0`）**；**迟到/过期完成回调与过期 `Publish` / `Finish` 零覆盖新资源**；**退订与回调销毁严格至多执行一次（重复 `Cancel` 返回 `StaleLease` / `false` / `InvalidState`，`destroyedCount == 1`）**；**下一次请求清洁完成且 `HeapAllocator` / `NullDevice` 零泄漏**。
    - Native MSVC x64（`checks=57,310`、`mt_cases=3`）与 Emscripten WASM32 Release / UBSan / ASan（`checks=56,966`、`mt_cases=0`）均以共同确定性指纹 **`17958b49d52db421`** 零违规、零泄漏通过。
- **权属边界**：`engine/asset/`（`high20-assets: C12-1220-assets` Review）、`engine/platform/core/`（`high20-lead: C05-1220-foundation` Review）与 `tests/asset_stress/verify.py`（`high20-lead: C26-1221-link-columns` Review）仍由 2026-12-20/21 历史 `Review` 认领持有；本次独占写集严格限定为 `reports/core/CORE-29.md`，未改动任何引擎或测试源码。

---

## 任务与预登记

| 项目 | 填写一次，变更时保留旧版本 |
| --- | --- |
| 归属 | [25 领域交付总表](../../docs/engineering/PRODUCTION_READINESS.md) **领域 12（Asset）** 与 **领域 05（PAL）**；主责 `CORE-29`（原 [C12-01](../../specs/009-industrial/work.md) / [TASK-009-08](../../specs/009-industrial/tasks.md)）；前置 [CORE-04](./CORE-04.md)、[CORE-15](./CORE-15.md)、[CORE-24](./CORE-24.md)；需求 [PRD-002、PRD-004](../../docs/product/PRD.md)；相关规范：[资产规范](../../docs/asset.md)、[平台 VFS 规范](../../docs/platform.md)、[ADR-0012 零 STL 边界](../../docs/adr/0012-stl-boundary.md)；前次记录：[tests/asset_stress/evidence.md](../../tests/asset_stress/evidence.md) |
| 验收范围 | **交付物**：本验证证据记录 `reports/core/CORE-29.md` 及仓外可复现零 STL C++20 探针（`%TEMP%\nova-core-29\probe_core29.cpp`）。<br>**正式提供方与消费者**：`nova::asset::AssetManager`（[asset_manager.hpp](../../engine/asset/asset_manager.hpp)、[asset_manager.cpp](../../engine/asset/asset_manager.cpp)）、`nova::asset::TextureHydrator` / `Hydration`（[texture_hydrator.hpp](../../engine/asset/texture_hydrator.hpp)、[hydration.hpp](../../engine/asset/hydration.hpp)）、`nova::pal::AsyncReadQueue` / `HeadlessHost`（[host.hpp](../../engine/platform/core/host.hpp)、[host.cpp](../../engine/platform/core/host.cpp)）；Runtime2D 侧消费者 `Renderer2D`（[renderer_2d.cpp](../../engine/runtime_2d/renderer_2d.cpp)）与 `runtime_project_textures.cpp`（[runtime_project_textures.cpp](../../engine/runtime_2d/runtime_project_textures.cpp)）。<br>**目标等级**：模块与桥接层工程复核（Windows x64 Native MSVC 多核 + Node/Emscripten WASM32 Release / UBSan / ASan，零 STL）。<br>**排除范围**：不修改受历史 `Review` 认领占用的引擎/测试源码；不含真机 GPU（D3D12 / WebGL2 / Vulkan / Metal）与 Android / iOS / 浏览器实机运行；不含独立游戏导出包实跑。 |
| 预期 | 1. **读前取消**：已提交未开读时取消 `AssetManager` 订阅与 `AsyncReadQueue` 请求（`producerAborted=true`），回调永不触发且析构恰好 1 次，重复取消返回 `StaleLease` / `false`；回收并热换同 GUID 精确复用原 `AssetManager` 槽位（`index` 相同、`generation` 递增）与原 `AsyncReadQueue` 槽位 `0`；旧票据迟到 `Complete` / `Publish` / `Fail` 全拒载且不覆盖新资源。<br>2. **读中取消**：`AsyncReadQueue` 在途取消进入 `Retired`（`activeSlots=0, retiredSlots=1`），重复取消返回 `false`；同时回收并复用 `AssetManager` 槽位热换同 GUID 并发布新版本；迟到生产者返回时被静默丢弃（`lateRetiredDrops++`）、回调零触发、释放原 `AsyncReadQueue` 槽位供后续请求精确复用，且不覆盖新资源；Native 多线程 `AssetManager::Complete` 在 `CopyBytes` 期间被取消/同 GUID 热换/回收同槽复用/事务热换提交时，迟到 `Complete` 均返回 `StaleLease`、`PendingBytes()==0`、新版本零覆盖。<br>3. **回调前取消**：`AsyncReadQueue` 已 `Ready` 尚未 `Pump()` 时取消，立即释放原槽位且 `Pump()` 零触发；同一 `Pump()` 内由前一回调取消后续 `Ready` 槽并同 GUID 重载，被取消槽零触发、新重载延至下一次 `Pump()`；多读者已暂存候选在 `Publish()` 前依次退订，仅末读者退订后释放 `PendingBytes()`，`Publish(stale)` 返回 `StaleLease`。<br>4. **GPU 水合与容量边界**：`TextureHydrator` 取消在途 GPU 上传后重复取消返 `InvalidState`，回收并同 GUID 热换精确复用槽位，迟到 `Finish(old)` 返 `StaleLease` 不覆盖新图且不退还帧预算；`AsyncReadQueue` `8/8` 满槽与 `AssetManager` `16/16` 满读者边界均返回 `OutOfCapacity` 并在取消/迟到释放后精确复用。<br>5. **恢复与零泄漏**：每类取消与故障注入后下一次同 GUID 合法请求均清洁完成；退出时 `HeapAllocator` 活跃块/字节/非法释放/跨上下文释放均为 `0`，`AsyncReadQueue::IsDrained()==true`，`NullDevice` 存活资源与延迟释放队列均为 `0`，ASan / UBSan 零报错。 |
| 输入 | 1. 仓库既有套件：[tests/asset_stress/verify.py](../../tests/asset_stress/verify.py)（含 [test_asset_stress.cpp](../../tests/asset_stress/test_asset_stress.cpp)、`test_cook_stress.cpp`、`sanitizer_probe.cpp`、`baker.py` 21 资产 DAG + 5 类环拓扑）、[engine/asset/verify.py](../../engine/asset/verify.py) 与 [engine/asset/tests/test_asset.cpp](../../engine/asset/tests/test_asset.cpp)（15 测试组）。<br>2. 仓外零 STL C++20 探针：`%TEMP%\nova-core-29\probe_core29.cpp`（SHA-256：`BFCD70B33508A75BD5359D7D81DF6C2CCDCEBEB46B1C79BFD278BBDFB4CCC845`，静态零 STL 扫描 `PROBE_STL_HITS=0`，场景 S1–S7 + 200 轮确定性循环）。 |

---

## 运行与复测

全部构建、缓存与实测产物均隔离于仓外 `%TEMP%\nova-core-29`（`C:\Users\admin\AppData\Local\Temp\nova-core-29`）。

### 公共环境与构建基线

| 项目 | 实测值 |
| --- | --- |
| 源码修订 | `b5680c0e1092a132e6ebf3dfdaf44946073f4f49`（`b5680c0`，本地零源码修改，仅新增 `reports/core/CORE-29.md`） |
| 认领与执行者 | Claim `CORE-29` / Owner `7ec40b9c-a2ca-406b-9d93-fde2418fe34c` / Worker `core-29`（日期 `2026-12-24`） |
| 宿主环境 | `Microsoft Windows NT 10.0.19045.0`（Windows 10 x64），32 逻辑硬件线程，离线本地无头执行 |
| 工具链 | MSVC `19.44.35229.0`（VS 2022 BuildTools，`D:\UnityBuildTools2022`）；Emscripten `3.1.41-git (71634e036d20209a5d81c2b2171e145b44de1e12)`（`C:\nv41sdk\emsdk`，预置 ASan/UBSan 缓存）与 `.NET` Emscripten `3.1.56`（仅用于 `engine/asset/verify.py` 默认 Release）；CMake `4.5.1`；Ninja `1.13.2.git.kitware.jobserver-pipe-1`；Node `v26.13.0`；Python `3.14.6` |
| 编译选项 | MSVC：`/std:c++20 /W4 /WX /GR- /EHs-c- /utf-8 /permissive- /O2`；Emscripten Release：`-std=c++20 -O2 -Wall -Wextra -Werror -fno-rtti -fno-exceptions -sSTACK_OVERFLOW_CHECK=2`；Emscripten UBSan/ASan：`-std=c++20 -O1 -Wall -Wextra -Werror -fno-rtti -fno-exceptions -fsanitize=<mode> -fno-sanitize-recover=all -g` |

### 运行记录汇总表

| 运行号 | 目标与构建档 | 实际命令（仓外目录 `%TEMP%\nova-core-29`） | 退出码 | 核心实测结果 | 判定 |
| --- | --- | --- | ---: | --- | --- |
| `RUN-C29-01a` | `tests/asset_stress/verify.py`（未配置 `emsdk` PATH，回退 `.NET` Emscripten 3.1.56） | `python -B tests/asset_stress/verify.py --output %TEMP%\nova-core-29\as` | **1** | ADR-0012 静态扫描通过；进入 `run_sanitizer_selfcheck` 编译 `-fsanitize=undefined` 时，因 `.NET` Emscripten 3.1.56 冻结包不含 musl `.c` 源码而报错退出（工具链环境前置观测，非源码缺陷） | **环境回退失败** |
| `RUN-C29-01b` | `tests/asset_stress/verify.py`（`C:\nv41sdk\emsdk` `emcc 3.1.41-git` Release / UBSan / ASan） | `PATH=C:\nv41sdk\emsdk\install\emscripten;... EM_CONFIG=... EM_CACHE=... python -B tests/asset_stress/verify.py --output %TEMP%\nova-core-29\as` | **0** | **ALL PASS**：UBSan/ASan 自检 `LIVE`（defect=`1`, clean=`0`）；`wasm` / `wasm_undefined` / `wasm_address` 3 档 `asset_stress_runtime` 均 `checks=154812 fp=5f97b8161861e6c1 leaks=0`；5×复跑全一致；`web_webgl2` 21 资产 DAG 4A–4D 增量与冷全量 SHA-256 匹配、`6/6` C++ 读者 `reader_fp=a20b566cd297252c`；5 类环依赖精确路径匹配；`asset_links.txt == "nova_foundation"`；`libnova_asset.a` 0 禁用 STL 符号 | **通过** |
| `RUN-C29-02` | `engine/asset/verify.py`（WASM32 `test_asset.cpp` + `purity_probe.cpp`） | `python -B engine/asset/verify.py --output %TEMP%\nova-core-29\ea` | **0** | `NOVA_ASSET_TESTS groups=15 checks=96382 leaks=0`、`NOVA_ASSET_PURITY ok`、`PASS headers=6 targets=2 abi=wasm32 symbols_clean=1`（6 公开头独编隔离洁净、`libnova_asset.a` 0 STL/RHI/Scene 符号泄漏） | **通过** |
| `RUN-C29-03` | `engine/asset/tests/test_asset.cpp` Native MSVC x64 Release | `vcvars64 && cmake -G Ninja -S %TEMP%\nova-core-29\native_asset -B ...\build && cmake --build ... && nova_asset_tests_native.exe` | **0** | `NOVA_ASSET_TESTS groups=15 checks=96412 leaks=0`（含原生多线程 `ASSET_PENDING_RELEASE supersede=0/1 rejected=1 retry=1 leaks=0`、`ASSET_PAGES`、`ASSET_PENDING_DENIED`、`MOUNT count=64/65/1108/4096`、`ASSET-01..08`、`HYD-01..04`、`BUNDLE-01..03`） | **通过** |
| `RUN-C29-04` | 仓外零 STL 探针 `probe_core29.cpp` Native MSVC x64 Release（含多线程竞态） | `vcvars64 && cmake -G Ninja -S %TEMP%\nova-core-29 -B ...\build_msvc && cmake --build ... && probe_core29.exe` | **0** | `PROBE_STL_HITS=0`；S1–S7 全通过（含 `mt_cases=3` 原生多线程 `CopyBytes` 竞态与 `200` 轮同 GUID 取消/热换/复用循环）：`CORE29_PROBE_ALL_PASS checks=57310 fp=17958b49d52db421 leaks=0` | **通过** |
| `RUN-C29-05` | 仓外零 STL 探针 `probe_core29.cpp` Emscripten WASM32（Release / UBSan / ASan） | `emcmake cmake -G Ninja -S %TEMP%\nova-core-29 -B ...\build_wasm_{rel,ubsan,asan} [-DNOVA_SANITIZER=...] && cmake --build ... && node probe_core29.js` | **0**（3/3） | Rel / UBSan / ASan 三档均 0 告警编译、0 Sanitizer 违规运行：`CORE29_PROBE_ALL_PASS checks=56966 fp=17958b49d52db421 leaks=0`（与 Native MSVC 指纹 `17958b49d52db421` 逐位一致） | **通过** |
| `RUN-C29-06` | 公共文档检查与仓库脚本单测 | `python -B scripts/check_docs.py` 与 `python -B -m unittest discover -s scripts -p "test_*.py"` | **0**（2/2） | `check_docs.py` 退出 `0`（零错误）；`unittest` `Ran 122 tests — OK` | **通过** |

### 关键实测观测明细

#### 1. `tests/asset_stress/verify.py`（`RUN-C29-01b`）核心指标

- **S1 同资产多读者并发与取消（`S1_CONCURRENCY`）**：`rounds=200`、`requests=3,200`、`starts=300`、`partial_cancels=1,300`、`full_aborts=100`、`overflow_rej=200`、`storm_waves=40`。
- **S2 换世界 / 切会话过期回调拒载（`S2_WORLD_SWITCH`）**：`cycles=64`、`stale_cpu_rej=14,118`、`stale_gpu_rej=2,020`、`stale_handle_rej=2,017`、`forged_domain_rej=5`、`rollbacks=12`、`device_rebuilds=3`。
- **S3 损坏输入拒载与原资产保护（`S3_CORRUPTION`）**：`bit_flips=120`、`digest_tamper=4`、`size_tamper=6`、`magic_tamper=6`、`dim_overflow=8`、`budget_oom=2`、`live_checks=20`。
- **三档一致与 5× 复跑**：`wasm`（`0.562 s`）、`wasm_undefined`（`0.217 s`）、`wasm_address`（`1.634 s`）及 5 次重复运行（`0.391–0.747 s`）全部 `checks=154,812`、`fp=5f97b8161861e6c1`、`active_count=0`、`active_bytes=0`、`leaks=0`。

#### 2. CORE-29 专属探针（`RUN-C29-04` / `RUN-C29-05`）分场景实证

| 场景 | 覆盖判据 | Native MSVC x64 (`RUN-C29-04`) | WASM32 Rel/UBSan/ASan (`RUN-C29-05`) | 关键断言结果 |
| --- | --- | --- | --- | --- |
| **S1 读前取消** | `Load(v1)` 后未开读取消 + 同 GUID `v2` 热换 + 精确槽位释放复用 + 在活资产 `v2` 上取消 `v3` 后热换 `v4` | `PASS` | `PASS`（3/3） | `req2.handle.index == req1.handle.index` 且 `generation` 递增；`AsyncReadQueue` 复用精确 `slot 0`；重复 `Cancel` 返 `StaleLease`/`false`、`tr1.destroyedCount==1`、`tr1.invokedCount==0`；迟到 `Complete`/`Fail`/`Publish` 全返 `StaleLease` 不覆盖 `v2`；老 `v2` 租约释放后 `retiredLeaseBytes==0` |
| **S2 读中取消** | `AsyncReadQueue` `InFlight -> Retired` 退让 + 迟到生产者静默丢弃并释放 `slot 0` + Native 多线程 `AssetManager::Complete` `CopyBytes` 期间 3 路竞态 | `PASS`（`mt_cases=3`） | `PASS`（`mt_cases=0`，3/3） | `S2a`：`Retired` 槽拒绝重复取消，热换 `v2` 发布后迟到 `v1` 被 `lateRetiredDrops++` 静默丢弃且不覆盖 `v2`，下一请求 `v3` 精确复用 `slot 0`；`S2b`（Native 线程门控暂停在 `CopyBytes` 分配处）：(i) 取消+同 GUID `v2` 热换、(ii) 取消+`Reclaim` 精确复用同槽热换同 GUID、(iii) 在活 `v2` 取消异步 `v3` 并提交事务热换 `v4`，3 路迟到 `Complete` 均返 `StaleLease`、`PendingBytes()==0`、新版本零覆盖、`gated.activeBytes==0` |
| **S3 回调前取消** | (a) `Ready` 槽在 `Pump()` 前取消；(b) 同一 `Pump()` 内由前一回调取消后续 `Ready` 槽并当场热换同 GUID；(c) 4 读者已暂存候选在 `Publish()` 前逐个退订 | `PASS` | `PASS`（3/3） | `S3a`：`Ready -> Free` 立即释放 `slot 0`、`Pump()` 零回调、热换 `v2` 复用双层精确槽；`S3b`：被取消兄弟槽 `trVictim1.invokedCount==0`、`destroyedCount==1`、递归 `Pump()` 被忽略、重载 `v2` 精确复用 `slot 0` 且延至下次 `Pump()` 才交付；`S3c`：前 3 读者退订时候选保留、第 4 读者退订后 `PendingBytes()==0`、`Publish(stale)` 返 `StaleLease`、重复退订全返 `StaleLease` |
| **S4 `HeadlessHost`** | `IAsyncVFS` 取消、防重复取消、`SetOwner` 版本换代丢弃旧读、`BeginShutdown`/`Restart` 恢复 | `PASS` | `PASS`（3/3） | `discarded=1`、旧读回调零触发、换代及重启后下一请求均返回新载荷 `0x30` |
| **S5 GPU `TextureHydrator`** | GPU 上传在途取消（`Finish()` 前）+ 回收释放 CPU 槽 + 同 GUID 热换精确复用槽位 + 迟到 `Finish(old)` 拒载 + 覆盖上传预算不退还 | `PASS` | `PASS`（3/3） | 重复 `hyd.Cancel` 返 `InvalidState`；`r2` 精确复用 `AssetManager` 槽位与 `TextureHydrator` 空闲槽；迟到 `Finish(u1)` / `Finish(u3)` 返 `StaleLease`、不覆盖新视觉且不退还 `frameUploadedBytes`；退出时 `NullDevice` 存活纹理/缓冲/延迟队列全为 `0`，`destroyErrors==0` |
| **S6 容量与背压** | `AsyncReadQueue` `8/8` 满槽 + `Ready`/`InFlight` 差异释放复用；`AssetManager` `16/16` 满读者全取消 + 槽复用 | `PASS` | `PASS`（3/3） | 第 9 个读请求与第 17 个读者均返 `OutOfCapacity`；取消 `Ready` 槽 `3` 立即复用精确槽 `3`，取消 `InFlight` 槽 `5` 保持 `Retired` 占额直至迟到返回丢弃后精确复用槽 `5`；全部退订无重放且后续请求清洁完成 |
| **S7 200 轮确定性循环** | 轮转读前/读中/回调前 3 类取消 × 同 GUID 热换 × 精确槽位释放复用 × 迟到注入 | `PASS` | `PASS`（3/3） | `cycles=200`、`asset_slot_reuses=200/200`、`queue_slot0_reuses=133`（读前 67 + 回调前 66 立即复用 `slot 0`，读中 67 经迟到丢弃后在下轮复用 `slot 0`）、`stale_cb=0`、全部 `destroyedCount==1`、`leaks=0` |

### 仓外原始材料留存路径

- `%TEMP%\nova-core-29\as\`（`summary.json`、`sanitizer_selfcheck\`、`build_wasm\`、`build_wasm_undefined\`、`build_wasm_address\`、`baker_stress\`、`logs\`）
- `%TEMP%\nova-core-29\ea\`（`engine/asset/verify.py` 日志、单头编译验证、`libnova_asset.a`、`nova_asset_tests.map`、`nova_asset_purity_probe.map`）
- `%TEMP%\nova-core-29\native_asset\`（`CMakeLists.txt`、`run_native_asset.bat`、`build\nova_asset_tests_native.exe`）
- `%TEMP%\nova-core-29\probe_core29.cpp`、`CMakeLists.txt`、`build_msvc\probe_core29.exe`、`build_wasm_{rel,ubsan,asan}\probe_core29.{js,wasm}`

---

## 分项判定与独立复核

按[十五项检查](../../docs/engineering/DEFINITION_OF_DONE.md)逐项记录：

| 检查号与目标 | 预期或断言引用 | 运行号、实测与原始材料 | 判定 | 缺口、负责人、复测条件 |
| --- | --- | --- | --- | --- |
| 01 功能 | 读前、读中、回调前取消 + 同 GUID 热换 + 释放复用槽 + 旧结果不覆盖新资源 + 下一请求完成 | `RUN-C29-01b`、`RUN-C29-02`、`RUN-C29-03`、`RUN-C29-04`、`RUN-C29-05`：S1–S7、15 组 `test_asset` 与 `asset_stress` 全通过 | **通过** | — |
| 02 边界 | `kAsyncReadSlots (8)`、`kMaxReadersPerLoad (16)`、`kCapacity (4096)`、单向依赖 `nova_asset -> nova_foundation` | `RUN-C29-01b`（`asset_links.txt` 洁净、`overflow_rej=200`）、`RUN-C29-02`/`03`（`MOUNT 4096`）、`RUN-C29-04`/`05`（S6 `8/8` 与 `16/16` 超限返 `OutOfCapacity`） | **通过** | — |
| 03 错误 | 重复退订返 `StaleLease`/`false`/`InvalidState`、过期票据返 `StaleLease`、过期句柄返 `InvalidHandle`、损坏载荷返 `IncompatibleContent` | `RUN-C29-01b`（S2 `14,118` CPU/`2,020` GPU/`2,017` Handle 拒载、S3 损坏拒载）、`RUN-C29-04`/`05`（S1–S7 全错误码断言） | **通过** | — |
| 04 恢复 | 取消、迟到注入、分配/预算拒载与设备重建后下一次同 GUID 请求清洁完成且零重复副作用 | `RUN-C29-01b`（`full_aborts=100` 重试成功）、`RUN-C29-03`（`ASSET_PENDING_DENIED`、`ASSET_PAGES`、`ASSET_PENDING_RELEASE`）、`RUN-C29-04`/`05`（S1–S7 含 200 轮恢复） | **通过** | — |
| 05 生命周期 | `AssetManager` / `AsyncReadQueue` / `TextureHydrator` 槽位释放与精确复用、`generation` 递增、回调析构恰好 1 次、退役租约与 GPU 延迟销毁归零 | `RUN-C29-04`/`05`（S1/S2/S3/S5/S7 `asset_slot_reuses=200`、`destroyedCount==1`、`stale_cb=0`、`gpu_live=0`） | **通过** | — |
| 06 内存 | 退出 `ActiveCount==0`、`ActiveBytes==0`、0 非法/跨上下文释放；WASM ASan/UBSan 0 报错 | `RUN-C29-01b`（Rel/UBSan/ASan `leaks=0`）、`RUN-C29-02`/`03`（`leaks=0`）、`RUN-C29-04`/`05`（MSVC + WASM Rel/UBSan/ASan `leaks=0`） | **通过** | 原生 MSVC 本批未另开 ASan/TSan 档（已由 WASM ASan/UBSan 活检覆盖） |
| 07 并发 | Native 多线程 `CopyBytes` 中途取消/同 GUID 热换/同槽复用/事务热换竞态、`ASSET_PENDING_RELEASE` 竞态、提交点序列化 | `RUN-C29-03`（`ASSET_PENDING_RELEASE supersede=0/1`）、`RUN-C29-04`（S2b `mt_cases=3` 原生多线程门控竞态） | **通过** | — |
| 08 性能 | 取消/热换/回收微基准与目标平台驻留长稳预算 | `RUN-C29-01b` 仅录得 WASM 压测耗时（`0.562 s`）；未采集 30 分钟长稳帧耗与峰值曲线 | **未测** | 归领域 12 性能/长稳（`CHECK-02`/`CHECK-03`/`SUST-*`）独立验收 |
| 09 跨端 | Windows Native x64 与 Node WASM32 同输入指纹逐位一致；四端真机对照 | `RUN-C29-04`（Windows MSVC x64）与 `RUN-C29-05`（Node WASM32 Rel/UBSan/ASan）共同指纹 `17958b49d52db421` 逐位一致 | **未测** | 仅覆 Windows Native 与 Node WASM32；缺 Android / iOS / 桌面与移动浏览器实跑 |
| 10 正式集成 | 正式消费者接入异步取消与热换路径 | `AssetManager` + `Hydration` 已接入 `engine/runtime_2d/renderer_2d.cpp` 与 `runtime_project_textures.cpp`；`AsyncReadQueue <-> AssetManager::ReadSource` 本次经 `probe_core29.cpp` 桥接验证，生产 `Runtime2DApp` 当前以空 `ReadSource{}` 运行同步暂存/热换 | **未测** | 模块与桥接验证完备（最高 L2）；正式宿主/游戏将 `IAsyncVFS` 接入 `Runtime2DApp` 异步流式加载待后续集成（受 `high20-*` 历史认领与 `CORE-04`/`CORE-35` 排序约束） |
| 11 真实制品 | 独立导出发行包目标宿主运行 | 仅运行模块与仓外探针二进制 | **未测** | 无独立游戏导出包实跑，归 `C25`/`C26` 交付验收 |
| 12 可观测性 | 运行号、基线修订、工具链、命令、退出码、指纹与仓外产物路径完整关联 | `RUN-C29-01a/b` 至 `RUN-C29-06` 均绑定基线 `b5680c0` 并保留仓外日志与 `summary.json` | **通过** | — |
| 13 自动化回归 | `tests/asset_stress/verify.py`、`engine/asset/verify.py`、Native `test_asset.cpp`、`scripts/check_docs.py`、`scripts` 单测 | `RUN-C29-01b`（exit `0`）、`RUN-C29-02`（exit `0`）、`RUN-C29-03`（exit `0`）、`RUN-C29-06`（`check_docs.py` exit `0`、`122/122` 单测 OK） | **通过** | 若后续希望在无 `emsdk` PATH 的 `.NET` 默认环境直接运行 `tests/asset_stress/verify.py`，需由 `high20-lead: C26-1221-link-columns` 在 `verify.py` 中优先探测 `C:\nv41sdk\emsdk` 或对无 musl 源码的 `.NET` 包降级标记（当前配置 `emsdk` PATH 即可 100% 通过） |
| 14 兼容 | ADR-0012 零 STL、公共头独立编译隔离、`libnova_asset.a` 符号与链接图洁净 | `RUN-C29-01b`（源码零 STL + 链接图洁净 + `llvm-nm` 零 STL 符号）、`RUN-C29-02`（6 公开头独编隔离 + `symbols_clean=1`）、`RUN-C29-04`（`PROBE_STL_HITS=0`） | **通过** | — |
| 15 独立复核 | 由独立复核人核对差异、原始证据、复跑探针及未测项 | 待 `@rev-r3-sim` 独立复核 | **未测** | 交由 `@rev-r3-sim` 复核本报告与 `%TEMP%\nova-core-29` 产物 |

### 独立复核记录

- 复核人：待填（`@rev-r3-sim`）
- 日期：待填
- 复现命令 / 运行号：待填
- 结论与意见：待填

---

## 交接摘要

```text
CORE-29 / C12-01 / PRD-002,PRD-004 / 7ec40b9c-a2ca-406b-9d93-fde2418fe34c (core-29) / @rev-r3-sim
HEAD b5680c0 (零源码修改) / 独占写集仅 reports/core/CORE-29.md / 历史占用未触碰: high20-assets (C12-1220-assets), high20-lead (C05-1220-foundation, C26-1221-link-columns)
结论: PASS (零缺陷) — tests/asset_stress/verify.py (WASM Rel/UBSan/ASan checks=154812 fp=5f97b8161861e6c1 + 5x repeat + 21-asset DAG inc==cold + 5 cycles, ALL PASS), engine/asset/tests/test_asset.cpp (WASM checks=96382 + Native MSVC checks=96412, groups=15/15, leaks=0), 仓外零 STL 探针 probe_core29.cpp (Native MSVC checks=57310 mt_cases=3 + WASM Rel/UBSan/ASan checks=56966, 共同指纹 17958b49d52db421, S1-S7 含读前/读中/回调前取消 + 同 GUID 热换精确槽复用 + 200 轮循环, stale_cb=0, destroyedCount==1, leaks=0)
公共检查: python -B scripts/check_docs.py (exit 0), python -B -m unittest discover -s scripts -p "test_*.py" (122/122 OK)
证据路径: reports/core/CORE-29.md；仓外产物: %TEMP%\nova-core-29
交接目标: @rev-r3-sim 独立复核
```
