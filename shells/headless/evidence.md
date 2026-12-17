# 2026-12-15 · TASK-002-01 Wave 2 · FR-002-01 / TEST-002-01 / E05

> 2026-12-15 离线二维范围调整。控制事件夹具改为独立的 EventCounterPlugin，保留重复停机和卸载后发事件检查。下文为调整前记录，当前改动尚未重新构建。

**Windows x64 14/14 组、Node wasm32 13/13 组通过。** 两端共用 13 组，Windows 增加一组受控多线程竞争。共 24 个工作项的本批断言见下表。执行者 Codex，待集成负责人接线和独立复核。[规格](../../specs/002-m1/spec.md) · [工作项](../../specs/002-m1/work.md) · [ADR-0003](../../docs/adr/0003-kernel.md) · [调度](../../docs/job-system.md) · [内核](../../docs/kernel.md) · [平台](../../docs/platform.md)

## 输入、环境和复现

父仓库 tools 基线 `339b0396f23a4b65b6634369a35c7524168d9f9b`。接手时本批四个子目录无既有文件，Foundation 和根构建入口已有未跟踪工作。只写入 platform/core、kernel/jobs、kernel/core、kernel 下的 CMakeLists 及 shells/headless。Windows 10 x64，Python 3.11，MinGW GCC 15.1.0（posix 线程），Emscripten 3.1.41，Node 26.8.1，CMake 3.27.0-rc4，Ninja 1.13.1。未进行窗口和 GPU 测试，不占用微信设备。

在 GameEngine 下执行，复测改用新的空子目录。[驱动](verify.py)生成仓库外独立 CMake 工程，直接编译本地 Foundation 库和三个子目录。两端构建前后核对源码散列。完整逐条命令、退出码与输出见 accept/commands.log，目标实际编译命令见各端 compile_commands.json。脚本及以下三项检查退出码均为 0，文档检查未报告 STL 违规，工程回归 43/43。

```powershell
$env:PATH="F:\w64devkit\bin;$env:PATH"
$out="C:\AA\.temp\NovaEngine\TASK-002-01\kernel-20261215"
$env:TEMP=$env:TMP=$out
$env:PYTHONDONTWRITEBYTECODE="1"
python -B shells/headless/verify.py --output "$out/accept"
python scripts/check_docs.py
python -B -m unittest discover -s scripts -p "test_*.py"
python -B scripts/board.py
```

已构建目录可单独复跑。以下命令使用原始路径，驱动运行时由 Python 传递绝对路径并捕获输出。

```powershell
Set-Location "$out/accept"
cmake -G Ninja -S . -B native -DCMAKE_BUILD_TYPE=Release -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
cmake --build native -j 4 -v
emcmake cmake -G Ninja -S . -B wasm -DCMAKE_BUILD_TYPE=Release -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
cmake --build wasm -j 4 -v
.\native\headless\nova_headless.exe
.\native\headless\nova_headless_tests.exe
node wasm/headless/nova_headless.js
node wasm/headless/nova_headless_tests.js
objdump -p native/headless/nova_headless.exe
nm -C native/kernel/libnova_jobs.a
node -e "const fs=require('fs'); console.log(WebAssembly.Module.imports(new WebAssembly.Module(fs.readFileSync(process.argv[1]))))" wasm/headless/nova_headless.wasm
```

- Release 编译参数为 `-O3 -DNDEBUG -std=c++20 -O2 -Wall -Wextra -Werror -fno-exceptions -fno-rtti`，最后生效 O2，未启用 LTO。两端各将 host.hpp、graph.hpp、jobs.hpp、kernel.hpp、runner.hpp 单独包含在独立翻译单元，以同一 C++20 严格选项加 `-MD -MF`、`-c` 编译 5/5 通过，传递头存于各自 *_check.cpp.d。
- Windows 链接对无头目录单独使用 `-nodefaultlibs -Wl,--no-insert-timestamp` 和 `-lstdc++ -lmingw32 -lgcc -lmingwex -lmsvcrt -lkernel32 -lpthread -lmingw32 -lgcc -lmingwex -lmsvcrt -lkernel32`。默认 MinGW 线程样本的 thread.map 出现 LOAD libuser32.a，尽管最终未导入该 DLL。本批两个程序连该归档也不加载。native/jobs.symbols 与链接图中 thread.o、libpthread.a 和线程实现内的模板属于编译器线程原语。自有代码使用 Foundation 的 FixedArray、Array、Span、String、StringView、StringName、FlatHashMap、Callback、Unique、Result 及分配器。[ADR-0012](../../docs/adr/0012-stl-boundary.md) 按归属检查，未运行 clang-tidy。
- wasm32 的 nova_jobs 定义 `NOVA_SINGLE_THREADED=1`，链接 `-sENVIRONMENT=node -sWASM_ASYNC_COMPILATION=0 -sEXIT_RUNTIME=1`，测试程序额外启用 `-sSTACK_OVERFLOW_CHECK=2`。默认栈 64 KiB 保持不变。所有程序使用 `-Wl,-Map=<目标路径>.map`。
- Wave 1 根工程在 nova_foundation 和 nova_apply_own_target_options 就绪后依次加入 `add_subdirectory(engine/platform/core)`、`add_subdirectory(engine/kernel)`、`add_subdirectory(shells/headless)`。此次未编辑或代验根工程。独立包装工程仅复用同名构建函数契约及 Foundation 源码。

