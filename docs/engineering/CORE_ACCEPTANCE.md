# 核心研发验收矩阵

**适用范围**　本表用于原 CORE 交付。新架构按 [ADR-0033](../adr/0033-engine-library.md) 和 [SPEC-010](../../specs/010-library/spec.md) 执行，复用旧反例时按[迁移对照](../../specs/010-library/research.md)明确保留的工程保证。

[任务、依赖与写入登记](../../specs/core-work.md) · [完成标准](DEFINITION_OF_DONE.md) · [验证命令](TESTING.md) · [证据模板](../templates/EVIDENCE.md) · [恢复契约](../rfc/0019-runtime-transactions.md)

**适用范围**　核心研发的工程验收。首批依据 `ad91a17`。只有 CORE-01 的 Python 生成差分在本轮实际运行。其余以源码核查和拟验收场景为起点，不能按缺陷数或已通过数统计。下列路径是现有测试的扩展入口，并不表示现成断言已覆盖场景。台账独占维护负责人、依赖与状态，本页按同号给出验收输入和判据。

## 每项如何交付

1. 按台账回查原 PRD、FR、TEST、TASK、C 组及模块规格。标明正式消费者、测试目标、构建档、输入、算法或资源版本和预期误差。能力已有实现时先复测，证据充分则只交验收结果。新增能力超出已定契约时先交影响和方案。
2. 固定输入复现，记录成功路径、失败前、失败后和下一次成功。保留最小反例与种子。涉及容量时测恰好满和超一项。跨步操作区分已提交前缀、未提交候选及迟到回调。只报告实际观测，缺证列未测或阻塞。
3. 实现修复并让反例成为可重复执行的回归。用正式入口观察结果，保留对照。用例不得只断言生成文件含某字符串，或只从测试直调底层助手。诊断关闭时不得改变玩法结果。性能项记录同构建、同输入的实测与预算，理论收益另列。
4. 使用[证据模板](../templates/EVIDENCE.md)在原任务证据下追加本次记录。无合适位置时先领独立记录路径，例如 `reports/core/CORE-01.md`，由集成负责人在台账行链接。同一证据供关联任务引用。按 15 项检查标注范围，不改原门禁、历史失败及测试分母。

## 1 优先修正与接入

### CORE-01

**输入配置贯通**　从 starter-2d 导出两档工程，改 move 死区 0.12→0.32 后同一幅度 0.2 输入应有不同结果。切 gamepad 档，触发 dash_strike，双桥查到同一完整 ID。坏档拒绝后原档仍生效。

**构建器差分已复现，宿主效果待测。** 在 `ad91a17` 的 Windows、Python 3.14.6 下从根目录执行以下 PowerShell，输出 `combo [('dash_strike', 9337575035492887576)]` 和 `same True`。[生成器](../../tools/project_builder/nova_builder/action_map.py) 生成局部配置常量，[脚本桥](../../engine/runtime_2d/runtime_script_world.cpp) 的组合键枚举只接收 32 位 ID。先统一标识和冲突规则，禁止静默截断。还要检查全局与单动作校准优先级。用 外部工程流水线测试 `tools/project_builder/test_e2e_scaffold_game.py` 验证导出宿主真正消费配置。仅生成文本变化不足以证明修复。

```powershell
@'
import sys
sys.path.insert(0, "tools/project_builder")
from nova_builder.scaffold import _render_actions_json
from nova_builder.action_map import compile_project_map, validate_project_map
p = _render_actions_json()
print("combo", [(x["name"], x["comboId"]) for x in validate_project_map(p)["combos"]])
a = compile_project_map(p, "cfg")
p["contexts"][0]["actions"][0]["analogCalibration"]["innerDeadzone"] = 0.32
print("same", a == compile_project_map(p, "cfg"))
'@ | python -B -
```

测试入口　[tools/project_builder/test_action_map.py](../../tools/project_builder/test_action_map.py)

