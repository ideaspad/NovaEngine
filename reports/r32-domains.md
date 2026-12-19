# R32 · 25 领域生产就绪复核表

[本轮交接](r32-status.md) · [任务台账](../specs/r32-work.md) · [分级与原验收主项](../docs/engineering/PRODUCTION_READINESS.md) · [十五项完成标准](../docs/engineering/DEFINITION_OF_DONE.md) · [平台验收矩阵](../docs/engineering/RENDERING_ACCEPTANCE.md)

2026-12-18，起点 `7a737b2cc6a06e6b2f9a20aa33ccbf18d2ce3c23`。继承 25 个 L3 正式集成领域，L4 已批准 0 个。24 号独立作者验证仍阻塞，其余 24 个待验。17 号动画按 [ADR-0020](../docs/adr/0020-core-scope.md) 退出。保留原 [C 组任务](../specs/009-industrial/work.md) 和验收分母。

## 已有证据的适用范围

- R31 指 `8195e75`。Windows 归档根为 `F:/NovaChecks/r25-8449/`。下表专项名对应 `q31/final-review/<专项>/run.log`，结果见 `full31/stages.json`，批次 `16927c5c454d42b3910b0839dcc18d51`。G16 条件见 `full31/desktop/g16_11_conditions_report.json`。46 项工程通过，发布审核仍有 18 个阻塞项。专项通过仅为表中相应路径提供旁证。
- R29 的 Windows 与 Android 开发包先于 R31。红米 Chrome 三档短测及恢复用 R31，连续战斗用 R30 Nano AOT。RFit 是 R31 加几何补丁的单档对照，见 `F:/NovaChecks/r5-androidprep/shellprep/mobilewebFit/comparison.json`。补丁后来合入 `7a737b2`，对照结果仅适用于原测包。
- [iPhone 12 复验](ios-N03-device.md)随 `0a2a66f` 合入。开发签名 IPA 与诊断注入分开，原始设备材料在 Mac。合并几何补丁后的 Windows 专项见 `F:/NovaChecks/merge-8449-1403/`。这批验证未重跑完整四端。

## N04 复验分工

历史列均为 R31，另标版本者除外。链接指向仓内复跑入口。后两列列出应补证据，尚未列入通过数。Windows 主机可运行桌面工具和 Web，Android 设备接入且空闲时另做真机验证。iOS 项由项目负责人在 Mac 侧执行。

