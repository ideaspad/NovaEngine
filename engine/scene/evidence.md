# TASK-002-02 场景与严格回放验证

## 2026-12-15 单世界扩容定向复测

本轮在 Windows x64、MinGW GCC 15.1.0、Release 运行 `nova_scene_tests`，25/25 通过。仓外目录为 `C:/AA/.temp/NovaEngine/fix1215/scene/world-capacity`。将 [verify.py](verify.py) 的 WRAPPER 写入该目录并替换 @ROOT@ 为项目绝对路径，执行以下命令。

```powershell
$out = 'C:/AA/.temp/NovaEngine/fix1215/scene/world-capacity'
cmake -G Ninja -S "$out" -B "$out/native" -DCMAKE_BUILD_TYPE=Release
cmake --build "$out/native" --target nova_scene_tests --parallel 2
& "$out/native/scene/nova_scene_tests.exe" 1> "$out/native-final.trace" 2> "$out/native-final.tests"
```

[WORLD-CAPACITY](tests/scene_tests.cpp) 保留默认世界 256 个实体的边界，单世界分别创建 257 与 1024 个实体，验证层级、末槽组件、销毁复用、候选树提交、JSON 配额拒绝、恢复前后规范字节及旧读者寿命。创建、读取快照和恢复逐处注入分配失败，检查旧实例、代次和活动分配数并重试。当前未复跑 wasm32、完整分片压力套件或高容量性能，待独立复核。配置上限见 [Scene §3.1.1](../../docs/scene.md)。

## 原始 M1 记录

2026-12-15 · FR-002-02 / TEST-002-02 · E01、E05 的场景子集。工作目录 `C:\AA\tools\GameEngine`。初始 Git 根为 `C:\AA\tools`，HEAD 为 `339b0396f23a4b65b6634369a35c7524168d9f9b`，场景目录初始为空。源文件、基础层与内核输入的逐文件 SHA-256 收录在构建目录的 `sources.json`，驱动结束前重验。

## 复现

PowerShell 运行下列命令。每次验证给 `--output` 一个新的空目录。所有产物和失败日志都在仓外。xxhash 仅用于离线逐步摘要，可省去安装和 PYTHONPATH 两行，完整字节比较与 SHA-256 仍然执行。

```powershell
$out="C:\AA\.temp\NovaEngine\TASK-002-02\scene-20261215"
New-Item -ItemType Directory -Force -Path $out
$env:PATH="F:\w64devkit\bin;$env:PATH"
$env:PYTHONDONTWRITEBYTECODE="1"
$env:TEMP=$env:TMP=$out
python -B -m pip install --no-cache-dir --disable-pip-version-check --no-compile --only-binary=:all: --no-deps --retries 1 --timeout 8 --target "$out/hash-tool" xxhash==3.5.0
$env:PYTHONPATH="$out/hash-tool"
python -B engine/scene/verify.py --output "$out/run5"
python scripts/check_docs.py
python -B -m unittest discover -s scripts -p "test_*.py"
python -B scripts/board.py
```

Python 3.11.0，CMake 3.27.0-rc4，Ninja 1.13.1，MinGW GCC 15.1.0，Emscripten 3.1.41，Node 26.8.1。独立 CMake 工程只装配 Foundation、Platform Core、Kernel、Scene。根工程接线由集成负责人处理。场景静态库 `nova_scene` 公开依赖 `nova_kernel`。测试可执行目标为 `nova_scene_tests`。

`run5/commands.log` 含完整配置、编译、链接、导入与执行命令和每条退出码。Release 有效选项为 `-std=c++20 -O2 -DNDEBUG -Wall -Wextra -Werror -fno-exceptions -fno-rtti`，场景库另加 `-ffp-contract=off`。MinGW 用 `-nodefaultlibs` 加控制台库清单。wasm 用 `-sENVIRONMENT=node -sWASM_ASYNC_COMPILATION=0 -sEXIT_RUNTIME=1 -sSTACK_OVERFLOW_CHECK=2`。每个头独立建翻译单元，用同一组告警、语言和异常选项加 `-MD -MF ... -c` 编译。