### CORE-02

**组合键与消费顺序**　同一步 A↓A↑B↓ 不触发，A↓B↓A↑ 只触发一次。切换消费开关检查低优先级接收者，回滚再提交不重发，失焦后不残留按键。

**时序风险待复现。** 在 [InputRouter](../../engine/input/input_router.cpp) 核对 held、justPressed 与事件时间戳。固定两组事件在同一步内，交叉验证 `consumeOnTrigger` 开关。将回滚样本接入 [输入事务测试](../../engine/runtime_2d/tests/test_input_transaction.cpp)，区分 Chord 和 Sequence。

测试入口　[engine/input/tests/test_input.cpp](../../engine/input/tests/test_input.cpp)

### CORE-03

**纹理限制与预算**　按封装后的字节数测上限前、等于、超过和 2048² RGBA8。构建与加载裁决一致。运行时提额、降额要与底层实际接受量一致，失败后旧图与账本不变。

**静态边界，待实跑。** [图集尺寸检查](../../tools/project_builder/nova_builder/pipeline.py) 允许 2048²，[运行时封装](../../engine/runtime_2d/runtime_project_textures.cpp) 后为 16,777,224 B，默认单件和在途各 16,777,216 B。核对 [底层限制](../../engine/asset/asset_manager.cpp) 与外层调额，分开计量像素、封装、暂存、旧租约与 GPU。先确定预算口径，保留超限拒绝样本，不能靠放宽阈值通过。

测试入口　`tests/asset_stress/`

### CORE-04

**资源公开接口与热换**　独立消费者只含正式头即可配置预算、取租约、热换和收缩。持旧租约时撤销一次、提交一次，旧值可读，新值只发布一次，释放后退役内存归零。

**接口核查。** 核对 `ConfigureRuntime2DAssetBudget`、`AcquireRuntime2DProjectTextureLease`、`BeginRuntime2DProjectTextureReload` 和 `TrimRuntime2DHostMemory` 等测试自行声明的函数。明确哪些对外提供，内部能力经正式外层 API 验证。独立编译单元不得抄写声明或包含私有实现。

测试入口　`engine/runtime_2d/tests/test_wave_integration.cpp`

### CORE-05

**脚本实体完整身份**　未命中与 UUID (1,0) 可区分，(1,7) 与 (2,7) 可分别查回并修改正确目标。双桥在等距、换世界及失效引用下遵循同一契约。

**返回值存在歧义。** [身份契约](../../engine/runtime_2d/script_world_api.hpp) 允许高位非零且低位为零。[解释桥](../../engine/runtime_2d/script_bridge_das.cpp) 与 [NanoAOT](../../templates/web/runtime2d_nano_aot_module.das) 的 `world_find_nearest_entity` 都只返回低位。明确命中标志与完整身份的取得方式，同步生成绑定、调用方和等距排序样本。

测试入口　[tests/reload_dascript/test_world_modes.cpp](../../tests/reload_dascript/test_world_modes.cpp)

### CORE-06

**空间查询对等**　真实世界只有一个未激活原点实体时，半径 1 命中数应为 0。逐项比较零层掩码、偏心精灵、空集和满载，核对矩形、圆形、最近查询与稳定顺序。

**过滤分歧待实跑。** 核对 [SceneWorld](../../engine/scene/world/world.cpp) 的 active、layerMask 和 [AOT 快照](../../templates/web/runtime2d_nano_aot_host.cpp.tmpl) 实际携带字段。用真实 SceneWorld 作对照，不能只让两套 mock 互比。分别运行 [契约检查](../../tests/reload_dascript/verify_world_bridge.py) 与 [双模式检查](../../tests/reload_dascript/verify.py)，各自使用独立的仓外 `--output` 目录。

测试入口　`tests/reload_dascript/`

### CORE-07

