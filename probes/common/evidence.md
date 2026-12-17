# TEST-001-00 本机双端空壳

2026-12-14，Codex 执行，独立复核待安排。对应 [TASK-001-00](../../specs/001-m0/tasks.md)、FR-001-00、PRD-001，服务于 P0-1 和 P0-2。基线为该表所列父仓库提交加未跟踪文件，初始清单见 `20261214-01/initial.json`。全程未占用设备。

## 条件与复现

按[共用契约](../../specs/001-m0/contracts/README.md)在 60 Hz 逻辑步上从 tick 0、分数 0 和 (360,640) 开始。无随机数、无墙钟输入。每步六个整数要求完全一致。对照宿主执行 A，每次点击增加 10 分并右移 16。相同步重复点击按序处理。仅使用 [input.json](input.json)，SHA-256 为 `a6c86e3b76a6a27f26d3e0e8fe49177b5b470975b1f79280a17b316d14741aee`。

Windows 10 19045、Python 3.11.0 x64、CMake 3.27.0-rc4、Ninja 1.13.1、MinGW GCC 15.1.0、objdump 2.44、Emscripten 3.1.41、Node 26.8.1、Brotli 1.2.0。Release C++20，最终 -O2，无 LTO、异常、RTTI 或显式 SIMD 开关。两次使用新构建目录，沿用本机 Emscripten 系统库缓存。命令在 GameEngine 执行。

```powershell
$root = 'C:/AA/.temp/NovaEngine/TASK-001-00'
python -B probes/common/run.py --output "$root/20261214-03"
python -B probes/common/run.py --output "$root/20261214-04" --compare "$root/20261214-03"
python -B -m unittest discover -s probes/common -p "test_*.py"
```

运行 01 为工具链冒烟，02 为首轮回放，03 和 04 为加入重建核对后的正式对照。各批原始记录留在本机。复测用[测试指南](../../docs/engineering/TESTING.md)的新目录命令。03、04 的 manifest.json 分别为 `11170c9a68ebfc13beb3fe36d824b96036974a5890921daf404c7584a6c0d9e5` 和 `3fa97d73a3211477ca3de4e3e55429b635d7fad70a3962c08fba13a5765cdef4`。构建路径进入 CMake 缓存和编译命令，清单分批保留。两端的链接图、编译命令、缓存和轨迹在 native/ 与 wasm/，根目录 commands.log 含实际命令，cases.json 逐行对应 results.json 的返回值。

## 判定

| 检查 | 03 与 04 的观测 |
| --- | --- |
| Windows x64 DLL 与 Node wasm32 | 各 6 局、70 步，含边界共各 4185 次返回值比对通过。两端 results.json SHA-256 均为 `ab00c74c2002347ba2fa46997e5ee01b8411cfa9fcfed4ce31807835bec95e46` |
| 导出和交接 | 两端均有 nova_reset、nova_step、nova_read。每批分别读取 daScript 与 RmlUi 的锁项，清单摘要和逐步输入一致。未链接第三方库 |
| 正例与恢复 | 10、13 步点击后分别为 10 分、x=376 和 20 分、x=392。拒绝未初始化、重复步、跳步、负数、超量、非法字段与第 3601 步。超量拒绝后原步可重试，重置后首次点击仅产生一次事件 |
| 干净重建 | DLL 37386 B、WASM 578 B、单文件 Brotli 351 B（quality 11、lgwin 22）。三项和两端轨迹在两次运行间逐字节一致 |
| 驱动单测 | 7 项通过，包括篡改输入、依赖锁和构建产物，以及定位首个差异 |

[锁](baseline.lock.json)中 daScript 采用脚本规格 §5.1 的候选，RmlUi 采用 6.1 标签解引用后的提交。已用 git ls-remote 和对应上游文件核对提交、许可、候选选项。两库均无本地补丁。接入前仍须查实际构建、运行时绑定与链接图。

本批只验证无图形、无脚本、无 UI 的实验入口。GPU、DPR、温度、功耗、联网、微信基础库、启动和内存均未测。尚无共同图形路径，以上字节不能填入路线图 §2.2 成本矩阵或用于判定 1.2 MB。未封存、未编写新题。下一步由独立复核人检查源文件与双端重建，再交脚本与 UI 各自接入。

## 2026-12-14 编码规范调整后复测

Codex 按[测试指南](../../docs/engineering/TESTING.md)复测。源文件中调整内部链接、命名、错误分支和不抛异常声明。v1 导出、输入、锁、构建参数和回放驱动保持不变。沿用上面的主机和版本，另用隔离安装的 clang-format 与 clang-tidy 18.1.8，未加入引擎依赖。

