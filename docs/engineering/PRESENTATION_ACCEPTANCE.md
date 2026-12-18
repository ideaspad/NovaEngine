# 二维表现验收矩阵

按 [ADR-0030](../adr/0030-pre-release-iteration.md) 统一重建本代消费者，不设前代工程通过项。[粒子实施拆解](../../specs/vfx-plan.md) · [专项复测](../engineering/VFX_ACCEPTANCE.md)。

[已定边界](../adr/0029-presentation.md) · [技术方案与专题](../rfc/0016-presentation.md) · [实施计划](../../specs/presentation-plan.md) · [工作包与负责人](../../specs/presentation-work.md) · [原渲染矩阵](RENDERING_ACCEPTANCE.md)

这是验证设计。V00–V17 均未执行，以下数字是测试输入或预期值。模块测试只能证明本层。实际工程从导出、启动、脚本提交到呈现、回收再启动的证据由 P23–P25 汇合。缺输入、缺设备、跳过、执行失败和通过分列。

## 追溯与对照

下列编号后缀同时定位原 FR、TEST、TASK，如 003-03 指 FR-003-03、TEST-003-03、TASK-003-03。保留[产品需求](../product/PRD.md)与旧验收结论，新行不改变 45 项与 461 个子项的分母，也不恢复 005-05。

| 现有需求 | 回归锚点 | 新增对照 |
| --- | --- | --- |
| PRD-001、004 | [002-02、03](../../specs/002-m1/spec.md)、[005-07](../../specs/005-m4/spec.md)、[009-01、02、10](../../specs/009-industrial/spec.md) | V03、04、09、11、17 的身份、恢复、双桥与无头一致性 |
| PRD-002、003 | [004-02、03](../../specs/004-m3/spec.md)、[009-03](../../specs/009-industrial/spec.md) | V05、09、13、15、16 的内容装配、迟到回调和文档生命周期 |
| PRD-005 | [003-01 至 03](../../specs/003-m2/spec.md)、[005-08](../../specs/005-m4/spec.md) | V01、02、05–08、10、13–16 的状态、像素与图依赖 |
| PRD-006、007 | [005-09、11](../../specs/005-m4/spec.md)、[006-01 至 04](../../specs/006-m5/spec.md)、[009-04、08、11](../../specs/009-industrial/spec.md) | V00、12、17 的可重建性、成本、设备与复核 |

P00 冻结相同源数据、构建参数、种子、时间表、颜色空间、相机、分辨率、DPR、覆盖量、预热、采样区间和设备。02、04–12 的可比部分以 Unity 7 7000.0.0b2 Player 为目标，记录包版本和图形 API。本机 b1 包源码只作参照。相机扩展行为、Nova 特有失败语义单列。03 分别锁定 PrimeTween 和 DOTween 版本。15 对比授权的同版官方 Runtime，16 使用本项目 RmlUi。01 用 CPU 参考轨迹，13、14 用已知几何和像素解析值。

序号、身份、调用次数、拒绝类别、逻辑指纹和资源终态精确比较。浮点按预登记绝对与相对误差比较，图像分别登记内部、边沿和透明区的逐通道容差、超限像素数上限及比较色域。保留原图、差异图和首个差异位置。容差缺失时不得补签通过。每个注错样例均保存前态、首次失败、未发布内容、恢复动作及其后的首次有效操作。

**对照资料**　P00 按[Unity 7 行为对照](../architecture/presentation/unity-reference.md)登记各项实测数据。V01 用[三种厂商路线](../architecture/presentation/particle-research.md)区分可比子集，V17 用[组合帧轨迹](../architecture/presentation/frame-walkthrough.md)定位首次跨模块差异。

## 最小复测输入

