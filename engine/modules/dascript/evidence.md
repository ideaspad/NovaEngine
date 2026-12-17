# TASK-002-03 Wave 2 脚本验证记录

2026-12-15 · PRD-004 / FR-002-03 / TEST-002-03 / E02 · VM-01..05、DVM-01..05。工作目录为 GameEngine，父仓库基线为 `339b0396f23a4b65b6634369a35c7524168d9f9b`。开始时 GameEngine 是未跟踪工作树，两个认领目录为空。本次没有改根项目、Scene、Reflection、Extension、探针、第三方源码或共享任务表。

## 复现与集成

在 GameEngine 下运行下列命令。构建、独立头翻译单元、链接图、原始计时和运行日志在 `C:/AA/.temp/NovaEngine/TASK-002-03/scripting-20261215/{native-m1,wasm-m1}/`。两端均用 Release、C++20、-O2、-Wall、-Wextra、-Werror、-fno-rtti。Nova 核心和测试消费者禁用异常。仅解释器桥和独立 E02 桥使用私有供应商头、MinGW 异常或 Wasm EH。测试环境为 Intel Core i7-9700K、MinGW GCC 15.1.0、Emscripten 3.1.41、Node 26.8.1、Python 3.11.0、CMake 3.27.0-rc4、Ninja 1.13.1。

```powershell
python -B engine/modules/dascript/verify.py
python scripts/check_docs.py
python -B -m unittest discover -s scripts -p "test_*.py"
```

- 验证器生成独立 CMake 驱动。直接使用现有 Foundation、Kernel、Scene、Reflection、Extension 和脚本目标。由集成负责人在根工程的前置目标之后依次接入 `engine/scripting`、`engine/modules/dascript`，设置 `DASCRIPT_DIR`。关闭 `NOVA_BUILD_SCRIPT_TESTS` 可去掉三个测试入口。回退时从装配清单移除这两个子目录。
- 依赖为 `C:/AA/.temp/NovaEngine/deps/dascript-886801f9` 的干净提交 `886801f9d006a878deb83de86f73f02545459338`。CMake 复用 `probes/script` 的目标定义、MinGW 对齐分配预包含和 builtin.das 嵌入方式。本轮校验 SHA-256 后复用 TASK-001-01/run-20261215 两端的 full 和 uriparser 静态库。四个哈希见 verify.py。Nova 桥、测试和最终可执行文件在指定目录编译链接。无需缓存的 `--rebuild-vendor` 分支本轮未重编。
- 三个公共头各有单独的 `*_standalone.cpp` 和 `-H` 日志，不传 daScript 路径。核对 `compile_commands.json`、`engine/modules/dascript/*.map` 和 `nm -C` / `llvm-nm -C` 的 `core-symbols.log`。脚本核心静态库的标准名仅见 nothrow 分配原语。组合程序包含解释器运行库。MinGW 主测试的 `objdump -p` 导入 dbghelp、KERNEL32、msvcrt、SHELL32。没有对整个产物作无标准库承诺。
- 构建过程中修复了 CMake 延迟创建子目录、锁定版 findFunction 需要 bool 引用、基准借用未显式复位的问题。初步冒烟仅打印 5 项时验证器拒绝验收。最终命令逐项核对 10 个编号和两端结果，并要求每组 18 个原始计时。

最终双端 `verify.py` 退出 0，十行 PASS 逐行一致。文档检查退出 0，覆盖 142 份文档，未检出自有 STL 违规。Python 单测 43/43 通过。完整日志为输出根目录中的 `verification.log`、`docs.log`、`unit.log`。

## 行为与反例

| 项目 | Windows x64 / Node wasm32 的同源结果 |
| --- | --- |
| VM-01 | 通过。daScript 与 C99 Mock 通过同一 ScriptServer 查找，独立重名和重 ID 被拒，旧注册不变。Mock 实际经 C99 入口、函数表、属性设置、调用和销毁，卸载前宿主分配计数为零。 |
| VM-02 | 通过。两个对象引用同一个 const 程序，编译错误后仍保留原地址、版本 1 和分数 10。 |
| VM-03 | 通过。每个槽独立保存状态，实体销毁、世界停止后调用返回 InvalidHandle。 |
| VM-04 | 通过。拒绝错签名、错参数和重复连接。正常只派发一次，槽复用不继承订阅，销毁后在派发或查询时清理。 |
| VM-05 | 通过。按类型和稳定字段 ID 7、17 排序往返。重复 ID 恢复失败，Opaque 发布失败，两者均保留旧值。 |
| DVM-01 | 通过。错误入口签名导致模拟后绑定失败，释放候选，宿主分配数回到基线。重试正确 gen2 源返回 10。 |
| DVM-02 | 通过。全宽 WorldKey 变更、局部句柄相同，旧实例拒绝。新世界的 77 加上新实例的 10 得到 87。 |
| DVM-03 | 通过。只注册 builtin 与 nova_host，锁定内存文件。拒绝可变全局、init、unsafe、fio、覆盖 no_init 的选项。前三个编译位置分别为第 3、4、6 行。 |
| DVM-04 | 通过。脚本先写候选状态再 panic，复制文件、行列、消息后 restart。第 8 行错误未发布候选，下一次同上下文调用返回 10。 |
| DVM-05 | 通过。第二个实例最终绑定失败，原地址、两份状态、信号仍有效，旧逻辑继续从 10 加到 20。纯逻辑 L1 成功。新增字段在严格 L1 被拒，显式 AddDefaults 模式下字段 7 换位置，命中后 10 变为 30，新 combo 字段 17 默认 3，另一实例经信号变为 40。 |

