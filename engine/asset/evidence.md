# TASK-004-03 · 运行时资产、水合与本地换包

## 2026-12-15 · 运行时容量与回滚复测

旧实现由源清单表、64 位依赖位图、绑定表和资产槽共同限制，第 65 项在解析时即返回 `OutOfCapacity`。本次按[容量迁移方案](../../docs/asset.md)改为最多 4,096 个槽，64 个槽按页分配，另有 GUID 索引、大小写折叠路径索引及动态依赖图。源清单上限 4 MiB。直接依赖数、v1 文件格式、句柄、票据及绑定顺序不变，所有 C++ 使用方须重编。以下用例使用生成的源清单、内存资源及 NullDevice，无真实 GPU 和手机测试。离线 CookedBundle 的 16,384 项索引限制不适用于游戏挂载。

在 GameEngine 根目录以 Windows x64、MinGW GCC 15.1.0、CMake、Ninja 执行，工具链取自同机 `C:/AA/.temp/NovaEngine/TASK-008-03/toolchain`，构建输出与日志取自 `C:/AA/.temp/NovaEngine/fix1215/asset-runtime`。

```powershell
$out = 'C:/AA/.temp/NovaEngine/fix1215/asset-runtime'
$tc = 'C:/AA/.temp/NovaEngine/TASK-008-03/toolchain'
cmake -G Ninja -S engine/asset -B "$out/native" "-DCMAKE_MAKE_PROGRAM=$tc/ninja.exe" "-DCMAKE_CXX_COMPILER=$tc/w64devkit/bin/g++.exe" -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
cmake --build "$out/native" --target nova_asset_tests nova_asset_purity_probe --parallel 2
& "$out/native/nova_asset_tests.exe"
& "$out/native/nova_asset_purity_probe.exe"
```

`native-final.log` 记录原 12 组及新增容量、分配失败和恢复用例，共 62,052 项检查，分配器归零。清单只将场景和脚本列为入口，逐层激活全部依赖。64、65、1,108 和 4,096 个资源均实际执行加载、发布、获取租约与原子提交，最后使用的槽分别为 63、64、1,107 和 4,095。第 4,097 个槽和第 4,097 条清单记录均被拒绝。跨页依赖环和第 1,108 次绑定失败都保留原挂载，随后 65 项重试成功，旧挂载的延迟回调被拒绝。另在第 65 项注入页分配与固定引用分配失败，重试、回收和复用 65 个槽后拒绝旧句柄。

`purity-final.log` 记录纯净性检查通过。`nm -C` 抽查资产库未发现禁用的常用 STL 容器符号，`objdump -p` 显示测试程序仅导入 KERNEL32.dll 和 msvcrt.dll。本轮文档检查 125 篇、脚本回归 47/47。未在此次容量变更后重跑 WASM、真机或导出玩家。

另以相同 MinGW C++20、`-O2 -Wall -Wextra -Werror -fno-rtti -fno-exceptions` 编译 `tests/asset_stress/test_asset_stress.cpp`，直接链接上述 Native 构建的资产、场景、内核、Job、平台核心、RHI 和 Foundation 静态库。`stress.log` 记录 200 轮共 3,200 次读请求、64 次切换、12 次失败回滚与损坏输入测试，共 154,812 项检查，指纹 `5f97b8161861e6c1`，分配器归零。仅运行运行时压力驱动，未重跑离线烘焙压力矩阵。

## 旧版实验记录

2026-12-15，Codex。PRD-002、ADR-0002、ADR-0004、ADR-0012、FR-004-03、TEST-004-03、E09。对应 [M3 工作项](../../specs/004-m3/work.md) 与 [资产规范 §2、§4](../../docs/asset.md)。父仓库 `C:/AA/tools` 基线 `339b0396f23a4b65b6634369a35c7524168d9f9b`。接手时 GameEngine 为未跟踪工作树，尚无 `engine/asset/`。仅在该目录新增文件，未接入父级构建或登记共享索引。

## 复现与结果

在 GameEngine 根执行，三条命令退出码均为 0。输出目录为 `C:/AA/.temp/NovaEngine/TASK-004-03/asset-20261215/`。

```powershell
python -B engine/asset/verify.py --output C:/AA/.temp/NovaEngine/TASK-004-03/asset-20261215
python scripts/check_docs.py
python -B -m unittest discover -s scripts -p "test_*.py"
```

| 检查 | Windows x64 · MinGW GCC 15.1.0 | wasm32 · Emscripten 3.1.41 · Node 26.8.1 |
| --- | --- | --- |
| nova_asset_tests | 12 组，384 项检查，0 泄漏 | 12 组，384 项检查，0 泄漏 |
| nova_asset_purity_probe | 通过 | 通过 |
| asset、asset_manager、hydration、bundle 四个公共头独立编译 | g++ 4/4 | em++ 4/4 |
| 依赖 | 两个 exe 仅导入 KERNEL32.dll 和 msvcrt.dll | 两个 wasm 仅导入 Emscripten 内存、栈、退出及 WASI 文件描述符函数 |
| 并发请求 | 8 个原生线程同时发起，另跑 20 次输出一致 | 单线程交错发起 8 个未完成请求 |

Python 3.11.0。两个目标逐行去除 CR 并去首尾空白后完整输出一致。文档检查通过，脚本回归 43/43。clang-format 18.1.8 检查通过，未跑 clang-tidy。记录包括 `native_nova_asset_tests.log`、`wasm_nova_asset_tests.log`、两端同名前缀的纯净性和头依赖日志、`asset_symbols.log`、`wasm_imports.log`、`repeat.log`、`docs.log`、`unit.log`、各构建目录的链接图和 compile_commands.json。

## 逐项验收