**时间控制回滚**　固定步设置 0.5 倍速和 100 ms 停顿，再注入 PostUpdate 失败。提交步数不变，倍速和剩余停顿恢复，清故障重试只应用一次，UI 时钟按契约推进。

**Wave 12 已有控制入口，回滚待测。** 复用 `MutateCameraForPostUpdateRollback` 和 `visFault.failNext`，在 `StepFixedTicks(1)` 的同一步请求两项修改。核对 [脚本操作应用和撤销](../../engine/runtime_2d/runtime_script_world.cpp)、[后续失败点](../../engine/runtime_2d/runtime_app_sim.cpp) 与 [内核回滚](../../engine/kernel/core/kernel.cpp)。补非默认初始时间状态与实时驱动对照。目标 `nova_runtime_gameplay_w10_tests`。

测试入口　`engine/runtime_2d/tests/test_runtime_gameplay_w10.cpp`

### CORE-08

**Spine 正式入口**　脚本双层换装和混合成功，坏末层保留旧姿态。配置骨骼挂点和事件触发后由普通帧驱动火花，禁止测试手动调用同步或排空助手代替。

**Wave 12 已有辅助实现。** 对照 [表现命令](../../engine/runtime_2d/runtime_presentation_commands.cpp) 和 [事件到特效的桥](../../engine/runtime_2d/runtime_vfx_transaction.cpp)。从双脚本入口经 Runtime2DApp 正常推进验证。皮肤键越界在预检拒绝，回执只反映实际应用结果。姿态内部语义归 37，多发射器事务归 38。

测试入口　[tests/presentation/integration/test_runtime_spine_app.cpp](../../tests/presentation/integration/test_runtime_spine_app.cpp)

### CORE-09

**平台事件与震动**　从脚本到平台输出，失败步零震动，提交后一次，失焦或断连停振，重连拒绝旧代请求。旋转或缩放后画面和输入坐标使用同一版本，拒绝非法尺寸后可恢复。

**分段实现已存在，整链待测。** 脚本提交、[运行时控制器](../../engine/runtime_2d/runtime_app.cpp)、[Windows 宿主](../../shells/windows_dx12/windows_host.cpp) 与 [Web 宿主](../../templates/web/runtime2d_host.js.tmpl) 分层核对。发出 `TriggerHapticsPulse(0, 0.5, 0.25, 80)`，先用记录接收器核对次数，再分别验证支持的宿主。对照 窗口用例 `shells/windows_dx12/tests/test_windows_display_haptics.cpp` 检查宿主与应用的显示快照。无设备只能报告软件路径。

测试入口　[tests/web_host/check.cjs](../../tests/web_host/check.cjs)

### CORE-10

**Wave 1–12 调用链核对**　逐项记录版本、公开入口、正式调用者、构建模板、可观察结果与恢复用例。查 C23 遥测、C24 Probe、C25 导出，只有测试调用或未接入时回指责任包，缺项保留。

**只读交付。** 从 [交接](../HANDOFF.md)、[工程欠项](TECH_DEBT.md) 及 `0fc5557..ad91a17` 的实际修改建立索引。逐条写“已接通 / 部分接通 / 仅测试 / 未找到 / 待运行”，注明查过的文件、符号和修订，交给集成负责人。P0 反例优先回传，不等待全表完成。

测试入口　`tests/final-review/`

## 2 基础设施

### CORE-11

**容器、文本与数学边界**　自引用扩容、移动元素、非法 UTF-8、退化矩阵分别跑合法和失败输入。拒绝后值、析构数和视图有效期符合契约，再写入成功。

测试入口　`tests/harden_containers/`

### CORE-12

**分配失败注入**　先数分配点，再逐次使第 N 次分配失败。部分构造只销毁已构造项，仍持有的数据可读，解除注入后成功。记录首个漏测点。

测试入口　`tests/stress_wasm_oom/`

### CORE-13

**分域记账与峰值**　并发分配、登记失败、释放被拒后重试。按域对齐当前量与峰值，未测不得报零，实际归还前不扣账，重试不二次释放。

