# R32 交接与版本边界

2026-12-18 · 基线 `7a737b2cc6a06e6b2f9a20aa33ccbf18d2ce3c23` · 集成负责人 nova-8449

[任务台账](../specs/r32-work.md) · [25 领域逐项复核](r32-domains.md) · [验收条件](../docs/engineering/RENDERING_ACCEPTANCE.md) · [上一轮交接](../docs/HANDOFF.md)

## R32B 验证范围

原 R32 已完成第一轮工程验收。补测发现签名 Nano 档的 UI 动作容量与运行时不一致，Web 恢复首次失败后也没有页面操作入口。按 [TD-017 与 TD-018](../docs/engineering/TECH_DEBT.md) 在当前主线 `0dfc28f` 加本轮工作区改动上重新构建。游戏仍用原 131 份文件。R32B 单独保存至 `F:/NovaChecks/r32b-8449/`，不得沿用 R32 的批号、制品或设备通过结论。

## 接手时的事实

|输入|已核实|边界|
|---|---|---|
|R29 原生开发包|Windows D3D12 窗口与启动、红米 GLES3 和 Vulkan 1.1 直装与通用包，Vulkan 五次热恢复|不覆盖增强路径、所有硬件或正式签发|
|R31 冻结源与游戏|46 项工程回归、14 项性能基线、归档回读及桌面双档 11 项通过。红米 Chrome 三档切页和恢复通过|工程批次的产品门禁 BLOCKED，7 项预算或评审、10 项浏览器证据、1 项台账状态。不得作为 R32 的结论|
|Mac 提交 `0a2a66f`|[iPhone 12 开发包](ios-N03-device.md)验证 Metal、归档、方向、回放、恢复及标记文本|样例与 Windows 外部游戏不同。发行签发、首触、真实键盘选词、长稳及 Safari 待 Mac 验收|
|UI 提交 `7a737b2`|同机 Nano AOT 候选与 R30 的 31 分钟对照各采 63 个样本。5 分钟后活动分配增长从 181,516 B 降至 4 B。合并后 UI 18 项和脚本 91 项通过|候选仅验证单档，未证明所有场景没有泄漏。峰值未下降，活动分配不等于进程驻留量|

前批本机证据在 `F:/NovaChecks/r25-8449/index31.json`、`F:/NovaChecks/r5-androidprep/shellprep/mobilewebFit/comparison.json` 和 `F:/NovaChecks/merge-8449-1403/`。Mac 原件按 N03 报告交接。旧 Review 登记保留。交接页中暂停待续的描述仅对原批有效。

## R32 范围

统一使用仓外 Starfall Survivor 工程，先锁定工程和游戏逐文件清单，再生成各端开发包、验签并分别记录冷启、输入、恢复、内存和长稳。Windows 负责本机开发与复验。Mac 负责人使用同一输入验收 iPhoneOS 和 Safari。载荷、签名和测量记录按平台关联，禁止复用旧批次数据填补缺项。原 45 项任务、461 个执行单元和产品预算不变。

L3 为正式集成。L4 逐领域检查必要宿主、实际消费者、异常、预算、长稳、兼容、干净构建和独立复核。缺一项保留原级别。启动时 25 个领域为 L3，无 L4 放行。优先解决同版证据关联与空测量误判，再跑冻结输入回归。仓外批次目录为 `F:/NovaChecks/r32-8449/`，最终结果须按实际记录复核。

## 冻结前的变更与复现

