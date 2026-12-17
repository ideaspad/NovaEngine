# P0-1/D2 · 800 KB 封存合并壳 C41 同页动态换包与坏载荷拒载实测记录

2026-12-15，Windows 10 x64，Chrome 158.0.8127.108 Headless，ANGLE / NVIDIA GeForce RTX 2070 / Direct3D11。**在不改动已封存 `C41.wasm`（Brotli q11/lgwin22 精确 `800,885 B`，低于 1.2 MB 预算）一字节的前提下（路径 A，零重编壳），单页无刷新（`page_load_count == 1`）完成 `A → 坏载荷拒载(A 继续) → 切换新玩法 B → 切回 A` 全轨迹实测，零编译前端调用、零源码读取、零 GL 错误、零泄漏。** 微信真机、基础库、WXWebAssembly 与双作者盲测未在本批次验证。

## 身份与预登记

| 项目 | 实际值 |
| --- | --- |
| 日期 / 运行号 | 2026-12-15 / `c41_swap`（可重复验证批次，连续两轮实跑通过） |
| 执行者 / 复核人 | `c41-swap` / 待 `@verifier` 独立复核 |
| 关联任务与前次记录 | P0-1/D2；前次封存基线见 [组合壳实测](../../probes/combined/evidence.md) 与 [同壳换包实测](../../probes/new-game/evidence.md) |
| 仓库基线 | 工作目录 `C:/AA/tools/GameEngine`，父仓库 HEAD `339b0396f23a4b65b6634369a35c7524168d9f9b` |
| 预登记核心断言 | ① 测前测后封存壳 14 文件 SHA-256 逐字节一致，`C41.wasm` Brotli q11/lgwin22 精确 `800,885 B`；② `page_load_count == 1`、`instances == 1`，`index.html`/`C41.js`/`C41.wasm` 各拉取 1 次，0 次 `.das` 请求；③ 4 类坏载荷全部拒载且保持 A 连续运行；④ `B.nvprog` 在 C41 内执行独立规则（通过 `HostState` 字段 `0..5` 与 WebGL2 帧像素验证）；⑤ 切回 A 后状态干净恢复且清空 B 队列遗留点击；⑥ 全程 `compilerEntryCount == 0`、`sourceReadCount == 0`、0 GL 错误、0 RmlUi 几何泄漏、0 Foundation 泄漏 |
| 封存输入（只读） | `C:/AA/.temp/NovaEngine/M0-WEBGL-COMBINED/active/shell/`；`active/seal.json` SHA-256 = `fd1bc7c99f41c14e0354849f922c84e9aeda052d5debcfa1d0ec57a4eb783621` |
| 起始快照 | `HostState` 复位态：`tick=0, score=0, x=360, y=640, actionSeq=0, events=0, totalEvents=0` |

## 封存壳零变更校验与构建清单

测试前后均逐文件校验 `C:/AA/.temp/NovaEngine/M0-WEBGL-COMBINED/active/shell/` 全部 14 个文件与 `active/seal.json` 一致，且未修改 `probes/`。