测试入口　`tests/memory_domains/`

### CORE-14

**帧临时内存**　嵌套临时分配、对齐边界、空间耗尽后复位。跨帧任务用稳定副本或票据，复用原地址后旧回调不能读写新块。

测试入口　`tests/memory_domains/`

### CORE-15

**任务取消与排空**　覆盖排队、运行中、完成后取消及销毁世界。取消与排空后迟到结果不得写入新世界，下一批能运行且无票据残留。

测试入口　`tests/job_stress/`

### CORE-16

**多线程确定性归并**　同种子跑单线程回退及可用的 1、2、4、8 工作线程，打乱完成次序。逐步比较输出顺序、摘要和首错，记录首处分歧。

测试入口　`tests/check04_job_gameplay/`

### CORE-17

**句柄与代次**　覆盖首槽、接近代次回绕、同槽重用和相同局部编号跨世界。旧引用必须失效，新对象可读写，非法销毁不误伤。

测试入口　`tests/harden_handles/`

### CORE-18

**初始化与重复重启**　逐阶段注入初始化失败，随后启动、关停和再次启动。回调、资源、线程计数恢复基线，首个有效固定步可完成。

测试入口　`tests/soak_2d_lifecycle/`

### CORE-19

**公共头与依赖隔离**　单头独编、最小消费者链接、无头隔离。区分自有目标、私桥、公共头与最终产物，禁用 STL 的负例必须被检出，第三方归属可追溯。

测试入口　`tests/abi_compat/`

### CORE-20

**稳定帧分配**　分别记录冷启、预热后、满载与恢复的固定步、输入、提取分配次数和峰值。零分配承诺逐项断言，其他按原预算，未计量路径单列。

测试入口　`tests/bud02_memory_attribution/`

## 3 场景与运行时

### CORE-21

**实体与层级变换**　批建深树，重挂并按模式保留世界变换。拒绝环与失效父节点，失败后树和快照不变，重试与逐个操作等价。

测试入口　`tests/scene_stress/`

### CORE-22

**空间索引与批量查询**　实体增删移动后与全扫描对照集合、顺序和截断计数。分规模记录更新、候选量、查询成本，按实测决定是否更改索引。

测试入口　`tests/scene_stress/`

### CORE-23

**Prefab 与组件生命周期**　同源多实例各自独立。末个组件构造失败时撤销整批，依赖引用归还，再实例化成功，旧句柄不可复活。

测试入口　`engine/scene/tests/`

### CORE-24

**多世界切换**　两个世界复用局部编号，切换时投递旧输入和异步票据。不得污染新世界，切换失败后原世界仍能推进。

测试入口　`tests/stress_multiworld/`

### CORE-25

**跨模块固定步事务**　输入、场景、脚本、时间、UI、表现候选逐段拒绝。对比已提交前缀与回执，失败无外部副作用，下一步重试只消费一次。

测试入口　[engine/runtime_2d/tests/test_runtime_2d.cpp](../../engine/runtime_2d/tests/test_runtime_2d.cpp)

### CORE-26

**脚本热换与迁移**　同代合法状态迁移后仅新实例有效。拒绝坏字段表、版本错配与中断，原脚本仍可执行，重试无重复订阅。

测试入口　`tests/stress_hot_reload/`

### CORE-27

**绑定覆盖与类型**　枚举正式可脚本化接口，对比生成绑定、双桥类型宽度、可选值和错误码。错布局、截断和漏项要可定位，补项后真实调用成功。

测试入口　`tests/wire07_generated_bindings/`

### CORE-28

**解释执行与 AOT 差分**　以同一轨迹逐步对照输入、实体、查询、资源、命令、回执和错误。故意制造一次差异应报告首步及最小输入，修正后同轨迹通过。

测试入口　`tests/reload_dascript/`

### CORE-29