| 编号 | 领域 | 主项 | 已有 L3 证据及复跑入口 | 本机补证 | Mac、其他设备或独立复核 |
| --- | --- | --- | --- | --- | --- |
| 01 | Foundation | SUST-01 | [容器消毒](../tests/sust01_container_san/verify.py)三档各 1,062 检查，零泄漏 | 复跑故障负例、回滚、销毁与地址代次检查 | 真机 30 分钟混合负载后核对释放 |
| 02 | Memory | BUD-02 | [内存分域](../tests/bud02_memory_attribution/verify.py)区分受管、GPU 和 Wasm。RFit 末十分钟活动分配斜率为零 | 同版空壳与整局分测驻留、峰值、退出差值及分配失败 | iOS 内存压力与恢复，补齐按平台可得的系统和 GPU 读数 |
| 03 | Jobs | WIRE-02 | [作业驱动玩法](../tests/check04_job_gameplay/verify.py)保留固定步与轨迹摘要 | 比对线程配置、取消及收尾，记录排队尾延迟 | 移动真机 30 分钟，关联温升、频率和调度尾延迟 |
| 04 | Kernel | FIX-03 | [Runtime2D](../engine/runtime_2d/verify.py)固定步、暂停与重开通过 | 复测时间边界、失败步回滚、恢复后第一次更新 | 移动端前后台与长稳，对照同一输入的 tick 轨迹 |
| 05 | PAL | FIX-06 | [Web 宿主](../tests/web_host/verify.py)生命周期、输入、关闭通过。R29 原生窗口和手机已启动 | Windows 缩放与窗口恢复，Android 表面重建，浏览器切页 | iOS 真机首呈后首触、空 drawable 与 Safari 恢复 |
| 06 | Scene | FIX-01 | [生命周期](../tests/soak_2d_lifecycle/verify.py)三档第 4 阶段各 70,000 帧 | 核对反复切关后实体、旧票据、引用与内存 | 真机 30 分钟连续切关，记录峰值和恢复结果 |
| 07 | RHI | WIRE-04 | [RHI](../tests/rhi/verify.py)和 G16 C07 通过。R29 Vulkan 1.1 已实测 | 核对 D3D12、WebGL2、GLES3 和 Vulkan 的屏障、读回、丢失及重建 | Metal 四角与裁剪，Vulkan 1.3 增强路径及其他驱动实机 |
| 08 | Shader | WIRE-05 | [预热](../tests/wire05_shader_prewarm/verify.py)五张采样图无像素差。合并后 Metal 转译通过 | 比对离线包、目标拒载、冷帧和热帧 | Xcode 实链 Metal，复测多设备冷帧和持续切换 |
| 09 | RenderGraph | WIRE-03 | [渲染图](../tests/wire03_rendergraph_2d/verify.py)重试图与参考图无像素差 | 复跑漏声明、部分上传、读写冲突及失败恢复 | 复杂场景真机长稳与资源生命周期复核 |
| 10 | Renderer2D | BUD-03 | [合批](../tests/check01_batcher_gpu/verify.py)恢复图一致，Runtime2D 常规 WaitIdle 为零 | 统计合批、上传、帧时间分位数和背压 | 同场景移动端 30 分钟尾帧与热降频对照 |
| 11 | Camera2D | WIRE-06 | [层级剔除](../engine/runtime_2d/verify.py)像素检查和 G16 C03 通过 | 验证不同 DPR、视口、旋转后的剔除和点选 | 多分辨率及非零安全区实机核验 |
| 12 | Asset | DATA-01 | [烘焙资产](../tests/data01_cook_runtime/verify.py)及 [C41](../tests/c41_swap/verify.py) 同页 A→B→A 通过 | 反复换包与淘汰，检查失败保旧、过期请求和缓存回收 | 同版真机 30 分钟反复换包与驻留测量 |
| 13 | Localization | DATA-02 | [语言与 HUD](../engine/runtime_2d/verify.py)中英图像有差异，iPhone QA 简繁回放通过 | 缺键拒载、HUD 与窗口栈原子切换、字体回退 | 多语言长稳、设备字体与字形缺失复核 |
| 14 | Input | FIX-05 | [宿主输入](../tests/web_host/verify.py)与 G16 C06 通过，红米 CDP 注入恢复首击有效 | 记录点击至提交，验证取消、丢失期间隔离及恢复首击 | 人手触控、移动键盘候选、系统中断后首击 |
| 15 | UI | DATA-03 | [自动绑定](../tests/data03_ui_autobind/verify.py)通过，合并后 [UI](../tests/ui/verify.py) 18/18 含光标定位 | 复核绑定失败回滚、中文换批、几何容量与退出释放 | CoreText、UIKit 与浏览器字形实机长稳 |
| 16 | WindowStack | DATA-04 | [窗口栈](../tests/ui_window_stack/verify.py)三档 17/17 套，3,293 检查 | 弹窗防穿透、关闭首击、恢复次序与绝对裁剪 | 移动系统返回与手势打断，验证恢复后路由 |
| 18 | VFX | DATA-06 | 红米三档 WebGL 恢复前后粒子数一致，[粒子压测入口](../tests/vfx_stress/verify.py) | 核对池上限、代次、失败保旧、恢复首帧 | 低端机降级与真机 30 分钟粒子负载 |
| 19 | Reflection | WIRE-07 | [生成绑定](../tests/wire07_generated_bindings/verify.py)306 检查，确定性摘要一致 | 同代字段表读写与错配拒载，检查原值不变 | 实际工程整套重建与失败后恢复 |
| 20 | Scripting | FIX-02 | [脚本重载](../tests/reload_dascript/verify.py)及 G16 C08 双档语义通过 | 解释器与静态档分别检查重置、失败步、切换和冷启动 | 原生静态档与移动 Web 同脚本轨迹对照 |
| 21 | daScript及C-ABI | SUST-03 | [迁移](../tests/sust03_compat_migration/verify.py)和 [ABI](../tests/abi_compat/verify.py)通过 | Windows 与 Android 同代契约核验、错配拒载和下一次合法装载 | iOS 原生静态插件同版对照，保留拒载反例 |
| 22 | Runtime2D | WIRE-01 | [运行时](../engine/runtime_2d/verify.py)实绘 12 次、恢复像素差 0，G16 双档启动 | 验证驱动唯一性、缺失拒载、阶段交接及同游戏回放 | Mac 用同版游戏输入核对状态、恢复与成本，补独立工程证据 |
| 23 | Diagnostics | SUST-04 | [崩溃诊断](../tests/sust04_crash_diag/verify.py)四配置通过，Shipping 调试绘制符号为零 | 检查构建与会话关联、跨进程回读和发布符号隔离 | 真机崩溃记录、dSYM 对应关系和重启长稳 |
| 24 | AI-Probe | PILOT-03 | [Probe GPU](../tests/probe08_gpu/verify.py)与 [盲修脚本](../tests/blind/verify.py)通过 | 复核开发入口、发布剥离、失败输入与复现记录 | **阻塞**。独立作者完成 BLIND-03 和 PILOT-03，保留分母及失败轮次 |
| 25 | Packaging | C25-01 | [导出](../tests/export/verify.py)具有可重复摘要，合并后 [发布恢复](../scripts/test_publish_recovery.py)纳入脚本检查 | 锁定输入、验证签名、目录重叠拒绝、中断恢复及同代候选原子发布 | 获批签发输入、iOS 同代归档与安装失败恢复 |
| 26 | Testing与CI | C26-02 | [终审](../tests/final-review/verify.py)46/46，性能 14/14，归档已回读 | 隔离干净构建、双档 G16、同源校验和失败样本归档 | 移动真机长稳、Mac 证据回交及独立复核 |