## 实测矩阵

[测试程序](tests.cpp)在失败时报告文件、行号和断言。确定性判据为全部记录逐字段相同，按 LF 统一换行后逐字节一致。正常执行无随机输入，固定步长默认 1/60 秒，平台时钟测试使用 1/8 秒。

| 编号 | 正例、扰动及实测 |
| --- | --- |
| PAL-01 | 时钟、分配器、VFS、异步 I/O、生命周期与能力五项逐一缺失均拒绝启动。Available 的 0、Unavailable、Unsupported 分开查询 |
| PAL-02 | 零步仍泵控制事件，墙钟 10 → 9 → 10.125 仅推进一步。跳过的时间单独计量 |
| PAL-03 | 区分只读 res 与独立 user 内存挂载，去除单点路径段，拒绝父级、空段、盘符、NUL、反斜杠、跨域及非法 UTF-8 |
| PAL-04 | 路径在提交时复制，泵送一次交付，取消两次仅首次有效。会话、64 位世界高位及版本变化均丢弃，回调释放且分配数回到基线。8 项满载拒绝第 9 项 |
| PAL-05 | 连续两次暂停只释放一次按键，后台不推进，恢复重设墙钟基准，首个正常间隔恢复一步 |
| JOB-01 | 组件和外部资源掩码，读读无边，有写冲突按显式依赖和稳定顺序排列 |
| JOB-02 | 同图重复编译顺序一致，实际闭环 A → B → A、跨屏障 B → A、缺生产者均拒绝。阶段与屏障分别核对 |
| JOB-03 | 513 → 256+256+1，2 个结果槽整批拒绝且调用数为 0。派发后修改输入无影响 |
| JOB-04 | 原生本地尾取、远端头取，共用短锁保护所有双端队列。3 个 Worker 同时占有 3 项时恰有 2 次窃取。128 次末项竞争逐次验证领取、执行结果、释放和完成各一次 |
| JOB-05 | 两生产者到一消费者经 acq_rel 计数发布，读到完整结果 3。中间任务失败返回输入位置 1，下游未执行 |
| JOB-06 | 空闲线程条件变量睡眠，释放队列锁再执行用户代码。工作回调内 Wait 和 NoWaitScope 标记的持锁区等待均返回 InvalidState |
| JOB-07 | 强制 2、0、1 及 2、1、0 完成次序，逐项与预期相同。按输入合并值、按事实五元组排序，同键返回 DuplicateKey 且不发布 |
| JOB-08 | 原生在 5 块中占有 3 块时请求取消，3 项全部返回，剩余项不启动，输出保留哨兵值。旧世界票据拒绝发布 |
| JOB-09 | 256 与 128 两种粒度，内联与线程池各输出 513 条状态及事实，双端 4 组完全一致。内联 Pump(1) 保留游标，未完成不发布 |
| KERN-01 | 名称稳定散列与注册顺序无关，拒绝重复 ID。描述名和依赖借用插件的不可变存储 |
| KERN-02 | Kahn 按注册顺序消除同级歧义，逆序注册仍先启动依赖。缺项指明 C → B，DFS 排除被阻塞的下游 C |
| KERN-03 | 预留映射后令清理槽容量为零，未发布任何服务。重试、空指针、重复、旧代次清理及锁定后拒绝 Find/Register 均核对 |
| KERN-04 | 清理顺序 2 → 1，容量不足不写入，多次 DisposeAll 保持空 |
| KERN-05 | 末插件分别在注册服务、事件、阶段后失败。先清理 C，再关闭并清理 B、A，失败 C 从未 Shutdown。同实例重新启动成功，运行只用预绑定服务 |
| KERN-06 | 持有回调令牌时停机先封闭入口与新任务，待 Leave 后再次 Shutdown 才逆序回收。重启拒绝旧令牌。阶段顺序按 First、FixedUpdate、PostUpdate、Update、Extract、Render、Last，零步及无头裁剪分别核对 |
| KERN-07 | 计数插件仅订阅控制事件。双停机只释放一次，卸载后的事件不再执行 |
| HEAD-01 | 启动中取消可清理，连续创建及销毁 8 次轨迹一致，主程序另执行 3 轮 |
| HEAD-02 | 每轮输入 0、1、0、25、10，tick 1–5 状态为 1、35、1156、38174、1259753。请求图像返回 UnsupportedPlatform |
| HEAD-03 | 两个目标各构建壳与测试程序，静态库依赖为 headless_driver、kernel、jobs、platform_core、foundation。4 张链接图及 4 份导入检查通过，7 个禁止依赖字符串注入均被拒绝 |