## 结果

| 检查 | Windows x64 | wasm32 / Node |
| --- | --- | --- |
| 构建、执行、堆活动分配归零 | 24/24，退出 0 | 24/24，退出 0 |
| 单头编译 | 6/6 | 6/6 |
| 导入 | PE x86-64 仅 KERNEL32.dll、msvcrt.dll | env 下 emscripten_memcpy_big、emscripten_resize_heap、__handle_stack_overflow，WASI 下 fd_close、fd_seek、fd_write |

`run5/{native,wasm}/scene/nova_scene_tests.{map,imports}` 分别由链接器及 `objdump -p` 或 Node 的 `WebAssembly.Module.imports` 生成。两端映射与导入扫描均无窗口、GPU、UI、音频设备、脚本和物理实现库，另以 9 个禁止库名称验证检测器。单头为 component_pool.hpp、hierarchy.hpp、snapshot.hpp、timeline.hpp、entity.hpp、world.hpp。

### TEST-002-02 逐步比较

基线按步输入，回放预载二进制日志并反转两实体创建顺序，换会话与世界代次。100 Hz 下按 0、5、5、30、0、15、25 ms 分组，共 8 步。PCG32 算法版本 1，seed 42，stream 54。输入按 `(targetTick,sourceOrder,sequence,amount)` 排列为 `(1,2,1,9) (3,1,1,-5) (3,2,5,7) (8,4,6,100)`。第 2 步 PostUpdate 请求换父，第 3 步提交。比较覆盖待提交命令与待派发事实。

每条记录为 1 字节字段号、2 字节索引、8 字节值，显式小端。UUID 高低半部使用相邻索引。实体按 UUID 排序，引用先转为 UUID。零浮点归一，非有限变换拒绝。宿主时间、会话、WorldKey、本地句柄、尚未消费的输入、外部确认均排除。两个目标分别校验逐步输入和预载回放，驱动再对两端每步原始字节直接比较。

| 每端二进制 | 字节数 | SHA-256 |
| --- | ---: | --- |
| nova_scene_tests.trace.bin | 3762 | `ae6919e189718bcf9679ad60fe39aa160fb5261b2a1bc843268011ff3c69bf90` |
| nova_scene_tests.mutant.bin | 3762 | `b5ff4cb837b54b31588397df282dacd07e24fb942ce1110faf77cb4e4c46b1b0` |

注入把 `(3,2,5,7)` 改为 `(3,2,5,8)`。C++ 两端首差均为 tick 3、字段 Total、索引 0、期望 11、实得 12。Python 独立比较 Windows 基线与 wasm 变异序列，首差同为 `(3,2,0)`。

逐步 XXH3-64 由仓外 Python xxhash 3.5.0 对各端输出计算，见 `nova_scene_tests.trace.xxh3` 与 `nova_scene_tests.mutant.xxh3`。两端基线依次为 `36361f762c1883f7 b8e496fa845ce741 9afd0fc6227b6e28 3c8d6630e0cefe3d dbb1b588812b0edd f58efd883fde9c98 f0d144aa3027c0e2 037424d9d01a3478`。变异序列前两项相同，第 3 步为 `879c0c1567e23ad4`。

## 执行单元

每行对应 `tests/scene_tests.cpp` 的一个具名测试组。两端同一源码、相同正反例。

