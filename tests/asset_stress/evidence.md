# M3/M4 资产并发加载与烘焙增量一致性压力专项证据

2026-12-15 · `tests/asset_stress/` · 对应 [资产规范](../../docs/asset.md)、[运行时资产验收](../../engine/asset/evidence.md)、[离线烘焙验收](../../tools/asset_baker/evidence.md)、[C++ 编码规范](../../docs/engineering/CPP_STYLE.md) 与 [ADR-0012](../../docs/adr/0012-stl-boundary.md)。

- **写入范围**：仅新建目录 `tests/asset_stress/`（`CMakeLists.txt`、`sanitizer_probe.cpp`、`test_asset_stress.cpp`、`test_cook_stress.cpp`、`verify.py`、`evidence.md`），零改动 `engine/asset/`、`tools/asset_baker/`。
- **仓外临时构建与日志**：`C:/AA/.temp/NovaEngine/asset_stress/`（含 `summary.json`、四档构建目录、链接图、日志与烘焙发布对照树）。

---

## 1. 环境、门禁与复现命令

| 工具 | 实测版本 |
| --- | --- |
| MinGW C++ (Native x64) | `g++.EXE (GCC) 15.1.0` |
| Emscripten C++ (wasm32) | `emcc 3.1.41 (71634e036d20209a5d81c2b2171e145b44de1e12)` |
| CMake / Ninja | `cmake version 3.27.0-rc4` / `Ninja 1.13.1` |
| Node / Python | `v26.8.1` / `Python 3.11.0` |

```powershell
# 全量复现（ADR-0012 扫描 + 检测器自检 + 4 档双端构建与实跑 + 21 资产 DAG 烘焙对照与环检测）
python -B tests/asset_stress/verify.py --output C:/AA/.temp/NovaEngine/asset_stress

# 仓库文档 / STL / 脚本回归检查
python scripts/check_docs.py
python -B -m unittest discover -s scripts -p "test_*.py"
```

### 1.1 ADR-0012 零 STL 与依赖边界校验

- 自有源码静态扫描（`sanitizer_probe.cpp`、`test_asset_stress.cpp`、`test_cook_stress.cpp`）：零禁用 STL 容器/字符串/算法/流头，仅使用 Foundation 容器（`Array`、`String`、`StringView`、`Span`、`Unique`、`HeapAllocator`）及 ADR-0012 允许的语言/同步原语（`<atomic>`、`<utility>`，Native 下 `<thread>`/`<mutex>`/`<condition_variable>`）。
- 编译选项核对（`compile_commands.json`）：Release 档含 `-std=c++20 -O2 -Wall -Wextra -Werror -fno-rtti -fno-exceptions`；Sanitizer 档含 `-std=c++20 -O1 -Wall -Wextra -Werror -fno-rtti -fno-exceptions -fsanitize=<mode> -fno-sanitize-recover=all -g`。
- 符号与导入核对：
  - Native `nm -C` 核对 `libnova_asset.a` 与 `libnova_cook_reader.a` 零 STL 容器符号；
  - Native `objdump -p` 核对 `asset_stress_runtime.exe` 与 `asset_stress_cook_reader.exe` 仅导入 `kernel32.dll` 和 `msvcrt.dll`；
  - 四档 `.map` 链接图均无窗口、GPU 驱动、UI、脚本、音频或物理库污染。

### 1.2 Sanitizer 检测器自检（`sanitizer_probe.cpp`）

| 目标工具链 | 检测器 | 状态 | 缺陷样本退出码 | 干净对照退出码 | 实测诊断 / 链接器原文 |
| --- | --- | --- | ---: | ---: | --- |
| MinGW x64 (`g++ 15.1.0`) | UBSan (`-fsanitize=undefined`) | **UNAVAILABLE** | N/A | N/A | `F:\w64devkit\bin/ld.exe: cannot find -lubsan: No such file or directory` |
| MinGW x64 (`g++ 15.1.0`) | ASan (`-fsanitize=address`) | **UNAVAILABLE** | N/A | N/A | `F:\w64devkit\bin/ld.exe: cannot find -lasan: No such file or directory` |
| Emscripten wasm32 (`em++ 3.1.41` + Node) | UBSan (`-fsanitize=undefined`) | **LIVE** | `1` | `0` | `sanitizer_probe.cpp:9:28: runtime error: signed integer overflow: 2147483647 + 1 cannot be represented in type 'int'` |
| Emscripten wasm32 (`em++ 3.1.41` + Node) | ASan (`-fsanitize=address`) | **LIVE** | `1` | `0` | `==42==ERROR: AddressSanitizer: heap-buffer-overflow on address 0x138007b4 ...` |

---

## 2. 运行时并发、换世界隔离与损坏拒载压力（`asset_stress_runtime`）