**异步资源取消**　读前、读中、回调前取消并热换同 GUID，释放再复用槽。旧结果不得覆盖新资源，退订不重复，下一请求完成。

测试入口　`tests/asset_stress/`

### CORE-30

**时间域与回放**　30、60、120 FPS 输入等时轨迹，含暂停、慢放、停顿跨帧和补步上限。比较约定固定步、丢时、表现与 UI 时钟，重放定位首差。

测试入口　`tests/harden_kernel/`

## 4 图形与表现

### CORE-31

**设备与资源代次**　提交后延迟完成再销毁，旧设备回调不得回收新代资源。强制失效后重建，读回下一有效帧。Null 故障注入与实际后端分列。

测试入口　`tests/harden_rhi_null/`

### CORE-32

**RenderGraph 部分提交**　多 Pass 尾段非法读写必须预检零写入。已提交前段后制造失败，仅发布真实完成的范围，下一帧可恢复。

测试入口　`tests/wire03_rendergraph_2d/`

### CORE-33

**二维排序与合批**　同量化 Y、相同材质、交错透明对象和嵌套裁剪对照原画序。切换纹理、材质、裁剪或容量时断批原因和实绘一致，坏键不污染下一帧。

测试入口　`tests/check01_batcher_gpu/`

### CORE-34

**Shader 与管线缓存**　同变体重复加载命中，改变设备或布局强制失效。损坏缓存拒绝后可重建，记录冷、热创建耗时和遥测，离线检查不能代替运行时绑定。

测试入口　`tests/wire05_shader_prewarm/`

### CORE-35

**纹理上传与替换**　局部上传越界、提交失败、旧帧仍在读时替换，核对像素和待退役字节。重试只切一次版本，实际完成后释放旧资源。

测试入口　[engine/runtime_2d/tests/test_catalog_texture_transaction.cpp](../../engine/runtime_2d/tests/test_catalog_texture_transaction.cpp)

### CORE-36

**离屏目标与多视口**　双相机共用同一姿态，世界与离屏分别读回。反馈环或非法尺寸拒绝后旧像素和点选保留，旋转恢复后屏幕与世界坐标往返一致。

测试入口　`tests/harden_camera2d/`

### CORE-37

**Spine 姿态与事件**　混合、换装后投递旧异步姿态，不能覆盖新版。多视图同事件送达一次，同名不同源序号分别送达，队列满和恢复可追踪。

测试入口　[tests/presentation/integration/test_runtime_spine.cpp](../../tests/presentation/integration/test_runtime_spine.cpp)

### CORE-38

**粒子、拖尾与组合效果**　同批重复事件只触发一次。末目标非法时整批回滚，重试只播一次。旧代事件不能触发同 ID 新实例，多相机不重复推进，停止发射后拖尾完结再回收。

测试入口　`tests/presentation/runtime_vfx/`

### CORE-39

**动态绘制与几何缓存**　对照圆弧、曲线、虚线、九宫格和裁剪的顶点与像素。退化输入、精确满载和超一项时无半成品，重复绘制核对缓存与分配。

测试入口　`tests/presentation/integration/test_tween_painter_w10.cpp`

### CORE-40

**组合帧与恢复**　同帧绘制 Sprite、Spine、VFX 与 UI 到主屏和离屏。对照画序、像素、命中、回执，注入末段失败后下帧恢复，无双推进或资源增长。

测试入口　[tests/presentation/integration/test_runtime_presentation_e2e.cpp](../../tests/presentation/integration/test_runtime_presentation_e2e.cpp)

## 5 UI 与文字

### CORE-41

**字形缓存与回退**　混排中英、缺字、Emoji，强制图集扩容和回收。检查字体选择、测量和实际字形位置，失败后旧页仍可画，重试无悬挂引用。

测试入口　`tests/font_runs/`

### CORE-42