- Android 表面重建按最新尺寸合并到下一帧。附着遇到临时失效时共用两次重试，连续成功呈现 60 帧才恢复额度。Java 模板和两种图形库须一起重建，旧库不提供新版私有 JNI 入口。保留运行时失败的有限重试。测试见[恢复回放](../tests/android/test_game_recovery.py)。
- [UI 测试](../tests/ui/test_ui.cpp)用长度变化的文本验证几何容量复用。独立核对旧版本和当前版本，手机上的内存观察另附。
- [工程终审](../tests/final-review/verify.py)检查无效测量值、批次、清单与结论一致性。R31 旧归档重读通过，原发布判定不变。
- [同源包核验](../tools/project_builder/n04_evidence.py)由人工提供可信公钥和独立清单。支持 Web Nano AOT、Android 双后端、D3D12、Metal。Mac 使用独立密钥时传入其已核实的公钥。默认返回 2 表示仍缺四端执行与复核，返回 1 表示输入被拒。显式使用 `--packages-only` 时返回 0 仅表明本次所列包一致。
- [逐领域核对](../scripts/domain_readiness.py)回读完整工程归档和执行结果，附加证据格式见 `--example`。独立评审须核查原始记录、版本与签名，不因文件存在自动批准。

Windows 在批次根目录按下列命令复核。目录名对应冻结副本及导出文件。清单和公钥应与独立保存的摘要比对后使用。

```powershell
python -B tree32/tools/project_builder/n04_evidence.py --engine tree32 --engine-inventory tree32.json --source g5 --inventory g5.json --key batch32/public.hex --web off32/web-nano-aot --gles3 batch32/GLES3 --vulkan batch32/Vulkan --d3d12 batch32/D3D12 --packages-only
python -B -X utf8 tree32/scripts/domain_readiness.py --stages full32/stages.json --archive q32/final-review
```

## R32 结果

R32 从 `7a737b2` 构建，含本轮未提交改动。交付物均为本地开发验证包。工程复核通过，N04 缺同版 Metal、iPhone 与 Safari 实证，25 个领域保持 L3，产品审批未完成。每个领域的专项、缺口和证据目录见[逐域记录](r32-domains.md)。

### 版本、包与独立回读

| 内容 | 本轮标识 |
|---|---|
| 引擎 1,556 文件，按干净构建清单计算 | `bce1af0191d8efa381ed122c8098bfd634f647c637d10672ca23e5497b2a1388` |
| Starfall Survivor 131 文件 | `1df0f6e294a3311109410eabd3a1516ef2ff5fc5f60231681864bf566d1ff59f` |
| 工程批次与终审输入摘要 | `1976b0abb39c45be842de638d30b5c09` · `3af4680377ad9cf3f18c48d10bf550451e98b4df434b41abab5358f6cd6a7b97`。终审与干净构建按各自的清单编码计算摘要，用原始文件逐项核对 |
| Windows x64 与 Android arm64-v8a | `NovaEngine-Native-R32.zip` · `df4b87e6a993798616ac75fbcef34a9ba797f33d2f269beeee4a507c36882ee5` |
| Web 三档 | `NovaEngine-Web-R32.zip` · `8bd38a05812fc305bb20116d34b379b0bcec355ca82dd8f8f17a358ab115a78c` |
| Mac 交接 | `mac/package01/NovaEngine-Mac-R32.zip` · `ad9733e46d52d19ace754292b2ca0d85b164af76a1d593d80b0e3c62d2f85713` |

以上相对路径从 `F:/NovaChecks/r32-8449/` 起算。原始工程批次在 `q32/`，输入复核与桌面双档验收在 `full32/`。独立回读见 `F:/NovaChecks/r32-readback/readback.json`。三包分别 29、250、2,206 项。Mac 包内 249 个 Web 文件与 Web 交付包逐字节一致，另有 260 份原生对照输入。Mac 按包内 `Mac-START.md` 操作，以本表独立核对摘要，交回同版真机、Safari、工具链、签发与性能记录。

### 工程与产品分列