### 2.1 四档构建跨端一致性与零泄漏结果

| 构建配置 | 总检查数 | 确定性指纹 (`FNV-1a64`) | 活跃分配数 / 字节 | 泄漏数 | 耗时 |
| --- | ---: | --- | --- | ---: | ---: |
| `native` (MinGW x64, 16 原生线程) | `154,812` | `5f97b8161861e6c1` | `0 / 0` | `0` | `0.297 s` |
| `wasm` (Emscripten wasm32 + Node) | `154,812` | `5f97b8161861e6c1` | `0 / 0` | `0` | `1.125 s` |
| `wasm_undefined` (wasm32 UBSan) | `154,812` | `5f97b8161861e6c1` | `0 / 0` | `0` | `0.531 s` |
| `wasm_address` (wasm32 ASan) | `154,812` | `5f97b8161861e6c1` | `0 / 0` | `0` | `2.844 s` |
| `native` 连续 5 次多线程复跑 | `154,812 × 5` | 全部 `5f97b8161861e6c1` | 全部 `0 / 0` | `0` | `0.359–1.204 s` |

所有 4 档配置与 5 次原生多线程复跑的标准输出逐行一致，Foundation `HeapAllocator` 结束时 `ActiveCount == 0`、`ActiveBytes == 0`、`InvalidDeallocationCount == 0`、`CrossContextDeallocationCount == 0`。

### 2.2 分场景覆盖指标

1. **场景 ① 高并发同资产多读者请求去重与单读者中途取消仅退自有租约（`S1_CONCURRENCY`）**：
   - `rounds=200` 轮 16 读者并发争抢同一 `(AssetKey, Content)`（Native 使用 `ParallelRunner` 16 原生线程条件变量齐发，WASM 交错 16 读者）：总计 `requests=3,200` 次请求，`starts=300`（每轮首发严格 `calls==1` + 100 轮全取消后重试 1 次），第 17 位订阅均返回 `OutOfCapacity`（`overflow_rej=200`）。
   - 偶数 100 轮：7 名读者在 `Complete` 前并发取消、6 名读者在 `Complete` 暂存后取消（累计 `partial_cancels=1,300`），重复取消返回 `StaleLease`；只要仍有活跃读者，加载与 `PendingBytes()` 保持有效，其余 3 名读者在 `Publish` 后均取得完整载荷。
   - 奇数 100 轮：`Complete` 暂存后前 15 名读者依次取消期间候选字节持续保留，仅第 16 名末读者取消时归零 `PendingBytes()==0` 并中止加载（`full_aborts=100`），旧活跃版本未受破坏，随后重试发布成功。
   - 另含 `storm_waves=40` 波 8 资产/变体 16 线程并发风暴，验证 `ReadLease` 在版本更新、`Reclaim(UINT64_MAX)` 及 `AssetManager` 析构后仍保持旧快照只读有效且最终释放归零。
2. **场景 ② 世界销毁 / 会话切换后过期水合完成回调安全拒载且零污染新世界（`S2_WORLD_SWITCH`）**：
   - `cycles=64` 轮 `BundleRuntime` 在 `game.a` / `game.b` / `game.c` 间高速往返切换，每轮切走前均留下在途 CPU 加载与 GPU `UploadTicket`，切入新世界后回放历史所有已销毁世界的过期票据：
     - 累计拒载过期 CPU 回调/失败/发布/取消 `stale_cpu_rej=14,118`（均返回 `StaleLease`）；
     - 累计拒载过期 GPU `UploadTicket` `stale_gpu_rej=2,020`（均返回 `StaleLease`）；
     - 累计拒载跨世界/跨会话旧句柄 `stale_handle_rej=2,017`（均返回 `InvalidHandle`）；
     - 单字段伪造票据（分别微调 `session`、`mountEpoch`、`world`、`sequence`、`generation`）全部拒载 `forged_domain_rej=5`；
     - 周期性注入 3 类切换失败（纹理尺寸不符、错误租约、GPU 提交失败）回滚 `rollbacks=12`，原活跃世界、实体分数/变换、纹理句柄与 `LiveTextureCount` 零变化；
     - 独立跨会话管理器重建同槽位复用、A/B/C/D 乱序重载与 4 设备连续 `Hydration::Rebuild`（`device_rebuilds=3`）全部通过，退役设备资源与延迟释放队列均清零。