| 编号 | 用例和实际结果 |
| --- | --- |
| ASSET-01 | 64 位弱句柄，同 GUID、类型、变体和版本复用。重载保持句柄，槽复用换代。请求错误类型、伪造异类句柄、跨管理器访问均拒绝。 |
| ASSET-02 | ReadSource 启动计数为 1。8 个订阅共享底层票据，分别在完成前和完成后撤销一个读者，重复撤销失败，其他读者仍能取得同一正式载荷。 |
| ASSET-03 | 按预期大小、FNV-1a 64、类型头及纹理宽高和像素字节数校验。大小、摘要、头、异常尺寸、候选预算和无分配器反例均失败，旧版保持 Loaded，拒绝提交坏候选。 |
| ASSET-04 | Complete 只暂存。Publish 后新读者得到版本 2，两个旧租约仍读到版本 1。第一个退出时活跃字节不变，最后一个退出后下降。不可变快照可以比管理器活得更久。 |
| ASSET-05 | 低内存按最近访问顺序释放。用户读租约、旧版本租约、加载、候选和等待上传的绑定都固定槽。回收后复用原槽并拒绝迟到结果。 |
| HYD-01 | 1×1 紫色占位纹理同步可取。实际 SceneWorld 已生成实体并刷新世界矩阵，依世界位置构造的 Rect2 与障碍相交。首次读取失败保留占位并报告 Failed。 |
| HYD-02 | 16 B 上传环中占位占用 4 B，2×2 RGBA 上传返回 OutOfCapacity，延后计数加一。完成占位提交后重试，逐字节核对环中 16 B，令牌完成前拒绝发布。完成后只换纹理，实体、分数、位置和相交结果不变。 |
| HYD-03 | 覆盖会话、世界、请求序号、版本和提交令牌。A 在 B 发布前后迟到均被拒绝，取消释放 24 B 候选。注入一次提交失败，旧表现保持可用，后续重试成功。 |
| HYD-04 | 保留未完成提交时换到第二个 NullDevice，重新创建占位，按同一 CPU 票据重新上传。旧设备完成后仍不能发布，新设备令牌成功，旧资源和延迟回收队列清零。 |
| BUNDLE-01 | 6 个条目，入口和预加载的传递闭包按 GUID 打破平局，顺序为 4、1、3、2、5。拒绝越界路径、绝对路径、反斜线、百分号、大小写别名、重复 GUID、错误类型、缺依赖、强环、可选项自环、ABI 和能力不匹配、截断输入。 |
| BUNDLE-02 | 同一进程 A→B→A。相同 GUID 和路径读取不同字节，独立实体与分数，存档键分别为 game.a/progress 和 game.b/progress。返回 A 后键稳定，挂载代次、World 和资产表均更新，拒绝首次 A 的迟到回调。 |
| BUNDLE-03 | Prepare 和 Bind 期间旧根继续可见。分别注入纹理尺寸不符、最后一项绑定返回错误租约和终步 GPU 提交失败。候选销毁后旧 World、绑定、纹理与存活数量不变，仍可生成实体及更新变换，再次切包成功。 |

## 接入与限制

- `asset.hpp` 是入口。向 AssetManager 注入分配器、会话、挂载代次和 World。ReadSource 负责启动读取，未提供回调时仅由 started 为真的调用者发起。异步完成只交还值票据和借用字节。发布、资源回收、视觉替换和换包在拥有线程的安全点串行操作。挂载切换后的完成经 BundleRuntime::Complete 分发，异步工作不得持有已卸载对象地址。
- 资产表上限 64 个槽，每次读取 16 个订阅。默认单文件 16 MiB、候选队列 32 MiB、纹理边长 4096。FNV 用于内容一致性，不能证明来源可信。夹具纹理使用 NRG1、两个小端 16 位尺寸和紧密 RGBA8。其他类型使用 NBL1、NSC1、NSR1、NUI1、NUS1 类型头和非空内容。实际 VFS、编解码器、脚本执行及物理引擎未集成。
- 本地开发包使用 source 模式、无转义字符串的 JSON 子集、规范 res:// 路径、十六进制 GUID 字符串和 dependencies 数组。清单最多 256 KiB、每项 16 条边。Binder 提供经验证的载荷和世界绑定，最终提交交换整个 Mount。测试使用内存内容和分区键，未执行磁盘持久化、符号链接解析、静态或序列化脚本及完整跨壳 E09。Hydration 每实例管理一个逻辑纹理，在旧设备对象仍存活时调用 Rebuild。本次仅验证 NullDevice 命令、环字节与生命周期，未证明真实 GPU 像素或硬件丢失恢复。
- 按 ADR-0012 使用 Foundation 容器和所有权、原子与原生线程原语。自有编译选项为 `-std=c++20 -O2 -Wall -Wextra -Werror -fno-exceptions -fno-rtti`。验证脚本逐项核对编译命令和直接依赖。两端 `asset_links.txt` 均仅有 nova_foundation、nova_scene、nova_rhi。Scene 的公共头需要 Kernel 类型声明，现有 nova_scene 通过 nova_kernel 传递依赖 nova_jobs。独立去除该依赖时 timeline.cpp 找不到 jobs::Fact::Before，见 `initial_build.log`。改用现有 Scene 构建链，原生链接图仍包含 jobs.cpp 和 graph.cpp，未拉入 Kernel 或平台宿主实现。若要求原生最终产物也不含 Jobs 对象，需由 Scene 与 Kernel 负责人另行拆分排序原语后复测。
- 首轮 WASM 触发默认 64 KiB 栈溢出，见 `wasm_first.log`。现已将槽表、清单条目及测试大型设备和世界对象改为 Foundation 堆所有权，保留原栈上限和栈溢出检查，双端复测通过。后续由集成负责人独立复核并维护共享索引。