| 行 | 输入与动作 | 必查结果 |
| --- | --- | --- |
| V00 | 同代仓外工程显式空目录、关闭扩展，独立干净构建两次，对比 Web 初载与恢复、Native 嵌入。另测单节点、四节点、非法 JSON、负容量、缺目录、同号错布局及退役动画字段 | 核对确定性产物、无 Spine 依赖与无常驻扩展池。另跑 wasm_budget_2d 与 check02_asset_evict 的 14 项回归。记录构建与运行时拒绝位置，修正重建后可启动 |
| V01 | 同种子光环与死亡继承速度的火星，逐帧给 0、1、4 步，满池同一步死亡再出生。单、双视口分开测。光环可单验解析式，死亡继承组仅测 CPU 与具备事件队列的 Compute，另测 Auto 和强制 GPU | 先老化再分配，核对出生序号、丢弃、子代下一步更新、位置及尾迹。依赖组不跨端逐步回读。能从命令、常驻数据与读回区分 CPU 算完提交绘制和真正的 GPU 求值。继承组无 Compute 时 ForceGpu 整体失败，Auto 无等价路径才失败 |
| V02 | 同图、同页、同裁剪且容量足够，100 个实例独立闪白。中间一项换固定遮罩贴图再清除。注入参数页越界 | 连续批数依次 1、3、1，首中尾像素正确，无材质复制。坏页预检拒绝且零上传 |
| V03 | 世界线性 0→10、UI 淡入均为 100 ms，走 40 ms 后暂停世界 60 ms 再恢复 60 ms。并排 100/150 ms，在 120 ms 插 60 ms。另测 1 千及 1 万补间 | 暂停末值 4 与 1，恢复后世界为 10，各完成一次。后段从 180 ms 开始。重入、通知不足、目标复用不多写，分开报告稳态分配与组件写入 |
| V04 | 两世界复用局部槽，父节点禁用再启用，尝试保世界变换挂到零缩放父节点。删除组件再建，提交旧引用 | 只在有效激活变化时通知。不可逆时原树不变，合法改挂成功。旧引用和跨世界请求拒绝，无部分批量写入 |
| V05 | 原图 100×60，轴心 (0.25,0.5)，裁剪 (10,8,40,20)，目标 200×120。水平翻转，半尺寸旋转打包，跨页逆序回调 | 左上局部坐标 (−30,−44) 变 (30,−44)。重排不改挂点、颜色方向或引用。新页失败仍显示旧图 |
| V06 | 双角色交叉、脚底等高、任务乱序返回，切换子组独立排序，武器插入手掌之前 | 交换整组，组内身体、武器、手掌稳定。只指定子组脱离。比较最终来源序列与透明区像素 |
| V07 | 双目标跟随、急转、断开、停发、暂停、恢复、同槽复用。长线跨索引上限 | 一次采样，两次抽取。余尾逐点到期，复用首点不串线。接缝 UV 与颜色连续，末段容量不足无部分提交 |
| V08 | 同组两个遮罩重叠，嵌套父裁剪，移除其中一个，反向、忽略、软边分别测。模板位用尽再加一层 | 同组并集受父裁剪约束，忽略项和下个兄弟不受污染。位耗尽须等价覆盖或预检拒绝，重试不漏状态 |
| V09 | 用 0020000000000000 和 0020000000000001 作不同资产键，嵌套双手模板，只改右手。重排、缺页、循环依赖、池回收后旧请求晚到 | GUID 不合并，覆盖与引用正确重映射。坏候选不替换旧树，重试只激活一次，迟到请求不改新实例 |
| V10 | 非全屏视口、不同 DPR、横竖屏，世界点投屏再反投影。跟随目标突变、减震、背景跨负坐标循环 | 视口内往返误差达标，外部命中拒绝。视差接缝连续，震动不积累到逻辑位置，重绘不重复推进 |
| V11 | 三步中第二步 PostUpdate 失败，精确续跑两步，实时积压另用 Tick(0)。双相机加离屏，回调重启并注入呈现失败 | 仅第一步对外可见，重试与正常轨迹相同。表现一次推进、三次抽取。发布后才通知，重启下一轮生效，重绘无重发 |
| V12 | 1、32、128 个角色，64×128 与 8×1024 粒子，另将边长翻倍。按[质量方案](../architecture/presentation/quality.md)输入九个窗口，再缺测 GPU | 分开记录模拟、覆盖、上传、等待与实际呈现。样例仅第 2、9 窗切档。缺失不记零，关键提示仍可见，各档逻辑指纹相同 |
| V13 | 257×129 四角异色，预乘透明重叠、非对称裁剪，离屏二次采样和异步回读。同子资源反馈、池满、销毁后回读、设备重建 | 首行、绕序、透明色和读回一致，只呈现一次。非法依赖不提交，围栏完成前不复用，旧票据失效。重建后下一次采样与回读成功 |
| V14 | 五点简单凹多边形，反向、镜像、蝴蝶结、自交检查超限。弧、环、扇形和渐变在高 DPI 与半尺寸目标复测 | 合法凹形输出三角形 3 个且面积守恒，镜像覆盖一致。非法路径和容量不足均原子拒绝，重试成功。记录误差及细分工作量 |
| V15 | 同骨架两实例处于不同 Sequence 相位，串行与并行各跑双相机。双页换装、翻转、动态槽序、插武器、缺页重载 | 对照页、UV、双色顶点、挂点和事件，隔离 4.2 共享附件写入。姿态每次只求一次，失败仍可播放。未证实隔离禁止并行 |
| V16 | 双层滚动框显示中文、世界镜像、独立 UI 角色和加法火花。暂停、透明度归零、关窗重开同名槽后旧请求晚到 | 布局、裁剪、文字画序和命中正确。世界停而 UI 继续，零透明无残光。迟到回调无效，首次点击成功，读者退出后租约回到基线 |
| V17 | 本代仓外工程核验解释与 Nano 的场景 1024/1025、UI 256/257、效果 64/65 与混合编码 2048/2049。测试零 GUID、未声明键、两世界同槽、角色交叉、技能余尾、离屏入窗、同代热换、重开 | 编码容量与宿主受理分测。P23 验证实际播放。静态首错一致，失败步不丢输入，显示池满不改无头逻辑指纹。清单、操作表或模块错配须拒绝，重建后可再播 |

## 四组补充断言

