# C01-1220 · TEXT-03 / TEXT-04 驻留表并发复测

以 `d7763f4` 的全局链表作对照。原生候选按表地址选择 32 条链，每条链的锁按 64 字节对齐。MSVC x64 争用时使用处理器暂停指令。注册表额外静态成本约 2 KiB，表和名字的外部布局不变。单线程 Web 沿用单链。

同一个表只有一个写者。使用方先同步发布 `StringName`，再并发读名字。读取 `View` 返回的字节可以和追加并行。调用方必须在清表、释放或析构前结束这些借用。探针在读者放弃字节借用后，仅用返回副本的 `Hash` 和清表并行。跨表检查还覆盖注销同一条链中的节点后旧名字失效、其他名字仍可读。

## 复现

在 MSVC x64 开发者 PowerShell 中从仓库根目录执行。分别对两个源快照使用相同的 [probe.cpp](probe.cpp)，把输出放在仓外不同目录。下列命令示例使用当前源。

```powershell
$out = 'F:/NovaChecks/C01-1220-foundation/replay'
New-Item -ItemType Directory -Force -Path $out | Out-Null
cl /nologo /O2 /std:c++20 /permissive- /W4 /WX /utf-8 /GR- /EHs-c- /I engine/foundation tests/foundation_intern/probe.cpp /Fo:"$out/probe.obj" /Fe:"$out/probe.exe"
if ($LASTEXITCODE -ne 0) { throw 'build failed' }
& "$out/probe.exe" > "$out/samples.csv"
if ($LASTEXITCODE -ne 0) { throw 'intern probe failed' }
```

也可在启用 Foundation 测试的 MSVC Release 构建树中显式构建 `nova_foundation_intern_probe`。该目标不加入默认包。计时时排除线程创建和回收。每个读者每轮执行 100,000 次哈希查询、视图查询及内容检查。输出为整轮墙钟耗时除以总查询对数，适合比较吞吐量。单次延迟和整帧耗时需另测。

## 2026-12-20 本机结果

Windows x64，MSVC 19.44，直接编译，按对照、候选、候选、对照、对照、候选交错运行。每个配置每次预热一轮后测七轮，表中为各 21 轮的中位数，单位 ns/对。

| 同时存活的表数 | 对照 1 读者 | 候选 1 读者 | 对照 4 读者 | 候选 4 读者 |
| --- | ---: | ---: | ---: | ---: |
| 1 | 18.408 | 15.993 | 145.115 | 29.283 |
| 8 | 18.283 | 21.438 | 159.820 | 26.379 |
| 64 | 50.127 | 20.447 | 188.056 | 13.218 |

8 表单读者该批次变慢，保留为复测项。不同编译任务共享本机，调度、表地址与锁碰撞都会影响样本。结果仅适用于这组微测试。

原始记录在 `F:/NovaChecks/C01-1220-foundation/run1/`。对照为 `before4.csv` 至 `before6.csv`，候选为 `pause1.csv` 至 `pause3.csv`。更早的纯分片方案在 1 表 4 读者下中位数从 97.834 增至 115.481 ns/对，见 `before1.csv` 至 `before3.csv` 和 `after1.csv` 至 `after3.csv`。后续在计时区外补了注销遍历，并以 CMake 目标复核功能，见 `probe-final.csv`。