- WP-14 两条干净构建分别覆盖 NDK 和 Runtime2D 集成，WASM CTest 各 30/30。主批 46/46，同版性能 14/14，归档 240 文件，桌面验收 881 文件。C41 复用逐件核验通过的封存。未调整阈值。
- G16 桌面 Chrome 双档各 11 条件汇总通过。各运行硬件 WebGL2 压力 70,000 帧、分析 3,000 轮重开。C09 的浏览器内部代次子项缺 8 个计数，代次 65,535 与旧句柄拒绝由同批 C++ 专项提供。C11 共 20 个对照时刻，最大浮点差 0。无帧率上限压力、窗口可见呈现和手机游戏分别测量。
- N04 对照 Web Nano、GLES3、Vulkan、D3D12 的签名、源文件、脚本、烘焙内容及着色器。内容摘要 `1112f9fd0c89d94b78c9288082d1bd25443812cd11bf9e24c848e106e64d42ea`，47 项篡改被拒。原生模板和最终程序分开复核。仅 Windows 主机可运行的 iOS 相关检查 41 项通过，Xcode 归档与 Metal 实链留在 Mac 侧。
- 预算站点 Tier A Wasm Brotli 357,260 B，距回归线 592 B。实际游戏 Nano、Nano v2、解释器 Wasm 分别 636,369、636,562、2,137,005 B，首载分别 765,610、774,714、2,290,919 B。解释器 Wasm 超 1,200,000 B 参考值 937,005 B。复算见 `F:/NovaChecks/r32-budget/`。
- 原始发布审核仍有 18 项阻塞，包括 7 项预算或评审、10 项浏览器证据、1 项台账审批。后补实测单列，不重写封存。独立盲测、第二款独立游戏、正式签发、受支持硬件矩阵和预算审批仍缺。两份 Android 工具锁按本机实装重采，37 和 39 项一致，仅离线候选，未给既有包补签。Windows 缺核定的 minimumOS。详见 `F:/NovaChecks/r32-lock/candidate/README.md`。

### 真机与跨端证据

红米 Android 11，两种后端各完成直装和通用包实机验收。AAB、APKS 与内嵌库单独核验。各 20 次新进程启动，首次脚本点击后有效画面均符合。下表按原生包摘要日志到首次 Presented 计时，未清空操作系统缓存。PSS 取 31 分钟净战斗前台最高值，呈现间隔来自设备分段采样。

| Android 后端 | 首呈 P50 / P95 | 5 次 HOME 恢复 | 峰值 PSS | 显示间隔 P95 |
|---|---|---|---|---|
| GLES3 | 144.5 / 160 ms | 同 PID，恢复与 HUD 匹配 | 111,055 KiB | 16.422 ms |
| Vulkan 1.1 | 220.5 / 238 ms | 同 PID，恢复与 HUD 匹配 | 90,194 KiB | 16.462 ms |

Vulkan 验证层诊断包呈现 2,468 与 1,560 帧，覆盖一次前后台恢复，0 警告、0 错误、0 同步风险。诊断包与实机开发包签名不同。Vulkan 增强协商与导入已离线复验，仍需具备相应能力的设备。

`F:/NovaChecks/r32-memory/audit.json` 独立复查 119 份快照。排除预热 5 分钟和每次恢复后 60 秒，GLES3 周期样本 PSS 增加 471 KiB，其中 Java 堆驻留页增加 324 KiB，Dalvik 分配量仅增 1 KiB。GLES3 与 Vulkan 原生已分配量首末分别减少 353、142 KiB。未见持续原生分配泄漏，保留 GLES3 驻留量上行。

红米 Chrome 三档切页、上下文丢失和恢复均通过。Nano 与解释器各 63 点、连续 31 分钟。引擎全局活动分配从启动到末点各增 114,122 B，从第 5 分钟到末点各增 4 B，末 10 分钟净增均为 0 B。仅支持这两档及本场景，不代替 Chrome 进程驻留。证据见 `F:/NovaChecks/r5-androidprep/shellprep/` 下 `final32/`、`soak32/`、`mobileweb32/`。

`F:/NovaChecks/r32-visual/index.html` 对齐四张 600×332 标题卡。Chrome 与 Windows、GLES3 的非文字区 79,812 像素一致，Chrome 与 Vulkan 相差 13 像素，最大通道差 1。字体区域可见差异，不能推断完整画面相同。原始图片、坐标与统计分区一并保留。

### 冻结后复测

