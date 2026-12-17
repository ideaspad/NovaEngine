# M4 真实 daScript 事务热重载

2026-12-15，TASK-005-03，RELOAD-01..03、HOT-01..02。父仓库基线 `339b0396f23a4b65b6634369a35c7524168d9f9b`。在 Windows x64 和 Node wasm32 上分别由同一个进程内的 `nova::reload::ReloadSession` 完成两程序切换。每端 44 项断言，归一化换行后的输出逐行一致，结束时 Foundation 活动分配与字节数均为 0。

**依赖版本差异**　任务描述写为 0.5。指定目录、仓库锁文件和现有脚本模块都指向提交 `886801f9d006a878deb83de86f73f02545459338`。该提交根目录 `CMakeLists.txt` 第 2 行声明 `project (DAS VERSION 0.6.6)`。本次沿用锁定提交与经校验的完整解释器静态库。未验证 0.5，也没有切换依赖版本。

## 复现

在 GameEngine 根目录执行 PowerShell 命令。Python 3.11.0，MinGW GCC 15.1.0，Emscripten 3.1.41-git，Node 26.8.1，CMake 3.27.0-rc4，Ninja 1.13.2.git.kitware.jobserver-pipe-1。

```powershell
$env:PATH = (($env:PATH -split ';' | Where-Object { $_ -notmatch '^F:' }) -join ';')
$env:NOVA_TOOLCHAIN_ROOT = 'C:/AA/.temp/NovaEngine/TASK-008-03/toolchain'
$env:EM_CONFIG = "$env:NOVA_TOOLCHAIN_ROOT/emsdk/.emscripten"
$env:PATH = "$env:NOVA_TOOLCHAIN_ROOT/w64devkit/bin;$env:NOVA_TOOLCHAIN_ROOT/emsdk/install/emscripten;$env:NOVA_TOOLCHAIN_ROOT;$env:PATH"
$env:PYTHONDONTWRITEBYTECODE = '1'
$out = 'C:/AA/.temp/NovaEngine/RELOAD-DASCRIPT/reload-das-20261215'
New-Item -ItemType Directory -Force $out | Out-Null
$env:TEMP = $env:TMP = $env:TMPDIR = $out
python -B tests/reload_dascript/verify.py --output "$out" 2>&1 | Tee-Object -FilePath "$out/verification.log"
python scripts/check_docs.py
python -B -m unittest discover -s scripts -p "test_*.py"
```

验证器复用 [M1 模块的锁定哈希](../../engine/modules/dascript/verify.py)，检查依赖 Git HEAD 和干净工作树。读取 `C:/AA/.temp/NovaEngine/TASK-001-01/run-20261215/{native,wasm}/` 下既有归档，使用 `probes/script` 的公开定义与内嵌 builtin.das。通过现有 `engine/scripting/reload` 独立构建入口编译 Foundation、Reflection、ReloadSession。两个既有 CMake 工程未修改。初次调试时 Emscripten 自动补齐了工具链默认缓存中的 Wasm EH 系统库。正式脚本将 `EM_CACHE` 隔离在输出目录的 `em-cache/`。

| 目标 | libnova_das_full.a SHA-256 | libnova_das_uriparser.a SHA-256 |
| --- | --- | --- |
| x64 | `9f58b0aa230544f76783d785028f517a81024e2f588b46e6fa1d947ad5f4532d` | `09eb6bc590f647324045f80ea50fe87c9f6b91ef7514b9ed671a36cae1da32c5` |
| wasm32 | `ae0d42e0dc89a4f06f9d61da326a9bc157e00927211d67573283be79bf0f1bd8` | `79c8bd77b5ec105eaa5ff23e5e7b5d438412b3d7183a814ad164632003a6474e` |

## 调用路径和范围