## E02 同负载微基准

每个档位用同一 gen2 循环，每步第 i 行从初值 i 递增 3 并更新脏计数。每个目标都执行一次宿主更新并返回新值。单体每步进解释器 N 次，批量每步进入 1 次。轮换测量次序，每种调度先热身 8 步，之后 9 组各 8 步，逐组核对总和、每行值和脏计数。两种调度合计 160 步。表内为每组平均每步微秒的中位数，数值越低越快。原始数据在各目标的 `e02-*.log`。

- 通道组使用 Reflection 的 CallDirect、InvokePtrCall、InvokeVariantCall、相同实体校验和同一 Rotate 实现。连续行预留在 Foundation Array 中。批量组仍执行 N 次脚本到宿主调用。
- 遍历组使用 Scene 的 ComponentPool。单体按实体取行，批量按实际连续段借用并在段尾释放。每个 EntityRegistry 的上限是 256，1K 用 4 段、10K 用 40 段，末段分别有 232、16 行。两组分别链接，避免 Scene 与 Reflection 同名的 EntityHandle、EntityRef 定义冲突。这里没有证明两套类型可以混合链接。

| 目标 | 行数 | 通道或遍历组 | 单体 μs/步 | 批量 μs/步 |
| --- | ---: | --- | ---: | ---: |
| Windows x64 | 1,000 | Direct | 26.775 | 8.925 |
| Windows x64 | 1,000 | PtrCall | 52.688 | 35.250 |
| Windows x64 | 1,000 | VariantCall | 113.962 | 96.537 |
| Windows x64 | 1,000 | ComponentPool | 27.437 | 6.863 |
| Windows x64 | 10,000 | Direct | 262.150 | 87.575 |
| Windows x64 | 10,000 | PtrCall | 520.862 | 349.825 |
| Windows x64 | 10,000 | VariantCall | 1090.062 | 883.150 |
| Windows x64 | 10,000 | ComponentPool | 283.850 | 69.075 |
| Node wasm32 | 1,000 | Direct | 82.925 | 31.375 |
| Node wasm32 | 1,000 | PtrCall | 98.125 | 38.737 |
| Node wasm32 | 1,000 | VariantCall | 214.438 | 154.888 |
| Node wasm32 | 1,000 | ComponentPool | 85.863 | 22.112 |
| Node wasm32 | 10,000 | Direct | 748.912 | 249.087 |
| Node wasm32 | 10,000 | PtrCall | 852.800 | 349.363 |
| Node wasm32 | 10,000 | VariantCall | 1971.262 | 1482.162 |
| Node wasm32 | 10,000 | ComponentPool | 710.487 | 186.912 |

本机 10K 的 ComponentPool 批量耗时约为单体的 24.3%（Windows）与 26.3%（Node）。这里同时改变了入口次数和池访问方式。通道组中，批量仍需逐项封送，10K VariantCall 批量的 883.150 和 1482.162 μs 仍显著高于对应 Direct。没有把两组的变化量相加。

## 验证边界

这是单线程、单世界内单程序的 M1 切片。ScriptAsset 携带显式 Observe / Save 标记和字段 ID 清单，支持 16 个 i32 字段、一个 hit(HostState, int) 返回 int 的入口。没有从任意 .das 结构注解自动生成布局。每个组内共享解释器，跨世界各自准备版本，调用期只读 Scene 并写候选脚本状态。调用方须让 WorldManager、语言和宿主分配器存活到组销毁，脚本组须先释放再撤销语言。白名单为开发护栏，不提供进程隔离。

按 scripting §6.2，纯逻辑 L1 和任务指定的默认新增字段分开验证。没有宣称完整 L2、多文件、UI、异步队列或磁盘提交。E02 是无头解释器与宿主调度微基准，未覆盖 20K / 50K、完整 Sprite Benchmark、AOT、真机、浏览器和渠道 SDK。C99 短前缀、错主版本等独立 ABI 套件由 Extension 工作包负责。根工程接线、共享类型归并和独立复核由集成负责人跟进。