原批之外的四个旧验收器在测试或输入检查阶段暴露不兼容。保留关停脚本 3 个失败、WorldCtx 旧夹具编译错误、热更依赖误拒和资产旧 ID 等记录。在主区更新相应测试与说明，未改冻结包及运行时代码。另跑工业预算工具 72/72、WorldCtx 两档各两轮 107 项、热重载 4,240 项和资产烘焙 109,625 项。修正后的结果不并入 46 项原批分母。

关停诊断在同一预算站点使用 SwiftShader 运行两档各五种时机。同步、逐帧与延迟关闭共 6 例正常退出。启动与首帧后提前结束共 4 例按约定抛出诊断记录，设备干净、在用与待回收资源为零。原始记录见 `shutdown/summary.json`，未作为硬件验收。

### Web 可见窗口与启动

桌面为 Windows 10 19045、Chrome 159、RTX 3060 Ti、144 Hz。每档 20 对新配置与保留缓存配置，两个进程分开启动，80 次首击均能进入游戏。保留缓存配置有资源命中，Wasm 请求使用 no-store，没有资源缓存命中。红米 Chrome 151 各 20 个独立游戏会话，保留用户浏览器数据，编译缓存状态未知。

| 平台及计时终点 | Nano AOT P50 / P95 | 解释器 P50 / P95 |
|---|---|---|
| 桌面冷启，导航到中文标题入栈后的下一帧 | 2,638 / 3,686 ms | 3,208 / 3,629 ms |
| 桌面保留缓存，同上 | 1,167 / 3,027 ms | 560 / 781 ms |
| 红米，导航到脚本首击反馈后的下一次动画帧 | 1,416 / 1,483 ms | 3,163 / 3,225 ms |

终点不同，不能跨表比较。桌面两档冷启均未达历史 1,500 ms 参考值，红米分别有 19/20 和 0/20 在该时间内观测到反馈。单次存储诊断显示首次打开 IndexedDB 分别耗时约 716 与 497 ms，不能推断可节省的总时长。在仓外以 Node 测试小资源有界并发，20 对中 17 对更快，配对中位节省 3.34 ms。候选未进入签名包或主区。

桌面每档三轮各预热 30 秒后采 120 秒。Chrome 记录 Nano 与解释器各 51,596 和 51,618 个显示事件。主测每轮显示间隔 P95 为 7.405–7.523 ms，最长间隔分别为 138.846 和 28.138 ms。独立复测最长为 20.745 和 14.752 ms，保留原长帧。输入与帧的唯一关联样本不足，不能据此签核输入延迟。桌面双档 31 分钟各 63 点，预热 5 分钟后活动堆各增加 4 B，末 10 分钟各增加 0 B。Wasm 容量均保持 32 MiB。桌面进程工作集之和会重复计算共享页，移动 Chrome 包级 PSS 不等同于单页驻留。两端均缺相同服务的空引擎、完整换包峰值、系统 IME 与人工输入验证。

明细见 `F:/NovaChecks/r32-desktop/README.md`、`F:/NovaChecks/r32-web-perf/README.md` 与 `F:/NovaChecks/r32-dashboard/index.html`。

### 文档并行更新

冻结后主线加入 `055471d` 和 `0dfc28f`，合计 87 份 Markdown 变动，含 31 份新增文档。R32 的源码起点仍是 `7a737b2`。当前入口保留并行更新，签名包、Mac 交接与工程回读仍引用原始快照。按 [ADR-0030](../docs/adr/0030-pre-release-iteration.md) 复核同代契约与失败恢复，前代兼容已退出准入要求。历史档案的可读性不代表引擎承诺跨代兼容。

本批对应[正式游戏运行链复核](../docs/engineering/TECH_DEBT.md)的 TD-023。TD-014 至 TD-022 及 [P00–P25](../specs/presentation-work.md) 有独立范围。图与上传预检、内容有效范围、窗口原子性、输入容量、恢复入口、项目材质、物理通道、Vulkan 等待和 UI 查找成本仍按各自用例验证。尤其资产烘焙对当前编译 Web 自定义通道做了拒载反例，没有据此宣称项目材质已可交付。