- [公共工厂](../../engine/modules/dascript/reload/dascript_reload.hpp)接收 `ProgramId`、`TypeGUID`、资源路径与借用的源文本。用同一会话的 `Register` 和 `PrepareFromClosure(..., factory.Factory(), ...)` 装入首版及候选。工厂只需存活到同步准备完成。候选持有源码副本、模块组、程序和上下文，旧程序在成功提交时释放。所有调用在同一所有者线程完成。
- [私有桥](../../engine/modules/dascript/reload/dascript_reload.cpp)中的 `DaScriptReloadProgram` 实现现有 `IReloadProgram`。每份脚本都实际执行 `compileDaScript`、`simulateProgram`、签名检查及 `evalWithCatch`。只提供 builtin 与 nova_reload，文件访问锁定，禁止可变全局、init、unsafe 和覆盖策略的脚本选项。现有 M1 的 Scene 和 M4 的 Reflection 分别定义了不同的 `nova::EntityRef`，故使用独立解释器环境，未把两个实体定义链接进同一程序。
- 由脚本导出 `describe(var ReloadLayout)` 声明稳定字段 ID、类型和默认值。适配范围为 Int64 与 Bool。导出 `click(var ReloadState, int) : int` 只读写会话复制的草稿。状态保留在 `StateInstance` 中，由现有 `MigrateState` 按字段身份迁移，VM 不持有可跨版本复用的对象指针。候选已捕获快照后拒绝新写入，直到取消或提交。执行异常由解释器桥转换为诊断并重启上下文，失败草稿由会话丢弃。
- 原生测试从磁盘加载五份 [.das 输入](scripts/v1.das)，WASM 通过 `--embed-file scripts` 加载同一批源码，运行时编译。此处验证桌面及 Node 开发态解释器，未覆盖发布态 AOT、文件监听或多线程并发。

## 双端观测

| 编号 | 实测判据和结果 |
| --- | --- |
| RELOAD-01 | 改动根模块 1，依赖闭包包含程序 11、22。第二个程序的错误 click 签名使整批绑定失败，原状态、版本和订阅不变。再准备后显式取消，原程序仍执行 +10。 |
| RELOAD-02 | v2 把新增字段 4294967303 放在原字段 7 之前。二者低 32 位相同。两实例各保留一项并新增一项。后续第二个程序把 7 从 Int64 改成 Bool，真实迁移在第一实例已暂存后报 IncompatibleContent，整批撤回。 |
| RELOAD-03 | 显式 CallLease 未排空、tick 进行中和提交 tick 错误各拒绝一次。待提交期间直接调用和回调写入各拒绝一次。第 2 个 tick 边界同时发布版本 2、2。 |
| HOT-01 | [v1](scripts/v1.das) 点击从 0 到 10，[v2](scripts/v2.das) 在保留 10 后通过一次事件点击达到 30，脚本与宿主均检查 bonus 为 5。 |
| HOT-02 | 旧订阅 ID 失效，新 ID 唯一且有效。一次事件仅投递一次，第二实例仍为 10。失败和取消均保留当前订阅。 |
| 编译失败 | [v3](scripts/v3.das) 缺少加法右操作数，真实编译器在第 6 行报告 syntax error。诊断包含资源路径和行号，v2 继续执行 +20，从 30 到 50。 |
| 调用失败 | v2 写入草稿后主动 panic，分数仍为 50。上下文恢复后正常调用得到 70，bonus 仍为 5。 |

## ADR-0012 与产物

两端测试消费者和独立公共头编译使用 C++20、`-O2 -Wall -Wextra -Werror -fno-rtti -fno-exceptions`。检查自有源码、公共头传递包含、消费者与 reload 归档的解码符号。只有私有桥引入供应商头并启用 MinGW 异常或原生 Wasm EH。最终链接图核对完整解释器、compileDaScript、桥与 ReloadSession 的存在。原生链接使用静态 GCC 和 C++ 运行库，WASM 验证入口链接使用 `-O1`，桥与测试翻译单元均为 `-O2`。供应商实现含标准库，Foundation 统计仅覆盖其分配器管理的对象。

输出根目录保留 `verification.log`、`summary.json`，以及 `verified/{native,wasm}/` 下的 `commands.json`、`header.log`、`consumer-symbols.log`、`reload.map`、`imports.log`、`results.log` 和可执行产物。汇总中记录源码、脚本、依赖和可执行文件的 SHA-256，执行前后核对源码摘要。

| 本轮产物 | SHA-256 |
| --- | --- |
| `verified/native/reload.exe` | `32022d1c5591f340f7165c17a70af5c5214ba592363e9b7a30755cfac149406f` |
| `verified/wasm/reload.wasm` | `8536da9df38d0411ed461002c3aee4b82ccb838a008bc15d6d12b72e313839e5` |

原生 PE 导入 dbghelp、KERNEL32、msvcrt 和 SHELL32。统一验证器退出 0，`parity=true`。文档检查通过 142 份文档，脚本测试 43/43 通过。日志位于输出根目录的 `docs.log` 与 `unit.log`。