| 制品 / 源文件 | 原始字节 | Brotli (q11/w22) | SHA-256 |
| --- | ---: | ---: | --- |
| `active/shell/C41.wasm`（封存只读） | 5,497,916 | 800,885 | `229736154b253b8de5434aa5cd0d439a3246a6b2fca8580db41be823b0db27fa` |
| `active/shell/C41.js`（封存只读） | 117,332 | 27,078 | `f6f141d621261d6f8e2ef09abcd304e7102ba91679058d2accde0b0a2349a4b6` |
| `active/shell/A.nvprog`（封存只读） | 31,783 | — | `b74baa5889e04d5508ddb0cdf6af33a203ac469acb6fb6f531f49a07422041a1` |
| [game_b.das](game_b.das)（独立新玩法 B） | 1,668 | — | `1dddeafee6cae161d2bd4543b2e5e37c3df8191152921c515ac55dc424513249` |
| `bundles/B.nvprog`（离线 wasm32 序列化） | 32,976 | 32,857 | `28a77d96b614d4618567ad1439ebd38b8f19179fc204fa39cbe88c57aa40bbbf` |
| `bundles/B_bad_envelope.nvprog`（载荷篡改负例） | 32,976 | — | `c9212c2a92386a767a3fb00a539463e9b5825153fdc4e5bde9d7d045365df4b6` |
| `bundles/B_bad_magic.nvprog`（魔数损坏负例） | 32,976 | — | `68f2270986361e711fb74f357d034b578bb8f85be55c0178de76a561c877f978` |
| `bundles/B_bad_binding.nvprog`（绑定摘要错负例） | 32,976 | — | `95d2ea04a3a084bd24c44ff927ae6456cc388c51410780b4c0d44aee9e9a340a` |
| `bundles/B_altered_modhash.nvprog`（模块语义哈希错负例） | 32,976 | — | `9a7bcaecad45e0db73b09dac2ddca8401b85dbf9ef1a4b6d37a3da655b2df62c` |

- **离线 wasm32 通用 `.nvprog` 序列化器**：[nvprog_writer.cpp](nvprog_writer.cpp) 为私有桥 `.cpp`，遵守 [ADR-0012](../../docs/adr/0012-stl-boundary.md) 与 [C++ 编码规范](../../docs/engineering/CPP_STYLE.md)（静态扫描确认自有代码无 `std::`、无 `using namespace std`、无禁用 STL 容器头；仅包含 daScript 供应商头）。
- **链接与工具链**：以 `em++.py`（Emscripten 3.1.41-git，`-O1 -std=c++17 -fno-rtti -fwasm-exceptions -msimd128 -mnontrapping-fptoint -DDAS_FUSION=2`）只读链接既有 `libnova_das_full.a`（`2b660ed3...`）与 `libnova_das_uriparser.a`（`79c8bd77...`），输出至 `C:/AA/.temp/NovaEngine/c41_swap/writer/`。序列化协议版本 `dasSerializerVersion = 332`、`targetPointerSize = 4`、`layoutDigest = 0x908fea618d0a75b7`、`bindingDigest = 0x342bc76297ed293f`。
- **隔离运行环境**：Python 3.11.0、Node v26.8.1、Brotli 1.2.0、Chrome 158.0.8127.108 Headless（`--headless=new --enable-webgl --ignore-gpu-blocklist --enable-precise-memory-info --remote-debugging-port=0`），独立 `--user-data-dir=C:/AA/.temp/NovaEngine/c41_swap/chrome-profile` 与随机空闲本地 HTTP 端口（port 0，实测分配端口 `11575` / CDP `11576`），避免与并行任务冲突。

## 实测结果（单页无刷新 `A → 坏载荷拒载 → B → A`）

### 1. 加载与拒载矩阵（同一 `C41.wasm` 实例、同一 WebGL2 上下文）

| 阶段 | 请求包 | 字节 | 返回码 | 预期码 | 耗时 (ms) | `compilerEntry` / `sourceRead` | 结论 |
| --- | --- | ---: | ---: | ---: | ---: | :---: | --- |
| 1. 初始加载 A | `A.nvprog` | 31,783 | `0` | `0` | 102.515 | `0 / 0` | 通过 |
| 2. 坏信封载荷拒载 | `B_bad_envelope.nvprog` | 32,976 | `-66` | `-66` | 0.115 | `0 / 0` | 拒载，A 保持 `tick=1, score=10, x=376` |
| 3. 坏信封魔数拒载 | `B_bad_magic.nvprog` | 32,976 | `-60` | `-60` | 0.135 | `0 / 0` | 拒载，A 保持不变，推进至 `tick=2, score=20, x=392` |
| 4. 错绑定摘要拒载 | `B_bad_binding.nvprog` | 32,976 | `-65` | `-65` | 0.030 | `0 / 0` | 拒载，A 保持 `tick=2, score=20, x=392` |
| 5. 错模块哈希拒载 | `B_altered_modhash.nvprog` | 32,976 | `-67` | `-67` | 3.310 | `0 / 0` | 拒载，A 保持不变，推进至 `tick=3, score=30, x=408` |
| 6. 动态切换至 B | `B.nvprog` | 32,976 | `0` | `0` | 23.100 | `0 / 0` | 原子替换成功，UI 切为“蓄力 / 充能 0” |
| 7. 动态切回 A | `A.nvprog` | 31,783 | `0` | `0` | 12.995 | `0 / 0` | 原子替换成功，清空 B 遗留点击，UI 恢复“加分 / 得分 0” |

