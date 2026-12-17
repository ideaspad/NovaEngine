# TASK-005-07 离线资产烘焙与运行时读取

## 2026-12-15 · COOK-03、COOK-06 容量复核

旧版扫描器遇到第 257 项资产会报 `asset_limit`。旧版读取器一次预留 256 项，Foundation 的 `Array::TryPushBack` 在容量耗尽时返回失败。清单还受 1 MiB 限制。下文原始实验记录中的容量和检查项数针对该旧版。

本轮沿用 v1 字段、排序、缓存键、二进制载荷和公开函数签名。新读者按实际行数一次分配表，使用 Foundation 的 GUID 索引核查顺序与重复项。`CookedBundle` 私有布局改变，所有使用方需要随库重新编译。先升级读者，再发布大型包。回退到旧读者时同时切回旧版范围内的发布目录。

单包保护限额为 16,384 项、每项 64 个直接依赖、清单 32 MiB、每个源文件和产物 128 MiB。源文件总量及产物总量各 1 GiB，源侧元数据共 32 MiB。既有项目若超过新增总量限制须拆包，超限不会替换已有发布索引。此处的字节数约束输入和产物，不能据此推断进程峰值或小游戏可用预算。烘焙器按最后一次依赖消费释放中间结果，仍会持有源字节、依赖表、清单和解码临时对象。单页图集和未压缩 RGBA8 的限制维持原状。

复测命令为 `python -B tools/asset_baker/verify.py --output C:/AA/.temp/NovaEngine/fix1215/asset/full`。保留以下三组旧夹具及失败恢复，另增 1,100 个材质文件与侧车，按反向 GUID 建立深链，每项至多引用其后 48 项。在真实文件系统执行冷烘焙、缓存重用与两端逐项读取，交叉核对完整性、单字节损坏、前向依赖、重复标识、超量与释放。另在 Python 中验证 16,384 项图的排序与环诊断，以及超预算时原发布树不变。

本轮 Windows x64 MinGW 15.1.0 实测通过。Python 测试 17/17。独立生成的 `C:/AA/.temp/NovaEngine/fix1215/asset/parallel/large-out` 清单 1,244,890 B，SHA-256 为 `83d276146073bab622ee08206c1eef30695a8d40648f6edb615183d1f5f05c26`。在该目录运行 `../../full/reader-native/nova_cook_reader_tests.exe windows_vulkan 1108`，实际读取 1,108 个产物，11,148 项检查通过，指纹 `3b4ca407771c43c6`，分配器归零，见 `../../parallel-native.log`。此处仅按实际执行的驱动和目标计数，16,384 项是依赖图测试规模。

同目录运行 `node ../../reader-wasm/nova_cook_reader_tests.js windows_vulkan 1108`，Emscripten 3.1.41 / Node 26.8.1 实际读取同一批文件，11,148 项检查通过。输出 `../../parallel-wasm.log` 和 Windows 原生输出逐行一致。原有三个配置各 8 项资产在两端分别通过 119 项检查，以下三组旧摘要、指纹不变，三次发布中断后继续使用上一版。以上均为 CMake 常规目标，未覆盖真实 GPU 或手机宿主。额外尝试 `em++ -O1 -nostdlib++` 直接链接测试驱动时缺少 `operator delete(void*)`，未形成可执行文件。该参数只用于严格空壳对照，不属于常规读者目标。

## 首次复核记录

2026-12-15。对应 PRD-001、FR-005-07、TEST-005-07、E09 与 COOK-01 至 COOK-06。父仓库 `C:/AA/tools` 位于 `339b0396f23a4b65b6634369a35c7524168d9f9b`，开始时 GameEngine 有 617 个未跟踪文件。原先没有 `tools/asset_baker/` 和 `engine/asset/cook/`。源码仅写入上述两个目录。

## 复现命令

在 GameEngine 根目录运行，PATH 需包含 Python 3.11+、CMake、Ninja、MinGW GCC、Emscripten、Node、nm 和 objdump。Python 工具只使用标准库。