**接口差异和使用边界。** PAL §3 草案的五项为表面、时钟、输入、异步 VFS、字形。此次按派工约定将内存、同步 VFS 和生命周期纳入必需服务，保留表面、输入、字形为可选最小接口。只实现隔离的内存模拟宿主，无原生文件系统、符号链接、持久化保证。服务锁定后 Find 返回空，未启用额外 Debug 断言。服务键为进程内类型标识，不序列化。

每个 CPU 图限 32 节点，一个池同时一个批次，最多 8 个 Worker 且不超过硬件线程数减一。每个应用最多 32 个模块、64 个阶段回调和 64 个订阅，每个插件 16 个清理位。宿主持有 app 到最后一次回调退出，先关闭生产者再重试 Shutdown。令牌不延长对象寿命。NoWaitScope 需由调用方标注临界区。应用和批次禁止在仍有借用时销毁。未验证 OS 创建线程失败恢复、动态库卸载、真实平台回调或竞争检测器。实际 Worker 竞争只在 Windows 执行，Node 只验同图内联路径。

## 产物与反例

- 正式目录为 `C:/AA/.temp/NovaEngine/TASK-002-01/kernel-20261215/accept/`。sources.json SHA-256 为 `be0b8ae2d6e81d15f864cbc70fc643cba5bda6a9eb3f7a40b609978ef26f26a7`，commands.log 为 `c416d1d15ec5e5415bb7c45b524cb269b1ca4eaa32222c947f3cbfdd0f8dcb06`。
- native/headless 与 wasm/headless 下同名 .trace 文件两两一致。壳轨迹 SHA-256 为 `61bfd4e6388276b92b02c4bf3c61bad2014963d61c1f46ec35957e156bab8884`，测试轨迹为 `1c5c0a7cf97bdc2f6adab6cb56fba2ce1ec955a7e7fa6049f6bb2c266543361d`。Windows 额外重跑 50 次、Node 10 次，以 20 秒单次超时逐份比较测试标准输出，全部一致。诊断流另存 native.repeat.log、wasm.repeat.log。
- Windows 两个 .imports 均只有 KERNEL32.dll 和 msvcrt.dll。通过 WebAssembly.Module.imports 检查，壳仅导入 abort、emscripten_memcpy_big、fd_write、emscripten_resize_heap，测试多出 fd_close、fd_seek、__handle_stack_overflow。未见 user32、gdi32、Vulkan、OpenGL/WebGL、RmlUi 等设备库。
- 原生 101 次微型依赖图的单次采样，内联派发合计 17 µs，等待 P50/P95 为 0/1 µs，总计 47 µs，窃取 0，队列峰值 2。3 个 Worker 分别为 277 µs、6/31 µs、1171 µs、138 次、峰值 2，记录休眠 130 次。总计包含测试计时与样本整理，未控制温度、供电、后台负载，无性能预算结论。
- 初始编译时 Pool 前置声明触发 Unique 析构所需的完整类型检查，改为在实现文件定义构造函数。MinGW 无 timespec_get，采样改为 clock_gettime。trial1 的 Windows 运行通过，Python 未解析 em++ 的 .bat，改为按 PATH 查实际可执行路径。
- trial2 的 Node 测试报内存越界。使用同一目标文件重链，单加 `-sSTACK_OVERFLOW_CHECK=2` 在 checked.log 记录 SP 0x2720 低于栈下界 0x2d00。仅改 `-sSTACK_SIZE=262144` 的 large.js 对照通过。最终用 Foundation MakeUnique 承载应用实例，默认 64 KiB 栈并开启测试栈检查，trial3 及增加阶段顺序和完整输出对照的 accept 均通过。未改变引擎默认栈预算。