## 晋级条件

各行还须覆盖所需宿主上的同版制品、预算、内存、长稳、兼容性、异常恢复、隔离干净构建及独立复核。按[产品规程](../docs/engineering/PRODUCTION_VALIDATION.md)记录实测或有依据的 N/A。引擎计数不替代进程驻留，模拟输入不替代真实手指，注入丢失不替代真实驱动故障。缺项保持待验或阻塞。

后续复核按领域与目标分别追加记录，保留旧判定。每条应包含主项、宿主和设备、修订与依赖锁、制品摘要、场景及输入、预期与实测、失败后的下一次操作、原始证据、执行人、复核人和日期。通过后由集成负责人更新总表。

## R32 本机回读

下表只列本轮新增证据和主要缺口。原表中的必要宿主与完成标准继续适用。批次 `1976b0abb39c45be842de638d30b5c09`，工程结果见 `F:/NovaChecks/r32-8449/domains32.json`。额外专项与冻结后验收脚本修复单列，不充当原批通过。保留 L3 共 25 个，未批准 L4。

| 领域 | 记录 | 已验证的部分 | 后续验收重点 |
|---|---|---|---|
| 01 Foundation | C | 容器三档各 5,225 项，句柄 100,000 次循环，数学与字符串专项通过。 | 补真实工程跨宿主释放、整套重建和内存压力复核。 |
| 02 Memory | B、M | 内存域 23 例、2,851 检查，成功识别故意泄漏。红米两档共 119 份内存快照。 | GLES3 驻留量上行需追踪，缺 iOS 压力和统一空载口径。 |
| 03 Jobs | B | 作业 12 组 × 500 轮，三档指纹一致。 | 补移动端负载下的排队尾延迟、时钟与帧关联。 |
| 04 Kernel | C | 内核 11,347 检查，三档泄漏为零。 | 同输入跨端 tick、失败步恢复与真机前后台联测。 |
| 05 PAL | N | Android 两后端各 20 个冷进程、5 次恢复。Windows 窗口、缩放、失焦与脚本输入实测。 | Mac 复核空 drawable、旋转、首触与 Safari 生命周期。 |
| 06 Scene | B、C | 50K 多世界三档各 1,000 tick。多世界过期拒绝 1,383 次。三档生命周期各 70,000 帧。 | 连续切关后的驻留与回收、实际显示时间戳。 |
| 07 RHI | R、N | RHI Null 三档各 2,166 检查。Vulkan 1.1 验证层 0 错误、0 警告、0 同步风险。D3D12 逻辑设备移除与重绘通过。 | GBV 受调试层阻塞。缺硬件故障 DRED、Vulkan 增强真机和 Metal。 |
| 08 Shader | R | 两棵异序冷构建一致，36 模块、34 项拒载，叶子变化仅 2 项失效。 | Metal 实链、不同驱动冷帧及切换长稳。 |
| 09 RenderGraph | Q | 渲染图声明、上传失败与重试专项通过，按本批日志复看像素及资源状态。 | 各端复杂场景长期资源轨迹。 |
| 10 Renderer2D | R | Renderer2D 27 例 501,459 项，含录图、拆分与公共头核查。 | 同场景合批尾帧、移动端热稳定与参考设备预算。 |
| 11 Camera2D | R、G | Camera2D 三档各 31,295 项。桌面 C03 双档通过。 | 非零安全区与多分辨率旋转点选。 |
| 12 Asset | T | 资产压力每档 154,812 项。烘焙测试改正旧工程输入后在主区通过 109,625 项。 | 验收游戏 30 分钟反复换包、失败保旧及缓存回收。 |
| 13 Localization | T、N | 双向文本和 Unicode 压测通过，红米脚本触控切语与首击通过。 | 七语实际操作与缺键恢复、字体回退和跨设备视觉复核。 |
| 14 Input | T、G | 输入加固及 C06 双档通过，红米两后端各 20 次触控脚本反馈一致。 | 自然手指、软键盘候选、系统打断后的端到端显示延迟。 |
| 15 UI | U、G | 等长输入未检出旧问题。长短文案交替 20 对由增加 27,840 B 变为 0 B。主批 UI 和自动绑定通过。 | 设备字体差异、IME 候选、不同 DPI 的内存和长稳。 |
| 16 WindowStack | G、N | 窗口栈回归、桌面 C05 四层交互和红米暂停恢复通过。 | 系统返回、手势打断、弹窗后首次真实触控。 |
| 18 VFX | T | 粒子压力专项在主批外通过，分列浏览器上下文恢复。 | 低端机降级、实例池和恢复首帧逐项采样。 |
| 19 Reflection | T | 反射加固与生成绑定通过，保留字段表异常与摘要。 | 同代独立工程整套生成、失败回滚和复原。 |
| 20 Scripting | T、G | 热重载专项修复后两遍 50 轮，4,240 检查、501 个上下文释放。G16 双档确定性通过。 | 原生和移动 Web 同输入的逐 tick 对照。 |
| 21 daScript及C-ABI | X、Q | ABI 兼容和迁移主批通过。WorldCtx 夹具修复后两档各跑两次 107 项，8 个漏清理反例均被检出。 | iOS 静态插件错配拒绝、同代契约与重试。 |
| 22 Runtime2D | X、G | 真实脚本与 UI 集成、WASM/WebGL2 引擎回归及外部游戏桌面双档通过。 | 同一输入日志的跨端状态序列与第二款独立作品。 |
| 23 Diagnostics | O | 诊断开发版 2,102 项、Shipping 2,057 项，消毒器指纹一致。 | 真实设备故障留档、重启关联与 dSYM 配对。 |
| 24 AI-Probe | O、X | Probe 加固 1,929 项，11 个泄漏反例被检出。创作工具 33/33。 | 仍阻塞，BLIND-03 与 PILOT-03 须独立作者和完整试次记录。 |
| 25 Packaging | O、N | 导出加固 1,084 项。同版四份包输入比对，47 个篡改反例被拒。 | 正式签发、获批工具锁、iOS 成包与发布失败恢复。 |
| 26 Testing与CI | Q、G | 同批 46/46、性能 14/14、归档回读 240 文件。关停诊断修复后工业预算工具 72/72。 | 18 个原始发布阻塞，须逐项对照产品证据并独立审批。 |