```powershell
$env:PYTHONDONTWRITEBYTECODE=1
python -B tools/asset_baker/verify.py --output C:/AA/.temp/NovaEngine/TASK-005-07/cook-20261215
python -B -m unittest discover -s tools/asset_baker -p "test_*.py"
python scripts/check_docs.py
python -B -m unittest discover -s scripts -p "test_*.py"
```

四条命令均退出 0。Python 3.11.0 烘焙器测试 15/15 通过，文档检查覆盖 142 份文档，仓库脚本测试 43/43 通过。Windows x64 MinGW GCC 15.1.0 和 Emscripten 3.1.41 wasm32 / Node 26.8.1 均通过公开头独立编译。两个目标分别读取三种配置，每次 111 项检查，6 次均零泄漏。原生程序仅导入 KERNEL32.dll 和 msvcrt.dll。

输出根下的 `latest.txt` 记录本次隔离目录名。该目录包含夹具源树、共享缓存、各目标的全量与增量发布目录。根下 `results.json` 汇总各配置摘要，`<profile>_updated.log` 为命中与重建列表，`<profile>_interrupted.log` 为故障点，`native_<profile>.log` 与 `wasm_<profile>.log` 为中断后实际运行结果。

## 使用与格式

- 首次登记可运行 `python -B tools/asset_baker/baker.py register SOURCE hero.png Texture`。可用 `--guid 0x01` 指定非零 64 位十六进制 GUID，重复传入 `--dep` 声明强依赖。提交源文件及其同名 `.meta`。导入设置保存在其中的 `import` 对象，文件名不参与构建键。
- 运行 `python -B tools/asset_baker/baker.py move SOURCE hero.png art/player.png` 同步移动源图和侧车。外部工具移动时也需带上侧车。只移动源图会明确报告源缺失。
- 运行 `python -B tools/asset_baker/baker.py cook SOURCE --profile windows_vulkan --cache CACHE --output OUTPUT` 发布。三个目录必须互不包含。可选 `--clean` 强制重建，`--fail-last` 在最后一项写入暂存区后注入失败。
- 运行时先读取 `cooked_manifest.json`，调用 `CookedBundle::Parse` 解析 v1 规范 JSON，再按 `versions/<tree>/<guid>.bin` 获取每个文件，调用 `Verify` 检查长度、SHA-256 和类型结构。GUID 文件名为 16 位小写十六进制。清单文本和二进制原始字节均由调用方持有，须覆盖相应视图的使用期。
- 纹理采用 NRG1 加小端 u16 宽高与直通 RGBA8。NAT1 图集含 u16 宽高、u32 预乘标志、u32 图块数，每个条目为 u64 GUID 与四个 u16 像素坐标及尺寸，后接 RGBA8。读者由像素矩形推导归一化 UV。NPF1 包含 u64 基础 GUID、u32 基础版本与字段数，逐字段记录 u64 稳定 ID、类型、覆盖标志、u32 字节长度和值。支持布尔、i64、有限 double 和 UTF-8 字符串。Material 和 Scene 为规范 JSON，依赖在发布清单中记录。

## 分项验证