| 编号 | 两端 | 观测 |
| --- | --- | --- |
| WORLD-01 | PASS | 同实例双世界首个局部句柄相同，独立步进，旧槽 0x10001 停止后复用为 0x20001 |
| WORLD-02 | PASS | 0x0000000100000001 与 0x0000000200000001 不匹配。代次 2^32+1 的旧请求在复用后被拒，48 位满时换槽 |
| WORLD-03 | PASS | 同索引递增代次，旧句柄及越界索引读取失败 |
| WORLD-04 | PASS | 两次销毁一次回调，提交前可读，24 位代次满后封存 |
| WORLD-05 | PASS | 停止后读者仍读旧页，最后释放后分配归零。旧会话、请求号、版本、世界和重复完成均被拒 |
| POOL-01 | PASS | 连续数据与实体反查一致，缺失返回 NotFound |
| POOL-02 | PASS | 工厂注入 OutOfMemory 后行和索引均空，重复与超容量添加保持旧值 |
| POOL-03 | PASS | 尾行搬移后反查正确，旧代次删除不改新行 |
| POOL-04 | PASS | 双层借用地址稳定，最外层归还才提交，超队列容量不破坏旧批 |
| POOL-05 | PASS | 交换移除和析构均先解绑后释放，重复删除无额外通知 |
| TREE-01 | PASS | 双向兄弟链、深度、换父和断开，拒绝自环和祖先环 |
| TREE-02 | PASS | 显式参考矩阵含切变和平移，非有限值和失效父级均拒绝 |
| TREE-03 | PASS | 4 节点树重复编辑仅更新相关 2 节点，脏分支删除后安全刷新 |
| TREE-04 | PASS | 一般仿射变换逆乘往返误差不超过 1e-5，奇异矩阵保持旧关系 |
| TICK-01 | PASS | 七阶段按步和帧排序，零步不消费输入，Headless 跳过提取和渲染 |
| TICK-02 | PASS | 暂停 120 帧仍泵控制，恢复首帧不积欠时间 |
| TICK-03 | PASS | 整批预检，满 32 项拒绝写入，步内溢出停止，子先父后，回调请求下批处理，环失败不改树 |
| TICK-04 | PASS | 逆序插入覆盖五项排序字段，重复键与非法 phase 拒绝，失败步不发布 |
| TICK-05 | PASS | 目标步消费并确认一次，下一步派发事实，预载重演不重复调用外部确认 |
| TICK-06 | PASS | 95 ms 执行 4 步、丢 50 ms、余 5 ms，另测帧限幅和 60 Hz 下负向向下取整、反向积分 |
| SNAP-01 | PASS | JSON 重开复编码相同，句柄重排，重复 UUID 精确定位到引号字节 |
| SNAP-02 | PASS | 两遍恢复，缺父级、缺组件引用、环、截断均保留原世界。成功后旧请求失效 |
| SNAP-03 | PASS | 日志携带 PCG32 种子与流，首值 0xa15c02b7，拒绝不兼容格式、包和截断 |
| SNAP-04 | PASS | 8 步跨端原始字节相同，注入首差定位至 tick 3 的 Total |

## 范围和复测记录

- M1 使用实例内固定上限，每管理器 8 世界，每世界 256 实体、每批 32 结构命令、64 事实、日志 128 输入。调度按世界显式调用，帧步长必须与回放头一致，测试以 100 Hz 为主。管理器和组件借用在所有者线程执行，后台结果在所有者边界校验，每世界只接收最新请求。旧快照读者通过共享不可变副本保留页面。
- JSON schema 1 接受编码器的有序字段子集，保存层级、变换和示例属性。回放从已知初始场景和输入日志重建。严格比对覆盖此场景模块已有状态，外部脚本、渲染和设备端未纳入本次 E01、E05 子集。XXH3 仅用于离线诊断，未给运行时增加第三方链接依赖。
- run1 的孤儿引用负例残留到循环负例，已逐例复位输入。run2 的 wasm 编译发现两个字节偏移比较有符号差异，已显式转换。run3 两端通过。补充事实及确认回调、队列溢出停止后，run4 暴露 CheckedAdd 仅有有符号重载，改为分派前检查无符号上界。run5 两端通过，失败记录保留在各自 commands.log。
- 初始共享任务表曾报 TASK-002-01 前置未完成，未修改共享表。最终 `python scripts/check_docs.py`、脚本单测 43/43 和 `python -B scripts/board.py` 均退出 0。