3. **场景 ③ 损坏摘要 / 载荷拒载且原活跃资产不受影响（`S3_CORRUPTION`）**：
   - 预加载并发布全部 6 种 `AssetType`（`Blob`、`Texture 4×4`、`Scene`、`Script`、`UIDocument`、`UIStyle`）及已水合 GPU 纹理与预持有 `ReadLease`。
   - 注入：`bit_flips=120`（含 72 字节纹理逐偏移单比特翻转与 5 类非纹理字节翻转）、`digest_tamper=4`、`size_tamper=6`（空/1B/仅 4B 头/截断/超长）、`magic_tamper=6`（重算合法摘要的伪造魔数）、`dim_overflow=8`（含 `0×4`、`4×0`、`4097×1`、`65535×65535` 像素字节溢出陷阱与尺寸失配）、`budget_oom=2`（`pendingBytes` 预算超限与无分配器 OOM）。
   - 每次拒载后核对 `live_checks=20`：`PendingBytes()==0`、原 v1 保持 `State::Loaded`、预持有与新 `Acquire` 租约逐字节不变、GPU `Hydration::Visual()` 仍为原 4×4 句柄、场景实体分数与坐标不变；首载损坏保持 1×1 占位纹理且重试恢复成功；整轮攻击结束后合法 v2 升级成功。

---

## 3. `asset_baker` 增量烘焙一致性与环状依赖精确报错

在隔离目录通过 `tools/asset_baker/baker.py` CLI 构造 **21 资产多菱形依赖 DAG**（6 纹理、4 图集、4 材质、4 预制体含共享基类与双变体、3 场景含独立菜单子图），在全部 3 种目标配置（`windows_vulkan`、`web_webgl2`、`minigame_wx`）逐项验证增量烘焙与独立全新冷烘焙（`--clean` + 空缓存 + 空输出目录）输出 **SHA-256 逐字节一致**（含 `cooked_manifest.json`、`tree` 摘要与全部 21 个 `.bin` 产物）。

### 3.1 增量烘焙 vs 独立全量冷烘焙逐字节对照（21 资产 DAG）

| 目标配置 | 场景 | 增量重建 / 命中 | `cooked_manifest.json` SHA-256（增量 == 冷全量） | 版本树 `tree` SHA-256（增量 == 冷全量） |
| --- | --- | :---: | --- | --- |
| `windows_vulkan` | 4A 单源叶变更 (`ui_icon.png`) | `5 / 16` | `3991ba4f28af07a36dd4886cc7722ccf65e7305327772c99feee8707f74a59d1` | `90744b62466804dc43eb164d327675068fe5e73db7fdfa0b6e98c266ca8bf636` |
| `windows_vulkan` | 4B 共享菱形依赖 (`tile_grass.png`) | `7 / 14` | `8e990c3b25ee0e4bb9a15ec6f5796dc7ee2fbb5b1c417570c6e2f9907a0b495e` | `d35ed8ca6afa47a9b2cbd46264c67a6e9cb98274fc2d86987e4b4a3e57b5a476` |
| `windows_vulkan` | 4C 共享纹理+基类预制体 v2 变基 | `7 / 14` | `24485d09de8c60b2a2f33d5dda2eddc16e27fda7dc432760c852e30d50f1b613` | `d455f54b15f65bc0db83159e8b747bbc771e07a1c56582b7594cabbdc6490576` |
| `windows_vulkan` | 4D 移动+损缓存恢复+中断回滚后终版 | `0 / 21`（注） | `b1bf111d0ce4c6f4713b9a791af1e01687de63de5f5447c4f69fba6a608ad9e6` | `fcc1d14dffb27223777fa9013fdd2c3053f3bb2e67683605edb64d66a6dd011d` |
| `web_webgl2` | 4A 单源叶变更 (`ui_icon.png`) | `5 / 16` | `ae7bf483ab2ada3e5bf978a51fd25229a7e65adb65399b24211e52efff278862` | `90744b62466804dc43eb164d327675068fe5e73db7fdfa0b6e98c266ca8bf636` |
| `web_webgl2` | 4B 共享菱形依赖 (`tile_grass.png`) | `7 / 14` | `bfd318ab84197bfc30e8c341f93610f8a167b3a4581d194b4ee7b10224334f48` | `d35ed8ca6afa47a9b2cbd46264c67a6e9cb98274fc2d86987e4b4a3e57b5a476` |
| `web_webgl2` | 4C 共享纹理+基类预制体 v2 变基 | `7 / 14` | `adfaac5112af53fe3deb4c93474f0b72da142db77e3a85acca5acf15a52c0937` | `d455f54b15f65bc0db83159e8b747bbc771e07a1c56582b7594cabbdc6490576` |
| `web_webgl2` | 4D 移动+损缓存恢复+中断回滚后终版 | `0 / 21`（注） | `3ae8779e8ff8bbde1f99c24ce57cba0093f92aad33976a5f1b83aa7f4329a1d6` | `fcc1d14dffb27223777fa9013fdd2c3053f3bb2e67683605edb64d66a6dd011d` |
| `minigame_wx` | 4A 单源叶变更 (`ui_icon.png`) | `5 / 16` | `989ff65f26bad7763d8b12091a92e6197a01514fe96f21aff262ec5ab37c4831` | `90744b62466804dc43eb164d327675068fe5e73db7fdfa0b6e98c266ca8bf636` |
| `minigame_wx` | 4B 共享菱形依赖 (`tile_grass.png`) | `7 / 14` | `2d2c3f6072114ba20793fb9096e1ef137c62bf5749b804df889a34b87f781725` | `d35ed8ca6afa47a9b2cbd46264c67a6e9cb98274fc2d86987e4b4a3e57b5a476` |
| `minigame_wx` | 4C 共享纹理+基类预制体 v2 变基 | `7 / 14` | `e43a7be156c6353995e8eb90ffc0ea6c830ef13c7bb8fd60436f61c8a5d725d7` | `d455f54b15f65bc0db83159e8b747bbc771e07a1c56582b7594cabbdc6490576` |
| `minigame_wx` | 4D 移动+损缓存恢复+中断回滚后终版 | `0 / 21`（注） | `d2092d483fc37a65eb367e60d26597e73a184eb9237b8e2df1d5c03b007f2262` | `fcc1d14dffb27223777fa9013fdd2c3053f3bb2e67683605edb64d66a6dd011d` |