| 编号 | 实测 |
| --- | --- |
| COOK-01 | 移动 hero.png 至 art/player.png 后 GUID 与清单保持一致，8 项全部命中。在旧路径重新登记新图得到不同 GUID。制造重复标识时诊断同时列出 hero.png 和 star.png。 |
| COOK-02 | 键包括工具版本、目标、GUID、类型、输入 SHA-256、规范化导入参数和递归依赖键。切换工具或目标重建 8 项，改变图集参数只影响 5 项。先检查完整依赖再查缓存，移除已缓存依赖仍失败。损坏缓存条目只重建该条。 |
| COOK-03 | 仅改变 hero.png 后重建 1、3、4、5、6、8，另一张图 2 和独立资源 7 命中。测试注入的环完整输出 `sprites.atlas -> paint.material -> hero.prefab -> sprites.atlas`，同时提供 GUID 路径。 |
| COOK-04 | 真实 RGBA8 PNG 按高、宽、GUID 排序后分行打包。结果 7×4，图块为 (1,1,2,2) 和 (5,1,1,2)，四周各有 1 像素透明边。预乘把 (200,100,50,128) 转为 (100,50,25,128)。覆盖多行、裁剪、越界、图块过大和整页容量不足。初次测试发现截断 PNG 诊断过宽，改为 invalid_png_chunk 后保留原用例复测。 |
| COOK-05 | 基础版本从 1 改到 2，字段 101 的合法覆盖保留 42，未覆盖的 102 从 run 更新为 jump。移除 101 返回 prefab_conflict，包含基础 GUID、版本、变体路径和 stableFieldId。另测类型变化与多冲突，不修改已发布内容。 |
| COOK-06 | 三种目标都逐字节对照全量与增量清单，并对照当前版本目录 SHA-256。第 8 项 game.scene 完成暂存后强制退出 2，包含所有历史版本的发布根目录哈希保持不变。两个 C++ 读者均直接从中断后的增量目录读取清单和 8 个文件，校验像素、UV、预制体值及覆盖标志，并拒绝逐文件单字节篡改。 |

## 二进制对照

| 目标 | 全量与增量清单 SHA-256 | 双端读取指纹 |
| --- | --- | --- |
| windows_vulkan | `427c136e2e912b5ed145d0ee4f914beff76c086d1729f26ee01492ede71bf8c9` | `393f6e0ba2f1056d` |
| web_webgl2 | `ae8f99036fcd3fd3c10c8bd7639f3c27b90b8b445c418feadd9e4ba0fdaa030a` | `7d02d7efff47a247` |
| minigame_wx | `62bba12beff52c41962da2c6016d32e0c1a14353ecb2438b53fc6f18686c1cd3` | `33b4d25607cc1b66` |

三组当前版本树摘要均为 `ebd9eecf4b63c848d93911f321e22f155c6b71b326e0895fc30c3f9ea31a1be7`。按相对文件名排序，对每个文件依次输入 UTF-8 路径、零字节、小端 u64 长度和原始字节计算 SHA-256。三种目标使用相同的无压缩 RGBA8 内容，目标格式描述分别为 VK_FORMAT_R8G8B8A8_UNORM、RGBA8 和 RGBA/UNSIGNED_BYTE，目标参数亦参与每一项缓存键。

## 适用边界

- 版本目录不可变，同一文件系统内先就位新目录，再以 `os.replace` 原子替换唯一发布索引。保留旧版本供在途读者使用，当前树摘要排除旧版本及缓存。按单发布者设计，未测试断电、并发多写者或历史版本回收。摘要用于一致性检查，不能证明来源可信。
- 仅支持非交错 8 位 RGBA PNG、单页图集，单边不超过 4096 像素。清单上限 256 项，每项最多 64 个直接依赖。没有验证 KTX2 压缩、GPU 显示、浏览器或微信真机。此清单是烘焙器与 Foundation 读者的独立契约，未替换现有 AssetBundle 源清单或修改顶层构建。
- 首次预构建采用 SDK 默认配置，Emscripten 在其自带 cache/symbol_lists 下生成过一个链接符号缓存。后续验证把 EM_CACHE 定向到输出根的 emscripten-cache 并从已安装的同版本 SDK 复制可用系统库，避免在共享 SDK 中写入新缓存。工具自己的内容缓存、测试工作区、构建树、发布结果和日志均位于指定输出根。
- ADR-0012 检查自有源码、公开头单独编译、静态库符号和原生程序导入表。读者直接链接仅 nova_foundation，自有 C++ 翻译单元核对 `-std=c++20 -O2 -Wall -Wextra -Werror -fno-exceptions -fno-rtti`。文件 I/O 和 Emscripten 的 NODERAWFS 只用于测试驱动，运行时库只接收内存视图。