### 2. A / B 独立玩法与 GPU 帧回读轨迹（共 13 帧检查点、3 次真实 CDP 触控）

新玩法 B（[game_b.das](game_b.das)，“反冲蓄力”）仅通过 `HostState` 字段 `0..5` 暴露与 A（每次点击 `+10` 分、`x += 16`、`y = 640`、1 事件）完全不同的规则：基础点击 `+25` 分并向左下位移（`x -= 24, y += 20`）；2 步内连击 `+50` 分并触发 2 次得分事件；同帧多击附加 `+15` 爆发加分；超时 2 步后连击窗口过期且 `y` 向上回弹 `-8`。每帧均在 WebGL2 上回读 64×64 精灵四边内外像素、RmlUi 按钮色块及中文 HUD 红通道指纹。

| 检查点 | 程序 / 代次 | `tick` | `score` | `(x, y)` | `actions` | `events` / `total` | HUD 文本 | HUD 指纹 | 截图 |
| --- | --- | ---: | ---: | --- | ---: | :---: | --- | ---: | --- |
| `A_initial` | A / gen 1 | 0 | 0 | `(360, 640)` | 0 | `0 / 0` | 得分 0 | `1558261423` | `a_initial.png` |
| `A_tick1_touch`（真实触控） | A / gen 1 | 1 | 10 | `(376, 640)` | 1 | `1 / 1` | 得分 10 | `2481650740` | `a_after_touch.png` |
| `A_tick2_after_bad_envelope` | A / gen 1 | 2 | 20 | `(392, 640)` | 2 | `1 / 2` | 得分 20 | `126211308` | — |
| `A_tick3_after_bad_binding` | A / gen 1 | 3 | 30 | `(408, 640)` | 3 | `1 / 3` | 得分 30 | `3142141873` | — |
| `B_initial` | B / gen 2 | 0 | 0 | `(360, 640)` | 0 | `0 / 0` | 充能 0 | `2949538023` | `b_initial.png` |
| `B_tick1_base`（真实触控） | B / gen 2 | 1 | 25 | `(336, 660)` | 1 | `1 / 1` | 充能 25 | `1133129329` | `b_active.png` |
| `B_tick2_combo`（连击） | B / gen 2 | 2 | 75 | `(312, 680)` | 2 | `2 / 3` | 充能 75 | `539846173` | — |
| `B_tick3_burst`（连击+双点） | B / gen 2 | 3 | 140 | `(288, 700)` | 4 | `2 / 5` | 充能 140 | `4182645106` | — |
| `B_tick6_expiry_recover`（过期回弹） | B / gen 2 | 6 | 140 | `(288, 692)` | 4 | `0 / 5` | 充能 140 | `4182645106` | — |
| `B_tick7_post_expiry`（过期后单击） | B / gen 2 | 7 | 165 | `(264, 712)` | 5 | `1 / 6` | 充能 165 | `2756305319` | — |
| `A_restored_initial` | A / gen 3 | 0 | 0 | `(360, 640)` | 0 | `0 / 0` | 得分 0 | `1558261423` | `a_restored.png` |
| `A_restored_tick1_idle`（清空 B 队列） | A / gen 3 | 1 | 0 | `(360, 640)` | 0 | `0 / 0` | 得分 0 | `1558261423` | — |
| `A_restored_tick2_touch`（真实触控） | A / gen 3 | 2 | 10 | `(376, 640)` | 1 | `1 / 1` | 得分 10 | `2481650740` | — |