1. **V01 功能与性能分离。** 按[四节点源数据](../architecture/presentation/effect-asset.md)生成同一份输入。记录[Unity 7 与团结引擎研究中的 A–E 组实验](../architecture/presentation/particle-research.md)和实际制品的差异。第 32 步确认一粒烟雾被丢弃、两粒火星读取旧父位置。第 92 步累计受理数按节点 10、20、30、40 分别为 1、2、4、1。验收组只读测试帧。性能组关闭同步回读，另外记录顶点初值区、可见索引、状态页、调度次数和等待。
2. **V13、16 合成。** 两个 Alpha 0.5 图元整体降为 0.5 透明度，线性透明背景合成结果应为 0.375，逐项误乘会得到 0.4375。关闭窗口后旧票据晚到时应拒绝交付。确认新窗口第一次显示和命中均正确。
3. **V17 编码。** 在隔离的 Nano 编码夹具用生成、销毁、变换和属性四类各 512 条填满操作表。第 2049 条使用尚有容量的相机类别，验证命中总表上限、计数不增加且宿主回放前拒绝。该向量只验证编码，不能拿无效场景引用作提交成功证据。
4. **V17 宿主。** 使用语义合法的重复写入分别到达场景 1024、UI 256、VFX 64 及各自上限加一。先证目标层可达，若某一桥先受分项上限约束，则在该桥测试更早的首错，另用宿主直连夹具测总表。最后一项失败后前缀不对外发布。下一次有效请求只提交一次。详见[双桥分层用例](../architecture/presentation/script-bridge.md)。

## 已有回归与新证据

以下是既有入口，供 P00 记录基线、P25 同版复测。先按[测试指南](TESTING.md)核对 NOVA_TOOLCHAIN_ROOT、NOVA_CHROME、RMLUI_SOURCE_DIR、DASCRIPT_DIR、匹配的 NOVA_DAS_CACHE、slangc 和 Vulkan SDK，登记设备与共享资源。PowerShell 从仓库根执行，每次分配仓外独立目录。

```powershell
$out = Join-Path $env:TEMP ("PRES-" + [guid]::NewGuid())
New-Item -ItemType Directory -Path $out | Out-Null
$env:EM_CACHE = Join-Path $out "em-cache"
python -B ci/verify_clean_build.py --with-runtime2d-integration --output "$out/integration" --jobs 4
if ($LASTEXITCODE -ne 0) { throw "integration" }
Push-Location -LiteralPath (Join-Path $out "integration/src") -ErrorAction Stop
try {
    python -B engine/runtime_2d/verify.py --out "$out/runtime2d"
    if ($LASTEXITCODE -ne 0) { throw "runtime2d" }
    foreach ($suite in @("render2d_gpu","wire03_rendergraph_2d","check01_batcher_gpu","wire05_shader_prewarm","harden_camera2d","ui","data03_ui_autobind","harden_ui_layout","vfx2d","vfx_stress","scene_stress","e2e_asset_bake","data01_cook_runtime","asset_stress","dascript_aot","reload_dascript","wire07_generated_bindings","e2e_script_ui")) {
        python -B "tests/$suite/verify.py" --output "$out/$suite"
        if ($LASTEXITCODE -ne 0) { throw $suite }
    }
    python -B tests/shader_runtime/verify.py --output "$out/shader_runtime" --require-live-sdk
    if ($LASTEXITCODE -ne 0) { throw "shader_runtime" }
} finally {
    Pop-Location
}
```

- P25 在第一个命令形成的仓外源码快照内运行后续专项。结束后再次核对快照摘要与变动列表，任一漂移都不得拼入同版结论。核对 clean_build_report.json 的 source_tree.post_run_clean 为 true、post_run_drift 为空。检查 Runtime2D 的 verify_report.json，要求 wasmWebGL2Gpu.status 为 PASS，spriteABC、hierarchyPixels 为 PASS，diffAfterUploadFailure 为 0。缺 Chrome 时即使进程成功，跳过的浏览器结果仍是缺口。
- 新 V 行由各 P 包交付测试驱动和真实复测命令。先在无扩展构建跑本代空目录场景，再在同一源码跑最小启用组合及完整工程。打印制品摘要、目标、实际后端、资源版本、请求与拒绝计数、对照轨迹、首差和下一有效帧。保留失败输入与日志，禁止将上述旧套件通过算作 V 行通过。
- Windows D3D12、iOS Metal、Android GLES3、Android Vulkan、WebGL2 桌面与移动浏览器分别留证。Web 两端同包。[Android Vulkan](../adr/0028-android-vulkan11.md)同包分别测 1.1、1.2、能力不完整的 1.3 基础路径和能力完整的 1.3 增强路径，禁止静默换 GLES。Headless 单验逻辑。GPU 执行能力由实测特性、编译和管线成功共同决定。
- 按[性能预算](PERFORMANCE_BUDGET.md)和[现有门禁](../../ci/perf_baseline.json)保留原阈值。新增场景执行固定档三轮，各预热 30 秒、采样 120 秒，另做至少 30 分钟长稳。报告各轮有效数、缺口、P50/P95/P99、最大值与资源回收曲线。无批准预算只报告测值。最终按[完成标准](DEFINITION_OF_DONE.md)由独立复核者登记适用范围、未测项及回退结果。
