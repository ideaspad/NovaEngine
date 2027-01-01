# 功能覆盖与写入分工

**PLAY 星潮与星港双游戏重构**　[19 个工作包](012-game/tasks.md)对应[75 个子项](012-game/work.md)。[仓库地图](../docs/architecture/repository.md)与[双工程](012-game/contracts/dual-project.md)已交接。[原作基线](012-game/evidence/TASK-012-01.md)和[同一 Windows SDK](012-game/evidence/TASK-012-02.md)已复核，[试改与离线首件](012-game/evidence/TASK-012-04.md)仍在验收。11、14、16 见[独立子范围](012-game/work.md#targets)。目录迁移按[原任务边界](012-game/plan.md#legacy)衔接 LIB 与 REF。

**REF 重构范围**　[15 个工作包](011-refactor/tasks.md)对应[45 个子项](011-refactor/work.md)。REF 采用独立计数，保留 LIB 所有在途预约。按[领域契约](011-refactor/contracts/README.md)确认接口与串行交接。

**LIB 实施范围**　表末 LB 组对应 [SPEC-010](010-library/tasks.md)。按所属包号查[详设索引](010-library/tasks.md)。07、13 按[分端写入范围](010-library/work.md#分端写入范围)分开登记。候选范围不代替逐路径预约。M0–M5 与 SPEC-009 保留原分母，新阶段单独计数。

**核心研发写入范围 · 2026-12-24**　[核心研发派工台账](core-work.md) · [逐项验收](../docs/engineering/CORE_ACCEPTANCE.md)。CORE-01 至 CORE-50 关联下方原 C 组。源码定位供拆分任务，实际写权按协作规程逐文件登记。跨组共享文件由集成负责人串行交接。

**新增表现能力**　[01–16 技术对照](../docs/rfc/0016-presentation.md)由[P00–P25](presentation-work.md)分派。[V00–V17](../docs/engineering/PRESENTATION_ACCEPTANCE.md)关联原需求并增加反例，沿用现有领域与统计口径。

当前范围按 [ADR-0020](../docs/adr/0020-core-scope.md)、[ADR-0022](../docs/adr/0022-showcase-regression.md)、[ADR-0023](../docs/adr/0023-drop-remote-ci-repro.md) 与 [ADR-0024](../docs/adr/0024-four-platform-delivery.md)（取代 [ADR-0021](../docs/adr/0021-drop-native-windows.md)）执行。C01–C26 是[原核心实施包](009-industrial/tasks.md)的实际分工，17 保留空位。只在对应行列出的范围内写入。原有路径若已退役仅供追溯。C26 具体判据见 [Testing 与 CI](../docs/engineering/TESTING.md)。

**领域 07–10、22 的图形写集**　见[二维渲染分包 §2–4](rendering-plan.md)。实际领用与互斥登记见[派工台账](rendering-work.md)。G01 已明确跨包接口、举证责任、内置 Shader 额外写集和唯一写者。原生适配见 [RFC-0014](../docs/rfc/0014-native-graphics.md) 与 [ADR-0026](../docs/adr/0026-native-graphics.md)（Windows Native 正式后端为 Direct3D 12 / DX12，N02 写集为 `engine/rendering/rhi/backends/d3d12/` 与 `shells/windows_dx12/`；下方 M2 `VK` 与 M3 `WIN` 历史行仅作追溯，不改动既有 45/461 分母）。已完成的 C 组只作基线。

**P0 精简加固与端到端闭环分包（[RFC-0012](../docs/rfc/0012-p0-lean-playable-web-core.md)）**：`WP-00` 至 `WP-14`（15 个严格互斥写集工作包，含 `engine/rendering/core/**` 归属 `WP-07` 与 `WP-06 -> WP-11` 依赖）按两阶段五波次推进，不改动下方历史 M0–M5 与 SPEC-009 的 45 包 / 461 子项分母。

[看板使用与审查结论](../docs/engineering/WORK.md) · [工作包入口](../docs/TASKS.md)

每个功能组沿用一个工作包及其 FR、TEST、角色和直接依赖。章节号以对应模块文档为准。子项数量供漏项检查，新增功能同步更新本表与执行清单。候选范围不代表实际认领。设备与工具条件在子项中登记。

| 功能组 | 阶段 | 所属工作包 | 功能 | 技术方案与章节 | 候选写入范围 | 子项数 |
| --- | --- | --- | --- | --- | --- | --- |
| BASE | M0 | TASK-001-00 | 空壳基线 | [platform](../docs/platform.md) §1,5 | probes/common/ | 3 |
| DAS | M0 | TASK-001-01 | 脚本探针 | [scripting](../docs/scripting.md) §5 | probes/script/ | 5 |
| RML | M0 | TASK-001-02 | 界面探针 | [ui](../docs/ui.md) §1,2 | probes/ui/ | 5 |
| WX | M0 | TASK-001-03 | 微信能力 | [platform](../docs/platform.md) §2,4 | probes/wx/ | 5 |
| SH | M0 | TASK-001-04 | Shader探针 | [rhi](../docs/rhi.md) §5 | probes/shader/ | 5 |
| JOIN | M0 | TASK-001-05 | 同壳装配 | [roadmap](../docs/roadmap.md) §2.1 | probes/combined/ | 4 |
| SWAP | M0 | TASK-001-06 | 同壳换题 | [roadmap](../docs/roadmap.md) §2.1 | probes/new-game/ | 4 |
| COST | M0 | TASK-001-07 | 成本取样 | [roadmap](../docs/roadmap.md) §2.2,4.1.1 | probes/cost/ | 3 |
| REST | M0 | TASK-001-08 | 独立恢复器 | [scripting](../docs/scripting.md) §5 | probes/restore/ | 3 |
| BRIDGE | M0 | TASK-001-09 | 迁移样例 | [third-party](../docs/third-party.md) §1,2,3,4 | probes/foundation/ | 3 |
| BUILD | M1 | TASK-002-01 | 构建与裁剪 | [kernel](../docs/kernel.md) §1,4 | CMakeLists.txt | 3 |
| MIG | M1 | TASK-002-01 | Godot迁移 | [foundation](../docs/foundation.md) §1,2,3,4 | engine/foundation/upstream/ | 4 |
| MEM | M1 | TASK-002-01 | 分配器 | [memory](../docs/memory.md) §1,2 | engine/foundation/memory/ | 7 |
| STAT | M1 | TASK-002-01 | 内存计量 | [memory](../docs/memory.md) §3 | engine/foundation/accounting/ | 3 |
| ARR | M1 | TASK-002-01 | 连续存储 | [foundation](../docs/foundation.md) §2,4 | engine/foundation/sequence/ | 7 |
| HASH | M1 | TASK-002-01 | 哈希容器 | [foundation](../docs/foundation.md) §2 | engine/foundation/hash/ | 4 |
| TEXT | M1 | TASK-002-01 | 字符串 | [foundation](../docs/foundation.md) §2 | engine/foundation/text/ | 4 |
| MATH | M1 | TASK-002-01 | 二维数学 | [kernel](../docs/kernel.md) §2 | engine/foundation/math/ | 4 |
| PAL | M1 | TASK-002-01 | 平台注入 | [platform](../docs/platform.md) §1,3 | engine/platform/core/ | 5 |
| JOB | M1 | TASK-002-01 | 任务调度 | [job-system](../docs/job-system.md) §1,2,3 / [kernel](../docs/kernel.md) §5 | engine/kernel/jobs/ | 9 |
| KERN | M1 | TASK-002-01 | 微内核 | [kernel](../docs/kernel.md) §3,4 | engine/kernel/core/ | 7 |
| HEAD | M1 | TASK-002-01 | 无头运行 | [kernel](../docs/kernel.md) §4 | shells/headless/ | 3 |
| WORLD | M1 | TASK-002-02 | 世界与实体 | [scene](../docs/scene.md) §1,2,3 | engine/scene/world/ | 5 |
| POOL | M1 | TASK-002-02 | 组件存储 | [scene](../docs/scene.md) §3 | engine/scene/components/ | 5 |
| TREE | M1 | TASK-002-02 | 二维层级 | [scene](../docs/scene.md) §3 | engine/scene/hierarchy/ | 4 |
| TICK | M1 | TASK-002-02 | 固定步与事件 | [scene](../docs/scene.md) §4 | engine/scene/tick/ | 6 |
| SNAP | M1 | TASK-002-02 | 序列化与回放 | [scene](../docs/scene.md) §4,5 | engine/scene/snapshot/ | 4 |
| REF | M1 | TASK-002-03 | 反射注册 | [scripting](../docs/scripting.md) §2 | engine/reflection/registry/ | 5 |
| VAL | M1 | TASK-002-03 | 反射值 | [scripting](../docs/scripting.md) §2 | engine/reflection/value/ | 3 |
| CALL | M1 | TASK-002-03 | 调用通道 | [scripting](../docs/scripting.md) §1,2 | engine/reflection/call/ | 3 |
| GEN | M1 | TASK-002-03 | 绑定生成 | [scripting](../docs/scripting.md) §2 | tools/binding_generator/ | 3 |
| ABI | M1 | TASK-002-03 | 纯C扩展 | [scripting](../docs/scripting.md) §4 | engine/extension/ | 4 |
| VM | M1 | TASK-002-03 | 脚本抽象 | [scripting](../docs/scripting.md) §3,6 | engine/scripting/ | 5 |
| DVM | M1 | TASK-002-03 | daScript接入 | [scripting](../docs/scripting.md) §5,6 | engine/modules/dascript/ | 5 |
| FUZZ | M1 | TASK-002-05 | 无头回归 | [roadmap](../docs/roadmap.md) §4.4 | tests/runtime/ | 4 |
| DEV | M2 | TASK-003-01 | 设备抽象 | [rhi](../docs/rhi.md) §1,2 | engine/rendering/rhi/device/ | 6 |
| GPU | M2 | TASK-003-01 | GPU资源 | [rhi](../docs/rhi.md) §3,7,8 | engine/rendering/rhi/resources/ | 8 |
| SL | M2 | TASK-003-01 | 离线编译 | [rhi](../docs/rhi.md) §5 | tools/shader_compiler/ | 5 |
| BIND | M2 | TASK-003-01 | 资源绑定 | [rhi](../docs/rhi.md) §4,5 | engine/rendering/rhi/binding/ | 5 |
| CMD | M2 | TASK-003-01 | 命令流 | [rhi](../docs/rhi.md) §6 | engine/rendering/rhi/commands/ | 5 |
| SYNC | M2 | TASK-003-01 | 同步跟踪 | [rhi](../docs/rhi.md) §6 | engine/rendering/rhi/sync/ | 5 |
| PASS | M2 | TASK-003-01 | 渲染调度 | [renderer-2d](../docs/renderer-2d.md) §1,5 | engine/rendering/core/ | 5 |
| NULL | M2 | TASK-003-01 | 空图形后端 | [rhi](../docs/rhi.md) §9 | engine/rendering/rhi/backends/null/ | 3 |
| VK | M2 | TASK-003-01 | Vulkan后端 | [rhi](../docs/rhi.md) §7 | engine/rendering/rhi/backends/vulkan/ | 12 |
| GL | M2 | TASK-003-01 | WebGL2后端 | [rhi](../docs/rhi.md) §4 | engine/rendering/rhi/backends/webgl2/ | 11 |
| CONF | M2 | TASK-003-02 | 后端一致性 | [rhi](../docs/rhi.md) §9 | tests/rhi/ | 5 |
| CAM | M2 | TASK-003-03 | 二维相机 | [camera](../docs/camera.md) §1,2,3,4 | engine/camera/2d/ | 5 |
| DRAW | M2 | TASK-003-03 | 二维提取 | [renderer-2d](../docs/renderer-2d.md) §1,2 | engine/rendering/renderer_2d/extract/ | 6 |
| CAN | M2 | TASK-003-03 | 画布合成 | [renderer-2d](../docs/renderer-2d.md) §3 | engine/rendering/renderer_2d/canvas/ | 4 |
| BATCH | M2 | TASK-003-03 | 画序与合批 | [renderer-2d](../docs/renderer-2d.md) §4 | engine/rendering/renderer_2d/batch/ | 9 |
| INPUT | M3 | TASK-004-01 | 输入采集 | [input](../docs/input.md) §1,2,3 | engine/input/core/ | 5 |
| ROUTE | M3 | TASK-004-01 | 输入路由 | [input](../docs/input.md) §4,5 | engine/input/routing/ | 4 |
| WIN | M3 | TASK-004-01 | 桌面壳 | [platform](../docs/platform.md) §2,3 | shells/windows_vulkan/ | 3 |
| WEB | M3 | TASK-004-01 | 浏览器壳 | [platform](../docs/platform.md) §2,4 | shells/web/ | 3 |
| MINI | M3 | TASK-004-01 | 小游戏壳 | [platform](../docs/platform.md) §4 | shells/minigame_wx/ | 3 |
| PLAY | M3 | TASK-004-01 | 项目玩法与回放 | [scene](../docs/scene.md) §4 | specs/004-m3/plan.md | 6 |
| UI | M3 | TASK-004-02 | 文档与上下文 | [ui](../docs/ui.md) §1,2 | engine/ui/context/ | 3 |
| GEOM | M3 | TASK-004-02 | 界面渲染桥 | [ui](../docs/ui.md) §2 | engine/ui/render/ | 3 |
| FONT | M3 | TASK-004-02 | 字形桥 | [ui](../docs/ui.md) §2,4 | engine/ui/font/ | 6 |
| MODEL | M3 | TASK-004-02 | 数据与事件桥 | [ui](../docs/ui.md) §2,3 | engine/ui/binding/ | 4 |
| HUD | M3 | TASK-004-02 | 中文界面回归 | [ui](../docs/ui.md) §3 | tests/ui/ | 3 |
| ASSET | M3 | TASK-004-03 | 运行时资产 | [asset](../docs/asset.md) §2 | engine/asset/runtime/ | 5 |
| HYD | M3 | TASK-004-03 | 异步水合 | [asset](../docs/asset.md) §2,3 | engine/asset/hydration/ | 4 |
| BUNDLE | M3 | TASK-004-03 | 本地内容包 | [asset](../docs/asset.md) §4 | engine/asset/bundle/ | 3 |
| CROSS | M3 | TASK-004-04 | 三端换包 | [roadmap](../docs/roadmap.md) §3.3 | tests/bundle/ | 5 |
| DEVICE | M3 | TASK-004-05 | 设备基线 | [roadmap](../docs/roadmap.md) §1.3,4.1 | tests/device/ | 5 |
| PROBE | M4 | TASK-005-02 | 本地探针 | [ai-probe](../docs/ai-probe.md) §1,2,3 | tests/blind/evidence.md | 8 |
| BLIND | M4 | TASK-005-02 | 独立盲测 | [ai-probe](../docs/ai-probe.md) §4 | tests/blind/ | 3 |
| RELOAD | M4 | TASK-005-03 | 事务热更 | [scripting](../docs/scripting.md) §6 | engine/scripting/reload/ | 3 |
| HOT | M4 | TASK-005-03 | 热更回归 | [roadmap](../docs/roadmap.md) §3.3 | tests/reload/ | 2 |
| LANG | M4 | TASK-005-04 | 语言资产 | [localization](../docs/localization.md) §1,2,3,4 | engine/localization/data/ | 3 |
| LOC | M4 | TASK-005-04 | 语言切换 | [localization](../docs/localization.md) §5,6,7,8 | engine/localization/runtime/ | 4 |
| ANIM | M4 | TASK-005-05 | 动画采样 | [animation](../docs/animation.md) §1,2,3,4 | engine/animation/ | 4 |
| MARK | M4 | TASK-005-05 | 动画事件 | [animation](../docs/animation.md) §5 | tests/animation/ | 3 |
| COOK | M4 | TASK-005-07 | 资产导入 | [asset](../docs/asset.md) §1,3 | tools/asset_baker/,engine/asset/cook/ | 6 |
| FX | M4 | TASK-005-08 | 二维特效 | [vfx](../docs/vfx.md) §1,2,3,4 | engine/vfx/2d/ | 5 |
| DIAG | M4 | TASK-005-09 | 性能诊断 | [diagnostics](../docs/diagnostics.md) §1,2,3,4,5 | engine/diagnostics/ | 6 |
| PKG | M4 | TASK-005-10 | 项目构建 | [packaging](../docs/packaging.md) §1,2,3 | specs/005-m4/work.md | 5 |
| EXPORT | M4 | TASK-005-10 | 平台导出 | [platform](../docs/platform.md) §2,4 / [packaging](../docs/packaging.md) §4,5 | templates/macos/,templates/ios/,templates/ohos/ | 10 |
| REL | M4 | TASK-005-10 | 发布边界 | [packaging](../docs/packaging.md) §6,7,8 | templates/android/,templates/headless/ | 4 |
| QA | M4 | TASK-005-11 | 端到端工具 | [ai-probe](../docs/ai-probe.md) §4 | tools/qa_cli/ | 3 |
| BENCH | M4 | TASK-006-01 | 性能对照 | [roadmap](../docs/roadmap.md) §4.2,4.3 | specs/006-m5/plan.md | 4 |
| FINAL | M4 | TASK-006-02 | 二维真机复核 | [roadmap](../docs/roadmap.md) §4.1 | tests/final-device/ | 3 |
| CHECK | M5 | TASK-006-03 | 跨模块专项复验 | [renderer-2d](../docs/renderer-2d.md) §4 / [asset](../docs/asset.md) §2,4 / [memory](../docs/memory.md) §3 / [job-system](../docs/job-system.md) §3 | tests/final-review/checks/ | 4 |
| REG | M5 | TASK-006-03 | 独立回归 | [roadmap](../docs/roadmap.md) §3.1,3.2,4.4 | tests/final-review/ | 2 |
| AUD | M5 | TASK-006-04 | 终审 | [roadmap](../docs/roadmap.md) §3.2 | reports/m5/ | 1 |
| GAME | M5 | TASK-006-03 | 同制品独立游玩 | [roadmap](../docs/roadmap.md) §3.1,4.1 | specs/006-m5/work.md | 2 |
| FIX | IA | TASK-009-01 | 正确性与故障恢复 | [runtime-2d](../docs/runtime-2d.md) §2,3 / [kernel](../docs/kernel.md) §3 / [scene](../docs/scene.md) §5 / [input](../docs/input.md) §6 / [platform](../docs/platform.md) §2 | engine/runtime_2d/,engine/kernel/,engine/platform/,engine/scene/,engine/input/,tests/runtime/ | 6 |
| WIRE | IB | TASK-009-02 | 正式运行时集成 | [runtime-2d](../docs/runtime-2d.md) §1,2,3,4,5 / [job-system](../docs/job-system.md) §4 / [renderer-2d](../docs/renderer-2d.md) §6 / [rhi](../docs/rhi.md) §10 / [camera](../docs/camera.md) §5 / [scripting](../docs/scripting.md) §7 | engine/runtime_2d/,engine/rendering/,engine/reflection/,engine/camera/,engine/kernel/jobs/,templates/windows/,templates/web/,tools/binding_generator/ | 7 |
| DATA | IC | TASK-009-03 | 项目内容生产 | [asset](../docs/asset.md) §5 / [localization](../docs/localization.md) §8 / [ui](../docs/ui.md) §5 / [animation](../docs/animation.md) §5 / [vfx](../docs/vfx.md) §5 | engine/asset/,tools/asset_baker/,engine/localization/,engine/ui/,engine/animation/,engine/vfx/,engine/runtime_2d/,tools/project_builder/,tests/e2e_asset_bake/ | 6 |
| BUD | ID | TASK-009-04 | 性能与资源预算 | [roadmap](../docs/roadmap.md) §4.1,4.2 / [memory](../docs/memory.md) §4 / [renderer-2d](../docs/renderer-2d.md) §6 | tests/wasm_budget_2d/,tests/memory_domains/,tests/check03_bundle_peak/,tests/industrial_budget/,engine/runtime_2d/,ci/perf_baseline.json | 4 |
| SUST | IE | TASK-009-05 | 长稳与同代契约 | [foundation](../docs/foundation.md) §5 / [diagnostics](../docs/diagnostics.md) §6 / [scripting](../docs/scripting.md) §7 / [memory](../docs/memory.md) §4 | engine/foundation/,engine/diagnostics/,engine/extension/,engine/scripting/,tests/abi_compat/,tests/asan_native/,tests/soak_2d_lifecycle/,tests/reload_dascript/ | 4 |
| PILOT | IG | TASK-009-07 | 独立项目与发布验证 | [runtime-2d](../docs/runtime-2d.md) §4,5 / [ai-probe](../docs/ai-probe.md) §5 / [roadmap](../docs/roadmap.md) §4.4 | tests/industrial_pilot/,tests/blind/,tests/probe08_gpu/,reports/industrial/ | 4 |
| C01 | IB | TASK-009-08 | 基础容器 | [foundation](../docs/foundation.md) §2,3,4,5 | engine/foundation/sequence/,engine/foundation/hash/,engine/foundation/text/,engine/foundation/math/,engine/foundation/tests/,tests/harden_containers/,tests/sust01_container_san/ | 1 |
| C02 | IB | TASK-009-08 | 分配域 | [memory](../docs/memory.md) §1,2,3,4 | engine/foundation/accounting/,engine/foundation/memory/,tests/memory_domains/ | 1 |
| C03 | IB | TASK-009-08 | 调度与归并 | [job-system](../docs/job-system.md) §1,2,3 | engine/kernel/jobs/,tests/job_stress/ | 1 |
| C04 | IB | TASK-009-08 | 固定步内核 | [kernel](../docs/kernel.md) §3,4 | engine/kernel/core/,tests/harden_kernel/ | 1 |
| C05 | IB | TASK-009-08 | 宿主服务 | [platform](../docs/platform.md) §2,3 | engine/platform/,tests/harden_pal/ | 1 |
| C06 | IB | TASK-009-08 | 实体与结构提交 | [scene](../docs/scene.md) §3,4 | engine/scene/,tests/scene_stress/ | 1 |
| C07 | IB | TASK-009-08 | 设备与编码 | [rhi](../docs/rhi.md) §3,4,6,7,10 | engine/rendering/rhi/,tests/harden_rhi_null/,tests/rhi/ | 1 |
| C08 | IB | TASK-009-08 | 变体与预热 | [rhi](../docs/rhi.md) §5,10 / [packaging](../docs/packaging.md) §5 | engine/rendering/shader/,tools/shader_compiler/,tests/shader_runtime/,tests/wire05_shader_prewarm/ | 1 |
| C09 | IB | TASK-009-08 | 通道编译 | [renderer-2d](../docs/renderer-2d.md) §4,6 / [rhi](../docs/rhi.md) §6 | engine/rendering/core/,tests/wire03_rendergraph_2d/ | 1 |
| C10 | IB | TASK-009-08 | 保序编批 | [renderer-2d](../docs/renderer-2d.md) §2,3,4,6 | engine/rendering/renderer_2d/,tests/check01_batcher_gpu/,tests/render2d_gpu/ | 1 |
| C11 | IB | TASK-009-08 | 视口与相机 | [camera](../docs/camera.md) §1,2,5 | engine/camera/,tests/harden_camera2d/ | 1 |
| C12 | IB | TASK-009-08 | 资产与上传 | [asset](../docs/asset.md) §1,2,4,5 | engine/asset/,tools/asset_baker/,tests/data01_cook_runtime/,tests/asset_stress/ | 1 |
| C13 | IB | TASK-009-08 | 语言快照 | [localization](../docs/localization.md) §4,5,6 | engine/localization/,tests/loc_bidi/ | 1 |
| C14 | IB | TASK-009-08 | 事件与动作 | [input](../docs/input.md) §1,3,4,6 | engine/input/,tests/harden_input/,engine/runtime_2d/input_system_2d.cpp,engine/runtime_2d/input_system_2d.hpp | 1 |
| C15 | IB | TASK-009-08 | 界面桥接 | [ui](../docs/ui.md) §2,4,5 | engine/ui/rmlui_bridge.cpp,engine/ui/ui_system.hpp,engine/ui/ui_dom.hpp,engine/ui/glyph_atlas.cpp,engine/ui/glyph_atlas.hpp,engine/ui/web_canvas_glyph.cpp,tests/ui/,tests/data03_ui_autobind/ | 1 |
| C16 | IB | TASK-009-08 | 窗口交互 | [ui](../docs/ui.md) §3,5 | engine/ui/window_stack/,engine/ui/internal/,tests/ui_window_stack/ | 1 |
| C18 | IB | TASK-009-08 | 特效池 | [vfx](../docs/vfx.md) §2,3,4,5 | engine/vfx/,engine/runtime_2d/vfx_canvas_output.cpp,engine/runtime_2d/vfx_canvas_output.hpp,tests/vfx2d/,tests/vfx_stress/ | 1 |
| C19 | IB | TASK-009-08 | 元数据 | [scripting](../docs/scripting.md) §2,7 | engine/reflection/,engine/bridges/scene_reflection.hpp,tools/binding_generator/,tests/wire07_generated_bindings/ | 1 |
| C20 | IB | TASK-009-08 | 脚本上下文 | [scripting](../docs/scripting.md) §3,5,6,7 | engine/scripting/,engine/modules/dascript/,engine/runtime_2d/script_bridge_das.cpp,engine/runtime_2d/script_host_2d.hpp,tests/reload_dascript/,tests/dascript_aot/ | 1 |
| C21 | IB | TASK-009-08 | 扩展宿主 | [scripting](../docs/scripting.md) §4,7 | engine/extension/,tests/abi_compat/,tests/sust03_compat_migration/ | 1 |
| C22 | IB | TASK-009-08 | 运行时集成 | [runtime-2d](../docs/runtime-2d.md) §1,2,3,5 | engine/runtime_2d/runtime_app.cpp,engine/runtime_2d/runtime_app.hpp,engine/runtime_2d/runtime2d_types.hpp,engine/runtime_2d/renderer_2d.cpp,engine/runtime_2d/renderer_2d.hpp,engine/runtime_2d/png_decoder_2d.cpp,engine/runtime_2d/png_decoder_2d.hpp,engine/runtime_2d/tests/,engine/runtime_2d/ui/,engine/runtime_2d/CMakeLists.txt,engine/runtime_2d/verify.py,tests/web_host/ | 5 |
| C23 | IB | TASK-009-08 | 结构化诊断 | [diagnostics](../docs/diagnostics.md) §3,4,6 | engine/diagnostics/,tests/diagnostics/,tests/sust04_crash_diag/ | 1 |
| C24 | IB | TASK-009-09 | 开发观察 | [ai-probe](../docs/ai-probe.md) §2,5 | engine/ai_probe/,tests/harden_ai_probe/,tests/probe08_gpu/ | 1 |
| C25 | IB | TASK-009-10 | 离线导出 | [packaging](../docs/packaging.md) §3,5,6,8 | engine/packaging/,tools/project_builder/,tests/export/,scripts/test_publish_recovery.py,templates/web/runtime2d_nano_aot_module.das,templates/web/runtime2d_nano_aot_host.cpp.tmpl,templates/web/runtime2d_nano_aot_host.hpp.tmpl,templates/web/runtime2d_host.js.tmpl,templates/web/runtime2d_main.cpp.tmpl,templates/web/runtime2d_CMakeLists.txt.tmpl | 1 |
| C26 | IB | TASK-009-11 | 工程门禁 | [packaging](../docs/packaging.md) §8 / [roadmap](../docs/roadmap.md) §4.1 | ci/,tests/final-review/ | 2 |
| LBBASE | LIB | TASK-010-01 | 原生库边界 | [architecture](../docs/architecture.md) §3,4.1,5.1 | engine/library/public/,engine/library/src/,tests/library/embed/,cmake/library/ | 2 |
| LBFRAME | LIB | TASK-010-02 | 帧和生命周期 | [architecture](../docs/architecture.md) §3,4.1,5.1 | engine/kernel/,engine/library/,engine/input/,tests/library/frame/ | 3 |
| LBMOD | LIB | TASK-010-03 | 模块装配 | [architecture](../docs/architecture.md) §3,4.1,5.1 | engine/extension/,engine/bridges/registration/,tools/project_builder/nova_builder/modules/,tests/library/modules/ | 2 |
| LBTYPE | LIB | TASK-010-04 | 公开声明与 SDK | [architecture](../docs/architecture.md) §3,4.1,5.1 | engine/reflection/,tools/binding_generator/,tests/library/metadata/ | 2 |
| LBWORLD | LIB | TASK-010-05 | 世界与直接提交 | [architecture](../docs/architecture.md) §3,4.1,5.1 | engine/scene/,engine/bridges/scene/,tests/library/world/ | 3 |
| LBLANG | LIB | TASK-010-06 | 原生接口与 C# | [architecture](../docs/architecture.md) §3,4.1,5.1 | engine/scripting/,engine/modules/coreclr/,sdk/csharp/,tests/library/language/ | 3 |
| LBPORT | LIB | TASK-010-07 | 各端托管执行 | [architecture](../docs/architecture.md) §3,4.1,5.1 | tests/library/managed/,probes/library_managed/ | 5 |
| LBASSET | LIB | TASK-010-08 | 开放资源工程 | [architecture](../docs/architecture.md) §3,4.1,5.1 | tools/asset_baker/,tools/project_builder/nova_builder/assets/,tests/library/assets/ | 2 |
| LBCOOK | LIB | TASK-010-09 | 构建与制品 | [architecture](../docs/architecture.md) §3,4.1,5.1 | tools/project_builder/,tools/asset_baker/,templates/library/,tests/library/build/,tests/library/.gitignore | 3 |
| LBRES | LIB | TASK-010-10 | 资源加载与同代切换 | [architecture](../docs/architecture.md) §3,4.1,5.1 | engine/library/public/nova/frame.hpp,engine/library/src/runtime.cpp,engine/scene/library/,engine/asset/,engine/bridges/resources/,engine/rendering/,tests/library/resources/ | 3 |
| LBDEV | LIB | TASK-010-11 | 工程查询与真实会话 | [architecture](../docs/architecture.md) §3,4.1,5.1 | tools/qa_cli/,engine/ai_probe/,engine/diagnostics/,engine/bridges/dev_session/,shells/headless/,tests/library/session/ | 2 |
| LBTRACE | LIB | TASK-010-12 | 截帧与来源 | [architecture](../docs/architecture.md) §3,4.1,5.1 | engine/bridges/trace/,engine/bridges/dev_session/,engine/ai_probe/,engine/rendering/,engine/scene/library/,engine/asset/library/,engine/bridges/resources/,cmake/library/NovaRuntimeConfig.cmake.in,engine/extension/package/NovaModulesConfig.cmake.in,engine/reflection/package/NovaMetadataConfig.cmake.in,tools/qa_cli/,tools/project_builder/nova_builder/dev_watch.py,tests/library/trace/,tests/library/resources/run_isolated.py,tests/library/resources/graphics/build_web.py,tests/final-review/verify.py,tests/final-review/test_final_review.py | 2 |
| LBSHIP | LIB | TASK-010-13 | 四端交付复核 | [architecture](../docs/architecture.md) §3,4.1,5.1 | shells/windows_dx12/,shells/android/,shells/ios/,shells/web/,templates/library/,engine/modules/managed/,engine/modules/coreclr/,engine/scripting/,sdk/csharp/,tools/project_builder/,tests/library/platform/,ci/library/,tests/final-review/verify.py,tests/final-review/test_final_review.py | 5 |
| LBAUDIT | LIB | TASK-010-14 | 隔离和旧路径退出 | [architecture](../docs/architecture.md) §3,4.1,5.1 | CMakeLists.txt,cmake/,engine/kernel/,engine/modules/dascript/,engine/runtime_2d/,engine/scripting/,engine/extension/,tools/binding_generator/,tools/project_builder/,templates/library/,templates/web/,templates/native/,shells/,ci/,tests/library/audit/,tests/final-review/,tests/runtime/,tests/dascript_aot/,tests/reload_dascript/,tests/web_host/,tests/export/,scripts/library/,scripts/test_ctest_discovery.py | 2 |
| RFBASE | REF | TASK-011-01 | 普通工程对照 | [architecture](../docs/architecture.md) §3,4.1,5.1 | tests/refactor/baseline/,tests/refactor/fixtures/ | 2 |
| RFTYPE | REF | TASK-011-02 | 声明与可写字段 | [architecture](../docs/architecture.md) §3,4.1,5.1 | engine/reflection/,tools/binding_generator/,tests/refactor/types/ | 3 |
| RFDATA | REF | TASK-011-03 | 结构化源资产 | [architecture](../docs/architecture.md) §3,4.1,5.1 | tools/asset_baker/,tests/refactor/data/ | 3 |
| RFLOAD | REF | TASK-011-04 | 文件预览与包加载 | [architecture](../docs/architecture.md) §3,4.1,5.1 | engine/asset/,engine/bridges/resources/,tools/asset_baker/,tests/refactor/load/ | 3 |
| RFCORE | REF | TASK-011-05 | 直接绘制与原生世界解耦 | [architecture](../docs/architecture.md) §3,4.1,5.1 | engine/library/,engine/bridges/scene/,engine/scene/library/,tests/refactor/native/,engine/rendering/library/src/graphics.cpp | 3 |
| RFSDK | REF | TASK-011-06 | 可选 C# 组件框架 | [architecture](../docs/architecture.md) §3,4.1,5.1 | sdk/scene/,tests/refactor/scene/ | 3 |
| RFSCENE | REF | TASK-011-07 | 场景、模板与异步归属 | [architecture](../docs/architecture.md) §3,4.1,5.1 | sdk/scene/,tests/refactor/instances/ | 3 |
| RFUI | REF | TASK-011-08 | 控件、布局与动作 | [architecture](../docs/architecture.md) §3,4.1,5.1 | engine/ui/,sdk/presentation/ui/,tests/refactor/ui/ | 3 |
| RFFX | REF | TASK-011-09 | 特效计划和界面合成 | [architecture](../docs/architecture.md) §3,4.1,5.1 | engine/vfx/,engine/rendering/,sdk/presentation/vfx/,tests/refactor/effects/ | 3 |
| RFOBS | REF | TASK-011-10 | 普通工程可观测性 | [architecture](../docs/architecture.md) §3,4.1,5.1 | engine/bridges/dev_session/,engine/bridges/trace/,tools/qa_cli/,tests/refactor/session/ | 3 |
| RFEDIT | REF | TASK-011-11 | 可验证的局部改写 | [architecture](../docs/architecture.md) §3,4.1,5.1 | tools/qa_cli/,tools/asset_baker/,tests/refactor/edits/ | 3 |
| RFBOOT | REF | TASK-011-12 | 冷启动选择与恢复 | [architecture](../docs/architecture.md) §3,4.1,5.1 | probes/refactor/startup/,tests/refactor/startup/ | 2 |
| RFPORT | REF | TASK-011-13 | 各端业务装载验证 | [architecture](../docs/architecture.md) §3,4.1,5.1 | probes/refactor/targets/,tests/refactor/targets/,probes/refactor/startup/Host/VerifiedPackage.cs | 5 |
| RFFLOW | REF | TASK-011-14 | 双卡端到端与盲测 | [architecture](../docs/architecture.md) §3,4.1,5.1 | tests/refactor/consumer/,tests/refactor/acceptance/,engine/library/direct_preview/ | 3 |
| RFCUT | REF | TASK-011-15 | 默认模板迁移与发行复核 | [architecture](../docs/architecture.md) §3,4.1,5.1 | templates/library/,sdk/csharp/,engine/modules/managed/,engine/modules/coreclr/,engine/scripting/,tools/project_builder/,shells/,cmake/library/,ci/library/,samples/library/,tests/refactor/release/ | 3 |
| PLCASE | PLAY | TASK-012-01 | 星潮与星港独立基准 | [architecture](../docs/architecture.md) §3.1,4.1,5.1,5.2 | tests/play/acceptance/ | 3 |
| PLKIT | PLAY | TASK-012-02 | 可搬迁的公开安装候选 | [architecture](../docs/architecture.md) §3.1,4.1,5.1,5.2 | sdk/packaging/,tools/cli/install/,tests/play/kit/ | 3 |
| PLTYPE | PLAY | TASK-012-03 | 项目声明随代码构建 | [architecture](../docs/architecture.md) §3.1,4.1,5.1,5.2 | tools/binding_generator/,engine/asset/preview/Nova.Assets.props,sdk/packaging/authoring/,games/authoring/,tests/play/types/ | 3 |
| PLFIRST | PLAY | TASK-012-04 | 双游戏首件与离线运行 | [architecture](../docs/architecture.md) §3.1,4.1,5.1,5.2 | tools/cli/export/,tests/play/first/ | 3 |
| PLEDIT | PLAY | TASK-012-05 | 飞船实例与中文按钮编辑 | [architecture](../docs/architecture.md) §3.1,4.1,5.1,5.2 | tools/asset_baker/,engine/asset/preview/,engine/bridges/resources/,games/authoring/,sdk/packaging/authoring/,tests/play/edit/ | 4 |
| PLLOOP | PLAY | TASK-012-06 | 场景提交与直接绘制 | [architecture](../docs/architecture.md) §3.1,4.1,5.1,5.2 | sdk/scene/,engine/library/direct/,engine/bridges/scene/,engine/asset/preview/SourceStore.cs,sdk/packaging/authoring/SceneClient/ProjectScene.cs,sdk/packaging/runtime/,tests/play/loop/ | 4 |
| PLVIEW | PLAY | TASK-012-07 | 中文命中、星光和持续尾焰 | [architecture](../docs/architecture.md) §3.1,4.1,5.1,5.2 | engine/ui/library/,engine/vfx/library/,engine/rendering/glyphs/,sdk/presentation/,tests/refactor/effects/compose/native.py,tests/refactor/consumer/game/Showcase.cs,tests/play/view/ | 4 |
| PLRACE | PLAY | TASK-012-08 | 星潮八波与星港起降 | [architecture](../docs/architecture.md) §3.1,4.1,5.1,5.2 | games/Starfall/,games/Starport/,hosts/windows/application/,sdk/packaging/application/,engine/library/direct_preview/,tests/refactor/consumer/native.py,tests/play/acceptance/origins/,tests/play/flow/ | 3 |
| PLTRACE | PLAY | TASK-012-09 | 人和 Agent 共用开发会话 | [architecture](../docs/architecture.md) §3.1,4.1,5.1,5.2 | engine/bridges/dev_session/,engine/bridges/trace/,tools/qa_cli/,tests/play/session/ | 3 |
| PLSTATE | PLAY | TASK-012-10 | 徽章到账与再次起飞 | [architecture](../docs/architecture.md) §3.1,4.1,5.1,5.2 | tests/play/settlement/ | 3 |
| PLRISK | PLAY | TASK-012-11 | 固定宿主先行排险 | [architecture](../docs/architecture.md) §3.1,4.1,5.1,5.2 | tests/play/risks/ | 5 |
| PLROUND | PLAY | TASK-012-12 | 双游戏桌面交付与恢复 | [architecture](../docs/architecture.md) §3.1,4.1,5.1,5.2 | tests/play/desktop/,tools/cli/verify/ | 3 |
| PLHAND | PLAY | TASK-012-13 | 双案公开接手与误报复核 | [architecture](../docs/architecture.md) §3.1,4.1,5.1,5.2 | tests/play/handoff/ | 3 |
| PLPORT | PLAY | TASK-012-14 | 星潮与星港逐端复验 | [architecture](../docs/architecture.md) §3.1,4.1,5.1,5.2 | tests/play/targets/ | 7 |
| PLSHIP | PLAY | TASK-012-15 | 迁移与同批交接复核 | [architecture](../docs/architecture.md) §3.1,4.1,5.1,5.2 | tests/play/delivery/ | 3 |
| PLVALUE | PLAY | TASK-012-16 | 独立原创、盲测与投入复核 | [architecture](../docs/architecture.md) §3.1,4.1,5.1,5.2 | tests/play/pilot/ | 4 |
| PLTREE | PLAY | TASK-012-17 | 仓库地图、导航和依赖检查 | [architecture](../docs/architecture.md) §3.1,4.1,5.1,5.2 | AGENTS.md,README.md,docs/architecture.md,docs/architecture/repository.md,docs/architecture/host-layout.md,docs/INDEX.md,docs/TASKS.md,engine/README.md,sdk/README.md,tools/README.md,tests/README.md,samples/README.md,scripts/check_docs.py,scripts/test_repository_links.py,scripts/test_repository_layout.py,scripts/board.py,scripts/board.html,scripts/test_game_board.py | 4 |
| PLPAIR | PLAY | TASK-012-18 | 双游戏工程与正式构建入口 | [architecture](../docs/architecture.md) §3.1,4.1,5.1,5.2 | games/,tools/project_builder/nova_game.py,tools/project_builder/nova_builder/managed_game.py,tools/project_builder/nova_builder/game_content.py,tools/project_builder/build_desktop_sdk.py,tools/project_builder/windows_sdk.cmake,samples/library/cook_starfall.py,samples/library/cook_starport.py,samples/library/cook_themes.py,tests/library/gameplay/,tests/library/starfall/,tests/library/starport/,tests/library/platform/build_desktop_sdk.py,tests/library/platform/windows_sdk.cmake,tests/library/platform/test_desktop_sdk.py,tests/library/platform/test_verify_game.py,ci/library/verify_game.py,docs/engineering/LIB_GAMEPLAY.md | 6 |
| PLLAYOUT | PLAY | TASK-012-19 | 框架、宿主与整仓分批迁移 | [architecture](../docs/architecture.md) §3.1,4.1,5.1,5.2 | framework/,hosts/,engine/,sdk/,shells/,templates/,tools/,samples/,tests/,ci/,cmake/,CMakeLists.txt | 7 |