> 注：4D 中先验证 `baker.py move` 21/21 命中且清单不变、单缓存损坏仅重建该 1 项并恢复一致；随后修改 `enemy.png` 并以 `--fail-last` 在提交前中断（退出码 `2`、`code=interrupted_before_commit`），已发布根目录树哈希零变动，而内容寻址缓存已保留本次合法中间产物，故随后正常提交 21/21 命中且与全新冷烘焙逐字节一致。

### 3.2 双端 C++ `CookedBundle` 实读对照（`asset_stress_cook_reader`）

对上述 3 个目标配置最终版分别在**增量输出目录**与**独立全量冷烘焙目录**运行全部 4 档 C++ 读者（共 `3 × 2 × 4 = 24` 次独立运行），核对清单解析、全部 21 项 SHA-256 校验、4 个图集 UV/尺寸、4 个预制体变基覆盖字段及每产物首/中/尾单字节篡改与截断拒载（每次 94 项篡改拒载，0 泄漏）：

| 目标配置 | 增量 vs 冷全量 × 4 档构建 (`native` / `wasm` / `wasm_undefined` / `wasm_address`) | 共同 C++ 读取指纹 (`FNV-1a64`) | 泄漏数 |
| --- | --- | --- | ---: |
| `windows_vulkan` | 8 / 8 全部一致 | `36683f8670f788e0` | `0` |
| `web_webgl2` | 8 / 8 全部一致 | `d3ede1baf6784a29` | `0` |
| `minigame_wx` | 8 / 8 全部一致 | `76532e91cd15c840` | `0` |

### 3.3 环状依赖路径精确报错（5 种拓扑）

全部 5 组用例 CLI 均退出码 `2`，stderr JSON 返回 `code="dependency_cycle"`、精确有序路径 `chain` 与完整 `guids` 链，且绝不改动先前已发布的 `cooked_manifest.json` 与 `versions/` 目录：

| 用例 | 实测精确报错路径 (`chain`) | 已发布目录零破坏 |
| --- | --- | :---: |
| `self_cycle`（自环） | `tex/independent_logo.png -> tex/independent_logo.png` | 是 |
| `direct_2node`（2 节点直环） | `atlases/world.atlas -> materials/world.material -> atlases/world.atlas` | 是 |
| `cross_layer_3node`（跨层 3 节点环） | `atlases/chars.atlas -> materials/hero.material -> prefabs/hero_variant.prefab -> atlases/chars.atlas` | 是 |
| `deep_5node`（跨 5 层深环） | `atlases/world.atlas -> materials/world.material -> prefabs/actor_base.prefab -> prefabs/hero_variant.prefab -> scenes/level_main.scene -> atlases/world.atlas` | 是 |
| `disconnected_subgraph`（独立未引用子图环） | `extra/orphan_a.material -> extra/orphan_b.material -> extra/orphan_a.material` | 是 |

---

## 4. 适用边界与已知缺口

1. **Windows Native ASan/UBSan 缺口**：宿主 `w64devkit`（MinGW GCC 15.1.0）未提供 `libasan`/`libubsan`，已由自检确认并如实记录为 `UNAVAILABLE`；所有自有代码与运行时/读取库路径均已在自检确认 **LIVE** 的 Emscripten 3.1.41 wasm32 ASan 与 UBSan 上全量实跑通过且 0 泄漏。
2. **GPU 后端边界**：水合与设备重建测试使用 `rhi::NullDevice` 验证上传环字节、提交令牌、设备代次隔离与延迟回收清零，未覆盖真实 Vulkan/WebGL2 GPU 像素回读或硬件设备丢失。