**Unicode 排版**　覆盖组合音标、ZWJ、换行边界和非法序列。换行、选择、删除不得劈开字素簇，测量与实际布局一致，缺能力明确报告。

测试入口　`tests/stress_unicode_i18n/`

### CORE-43

**双向文本与整形**　阿拉伯文混合数字和拉丁文，核对字形、方向、光标及选择映射。缺整形或双向能力明确拒绝或按契约降级，不能以反转字符串代替。

测试入口　`tests/loc_bidi/`

### CORE-44

**输入法与编辑**　组合输入时切焦、撤销、提交和删字符。预编辑不重复写入，候选关闭后再输入成功，平台输入法与合成事件分测。

测试入口　`tests/ui/`

### CORE-45

**布局与屏幕适配**　旋转、DPI 和安全区变化同步更新布局、裁剪及命中。布局拒绝保留旧快照，恢复后实际点击落在绘制控件上。

测试入口　`tests/harden_ui_layout/`

### CORE-46

**焦点与事件分派**　键鼠、手柄、触控切换，模态关闭和失焦取消捕获。旧指针不得穿透，焦点按规则归还，下一次确认仅触发一次。

测试入口　`tests/ui_window_stack/`

### CORE-47

**虚拟列表与滚动**　长列表快速滚动、嵌套滚动、删项后复用节点。旧异步结果不得写到其他行，焦点指向有效项，记录可见节点数、重绑次数和峰值。

测试入口　`engine/runtime_2d/tests/test_runtime_ui_components.cpp`

### CORE-48

**跨窗口生命周期**　同键同深度重开并投递旧窗口关闭和输入事件。新窗口不受影响，离屏与主窗口命中独立，关闭后无残留订阅。

测试入口　`tests/ui_window_stack/`

### CORE-49

**UI 热换与恢复**　更换主题、字体、图集时末项失败，旧布局、焦点、可见像素和引用保持一致。修正后整批切换一次，旧资源可回收。

测试入口　`tests/data03_ui_autobind/`

### CORE-50

**UI 与表现综合回归**　UI 预览与世界复用同一姿态，暂停时 UI、粒子按约定时钟推进。切语言、关窗、重开、重建设备后复核像素、命中和存活资源。

测试入口　`tests/presentation/integration/`

## 同版工程复核

| 复核内容 | 对照和通过条件 |
| --- | --- |
| 清单与构建 | C26-01 冻结实际修订、本地差异、工具链、依赖、生成器与输入摘要。在仓外干净目录重建受影响的引擎、宿主、模板、脚本和测试。对照 [检查指南](TESTING.md) 列出用例数、失败、跳过和未运行项 |
| 确定性与恢复 | 复用 25、28、30 和 50 的同一输入，对照单线程与多线程、解释与 AOT、无头与实际宿主。记录随机种子、首个分歧步和重试。保留内存失败、并发、生命周期与可用 Sanitizer 的完整结果 |
| 图形与设备 | 按 [四端范围](../adr/0024-four-platform-delivery.md) 分开记 Windows D3D12、Android GLES3 与 Vulkan、iOS Metal、WebGL2 桌面与移动端。对应能力按实际覆盖判定，Null 和模拟结果不外推。引擎级技术验证不依赖第二款游戏 |
| 预算与长稳 | 按 [原预算与方法](../roadmap.md) 固定负载和采样区间，记录帧耗时、分配次数、驻留峰值、资源斜率与异常恢复。未采集、真实零值和估算分列 |
| 独立复核 | C26-02 按台账逐行对照原始记录，复跑反例，核实失败后下一次操作。已改动的上游要重验受影响消费者。区分任务完成、领域等级和产品放行，技术验证不能关闭外部生产条件 |

每次交回前在仓库根目录用 Python 3.11+ 执行以下公共检查，另按对应模块运行实际回归。仅文档检查通过不能关闭功能任务。

```powershell
python scripts/check_docs.py
python -B -m unittest discover -s scripts -p "test_*.py"
```