- 原始目录为 `C:/AA/.temp/NovaEngine/TASK-001-00/20261214-style-larjsr/`。原源码副本 `shell.before.cpp` 在两项检查中均退出 1，静态检查定位四处缺少花括号。新版格式、MinGW x64 和 wasm32 目标静态检查退出 0。
- 驱动单测 7 项通过。新建 `first`、`second` 两个目录运行构建和回放，第二次用 `--compare` 对照第一次。两次清单 SHA-256 分别为 `da3159713cda46997a737c649e93ae539364a3b87d28df2e4170b47212043923` 和 `055246d58904cbf19735061d579175ea9b0960e969ae6a4efa88843600d0e153`。两次二进制、压缩文件和轨迹逐字节一致，每次两端各通过 4185 次比较。
- 与旧批 04 单独比较，`cases.json` 和两端 `results.json` 均相同。WASM 578 B、Brotli 351 B，内容未变。Windows DLL 由 37386 B 变为 36846 B，当前 SHA-256 为 `c757bc23594fe0e66599911d567362965a185dcd04bce9fb076a2ef10921c1d9`。仅报告空壳产物差异。独立复核待安排，真机及真实依赖的未测项不变。

## 2026-12-14 全面禁用 STL 后的复测

Codex 复测 TASK-001-00。沿用以上 Windows x64、MinGW GCC 15.1.0、Emscripten 3.1.41、Node 26.8.1 和 Python 3.11.0。按 [ADR-0011](../../docs/adr/0011-no-stl.md) 更换整数头，移除显式静态链接选项，编译和链接分别加 `-nostdinc++` 与 `-nostdlib++`。未更改 v1 接口、依赖锁、输入和回放预期。原始目录为 `C:/AA/.temp/NovaEngine/TASK-001-00/20261214-nostl-nheryk/`。

在 GameEngine 按[测试指南](../../docs/engineering/TESTING.md)运行禁用头反例、传递头检查、Clang 检查和驱动单测。初测目录为 `build1` 和 `build2`。驱动增加链接检查后按以下参数重新建立两份正式清单，复跑用新目录。两条构建均预期退出 0。

```powershell
$batch = 'C:/AA/.temp/NovaEngine/TASK-001-00/20261214-nostl-nheryk'
python -B probes/common/run.py --output "$batch/audit1"
python -B probes/common/run.py --output "$batch/audit2" --compare "$batch/audit1"
```

| 检查 | 实测 |
| --- | --- |
| 编译拒绝 | 两端包含禁用容器头均退出 1，空壳传递头只有编译器与 C 兼容头。格式和两端静态检查通过。 |
| 链接 | 驱动单测 8 项通过。旧批 `first` 的 MinGW 链接图含标准库归档加载记录，被新检查拒绝。新批两端链接图均通过。Windows DLL 只导入 KERNEL32.dll、msvcrt.dll。 |
| 重建 | 两批各 6 局、70 步，每端 4185 次比较通过。DLL 36846 B、WASM 578 B、Brotli 351 B、用例与两端轨迹在两批之间及与旧批 `first` 之间逐字节相同。旧链接图列出归档不等于产物使用了其中的代码。 |
| 清单 SHA-256 | `audit1` 为 `839fb24d71b5b2ad021392c56e1dedd320eca6e2d7182f353b4705c70d70e5ff`，`audit2` 为 `c53c632d0b70653cd5965e6250bb7883a36f7c7fba5a1432f2a2db25092bfef9`。 |
| 独立故障实验 | [PAL §5.1](../../docs/platform.md) 记录原异常方案的链接失败和显式状态码路径的恢复。该实验未并入空壳。 |

独立复核、第三方源代码及预编译依赖审计、真机与完整引擎仍未完成。脚本和 UI 消费者不得沿用旧批作为新禁令下的通过证据。

## 2026-12-15 独立复核记录（PASS）

由独立复核协作者（`Independent Reviewer M0 Base`，非原实现者 Codex）在只读审查仓库源码并在隔离目录 `C:/AA/.temp/NovaEngine/TASK-001-00/review-20261215/` 完成全量复测，结论：**PASS**。

- **命令与通过项**：`check_docs.py`（exit 0）、`scripts/test_*.py`（43/43）、`probes/common/test_*.py`（8/8）、`-nostdinc++` 禁用头反例（`g++`/`em++` 均 exit 1）、`-M` 传递头核验（零 C++ STL 头）、隔离版 `clang-format` / `clang-tidy 18.1.8` 双目标检查与反例均按预期通过。
- **双端重建与跨批比对**：新建 `review-20261215/first` 与 `review-20261215/second`（`--compare`）复测通过，并与原 `20261214-nostl-nheryk/audit1`、`audit2` 交叉比对：`nova_m0.dll`（36846 B，仅导入 `KERNEL32.dll`、`msvcrt.dll`）、`nova_m0.wasm`（578 B）、`nova_m0.wasm.br`（351 B）、`cases.json`、两端 `results.json`（各 4185 次比较）及两端 `.map` 链接图全部逐字节一致。
- **消费者交接基线**：`replay.consume()` 在 `review-20261215/first` 上对 `daScript` 与 `RmlUi` 均通过，且篡改锁/输入/产物/非 40 位提交/复用输出目录 9 项负例全部被拒。本批正式交接清单目录为 `C:/AA/.temp/NovaEngine/TASK-001-00/review-20261215/first`，`manifest.json` SHA-256 为 `42ff478461e763f755e49596ae2143676fedef7608b30b78b23660acb82a2bfa`。
- **明确未覆盖范围**：本批不含真实 GPU/Vulkan/WebGL2、微信真机基础库或第三方库实际链接，空壳字节数不用于 1.2 MB 预算判定。