### 证据目录

Windows 证据根目录为 `F:/NovaChecks/`，O 组位于 D 盘。文件核对方法及平台实测见[交接说明](r32-status.md)。

- Q · `r32-8449/q32/` 与 `r32-8449/full32/stages.json`。G · `r32-8449/full32/desktop/` 和 `r5-androidprep/shellprep/mobileweb32/`。
- N · `r32-8449/windows32/`、`r32-8449/android32/`、`r32-8449/n04.json`、`r32-8449/unified32.json` 和 `r5-androidprep/shellprep/final32/`。M · `r32-memory/audit.json`、`r5-androidprep/shellprep/soak32/`。
- B · `r32-budget/stress1/summary.json`。C · `r32-contracts/a1/report.json`。R · `r32-render/t1/results.json`。U · `r32-g11hud-01/`。
- T · `r32-content/summary.json` 和 `r32-content/main1/index.json`。X · `r32-extra/index.json`。O · `D:/NovaChecks/r32-ops/heavy/ops.json`。

旧版输入和负例继续保留。Foundation 额外验证在仓外按原锁恢复 LF 后完成，MSVC 与 WASM 的自有及桥接四档指纹一致，原 MinGW 和可选 Godot 上游对照未执行。开发包与探针、资产实测与预算站点、引擎活动分配与进程 PSS 均按不同口径归档。

### 未发布期的后续复核

据 [ADR-0030](../docs/adr/0030-pre-release-iteration.md)，后续统一按同代输入和整套重建核验。保留旧测试统计、同代原子性、失效句柄、错误摘要、热替换恢复和平台能力边界，取消跨代成功装载及回退要求。冻结报告中的历史条目仍按当时口径读取。