### 3. 单页、资源与泄漏不变量

- **单页与网络请求核对**（`chrome_run/requests.txt`）：`page_load_count == 1`、`instances == 1`；`index.html`、`swap_driver.js`、`host_bridge.js`、`C41.js`、`C41.wasm` 各仅加载 **1** 次；`A.nvprog` 加载 2 次（初始 + 切回），`B.nvprog` 及 4 个负例 `.nvprog` 各加载 1 次；`.das` 源码请求 **0** 次，拒绝/异常请求 **0** 次。
- **真实触控**：3 次 CDP `Input.dispatchTouchEvent` 均收到 `isTrusted=true, pointerType="touch", hit=1, duplicate=0`（派发耗时 18.065 / 13.105 / 13.100 ms）；按钮外点击 `(12, 12)` 命中 0。
- **内存与零泄漏**：全程 WASM 线性内存恒定 `33,554,432 B`，Foundation 活动内存恒定 `320,000 B`；Chrome 进程树采样 36 点峰值 RSS `655,609,856 B`；退出时 `_nova_shutdown() == 0`、`_ui_close() == 0`（0 个 RmlUi 几何残留）、`glGetError() == 0`、`_release_graphics() == 0`（0 个 Foundation 活动块/字节/非法释放/跨上下文释放）。
- **原始证据留存**：`C:/AA/.temp/NovaEngine/c41_swap/` 下完整保留 `summary.json`、`writer/build_writer.log`、`writer/commands.jsonl`、`bundles/bundle_meta.json`、`chrome_run/{raw.json,requests.txt,rss.json,chrome.log,driver.log,a_initial.png,a_after_touch.png,b_initial.png,b_active.png,a_restored.png}`。

## 判定、边界与复现

- **判定**：**通过**。已证明 `800,885 B` Brotli（< 1.2 MB）的封存 `C41.wasm` 零改动即可在真实 Headless Chrome WebGL2 单页内完成 `A → 坏信封/错绑定拒载(A 继续) → 独立新玩法 B → 切回 A` 动态热换包。
- **已知边界**：
  1. 本测试验证桌面 Chrome 158 Headless WebGL2（ANGLE/D3D11/RTX 2070），不含微信小游戏真机、WXWebAssembly、iOS/Android 真机内存与触控时延外推。
  2. 路径 A 不改动 `C41.wasm`，故 B 玩法状态导出限定在既有 `nova_read(0..5)`；若未来需暴露 `reserved` 字段（`nova_read(6)`）以跑完整 `relay.das`，属路径 B 的极小增量导出扩展。
  3. 离线序列化器校验的是本地受控信封摘要（FNV-1a 64 + 绑定/布局摘要），发布环境需叠加签名认证。
- **一键复现命令**（在 `C:/AA/tools/GameEngine` 下执行）：

```powershell
python -B tests/c41_swap/verify.py
```

如需强制重建离线 wasm32 `.nvprog` 序列化器（忽略缓存）：

```powershell
python -B tests/c41_swap/verify.py --rebuild-writer
```

## 仓库检查

在 `C:/AA/tools/GameEngine` 下实跑：
- `python scripts/check_docs.py`：`OK 142 documents, 7 PRDs, 14 ADRs, 8 specs, 58 requirements, 58 scenarios, 58 tasks, 13 experiments, 446 execution units`（退出码 `0`）。
- `python -B -m unittest discover -s scripts -p "test_*.py"`：`Ran 43 tests in 9.487s — OK`（退出码 `0`）。
- 写入范围核对：仅新增 `tests/c41_swap/` 8 个文件，未改动 `probes/` 及 `M0-WEBGL-COMBINED/active/shell/`。
