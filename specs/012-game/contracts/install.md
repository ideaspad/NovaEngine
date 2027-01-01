# 一份 SDK，两个独立工程

[执行计划](../plan.md) · [双工程约定](dual-project.md) · [首件操作卡](first-run.md) · [契约目录](README.md)

**首件验收目标**　未参与引擎实现的人把[《星潮》](../../../games/Starfall/README.md)和[《星港》](../../../games/Starport/README.md)分别复制到仓外，只凭同一份候选 SDK、随包说明和列明版本的外部工具，调试并导出两个能离线运行的 Windows 程序。先复核既有 C# 玩法和 PNG，再单独验项目声明与资产编辑。PLTYPE 可并行推进，PLFIRST 无需等待机库放置或新的 UI 字段。仓外从零创作另按[外部试点](pilot.md)验收。

**S1 接口**　引擎团队按[打包步骤](../../../docs/engineering/PLAY_SDK.md)生成 `NovaSDK/`。游戏团队按[随包手册](../../../sdk/packaging/GUIDE.md)使用安装中的 `nova.py` 和一份工程。`sdk.json` 约束安装文件，`receipt.json` 绑定一次构建，两者分别校验。[安装实测](../evidence/TASK-012-02.md)和[玩家实测](../evidence/TASK-012-04.md)各自记录范围。

**S4 接口**　[应用 SDK](../../../sdk/packaging/application/kit/README.md)内含匹配的 NovaSDK 和 RuntimeSDK，外层清单为 application-sdk.json。正式项目通过 [构建器](../../../sdk/packaging/application/build/README.md)导出，每档持有 build.json、安装目录和单独的 ZIP。旧应用的 [S1 投影](../../../tests/play/acceptance/origins/README.md)只剥离新增 Application/，保持原有首件输入和复验包。两套交付的清单与启动入口分别验证。

## 谁提供窗口和可执行程序

| 交付方 | 必须独立复现的结果 | 失败与恢复 |
| --- | --- | --- |
| PLKIT-01 安装 | 清单列出公开库、头文件、语言包、宿主、生成工具、依赖版本与摘要。安装到含中文和空格的新路径，断开源码树、私有包源与其他安装，逐项核对 | 移走一项必需输入，报告具体缺件及来源。按同版清单补齐后复跑，项目不能写回 SDK |
| PLKIT-02 托管宿主 | 复用 LBSHIP-01 和 RFFLOW-01 的经验，提供 Win32 窗口、D3D12、C# 桥、调试和导出入口。两款分别在自己的入口命中断点，发行包带齐宿主、运行时、业务代码和内容 | 混入另一工程的资源、错档语言包或开发组件必须被识别。恢复正确组合，再移走 SDK、源码和缓存，按[玩法](game.md)复验输入与画面 |
| PLKIT-03 原生出口 | 同一安装物只选[原生模块](../../010-library/contracts/sdk.md)，应用自管循环，绘出首帧并退出 | 移除 VM 和托管场景框架仍能运行。发现隐式链接就退回，修复后重装并核对依赖 |

## 怎样找到工程

IDE、命令行和 Agent 从同一工程根读取 `nova.project.json` 与项目 `.csproj`。比对业务源码集合、入口、屏幕方向、纹理顺序和本次安装提供的能力。在副本的 `Scripts/` 下新建嵌套 C# 文件，由入口调用，复核 IDE、组装输出和玩家程序都能看到改动。入口歧义、路径越界、重名或缺件要定位到配置项，修正后可在新输出目录重试。

**现有边界。** [工程准备](../../../games/README.md)负责整理项目源与内容。[平台构建器](../../../tools/project_builder/nova_builder/platform.py)消费组装后的 `Game.cs`、桥接文件和已校验的内容包。独立安装把这两步收进一次 `build`，工作区和编译均指向本次安装的语言组件。每版交付均从游戏源在仓外重建。只交资源包、复制旧可执行文件或依赖[商店显示桥](../../../tests/refactor/consumer/game/Display.cs)均不能签收。

## 加字段和调速度分别走哪条路

[项目类型验收](../evidence/TASK-012-03.md)在 Windows 上通过。安装物复用同一份语言与场景基础库，项目声明、业务工厂、读取器及场景适配随项目构建。开发者拿[创作安装物](../../../docs/engineering/PLAY_AUTHORING.md)和自己的一份创作工程即可工作。完整玩家接入沿用后文的开发与发行配置要求。

1. **PLTYPE-01 复现错配。** [E1](../../../reports/architecture-639675f/evidence.md#e1) 中，游戏和提取器分别用了 .NET 10 与 11。沿用[原探针](../../../reports/architecture-639675f/probes/typed.py)，只换回带示例摘要的读取库，首次读取须在实例化前报 `catalog_digest_mismatch`。恢复匹配库，其余五个程序集摘要保持不变。分别记录游戏与工具所用版本。
2. **PLTYPE-02 从声明到实例。** 《星潮》声明 `Thruster.speed`，类型 GUID 下字段号 1，有限非负 float32，默认每秒 15 设计像素。允许 `create`、`prefab`、`read`、`update`，去掉 `update` 应保留读取并拒绝源覆盖，写入仍须[项目授权](session.md)。代码构建串联[提取](../../../tools/binding_generator/managed/ExportDeclarations.cs)和[生成](../../../tools/binding_generator/declared_types.py)，从同一次声明生成类型表、绑定、构造与赋值代码。用 [Nova.Assets.props](../../../engine/asset/preview/Nova.Assets.props) 自动构建匹配的读取库，禁止手换 DLL 或在场景中手抄赋值。
3. **PLTYPE-03 隔离与裁剪。** 《星港》以自己的命名空间、类型和资源键独立生成。两款分别核对工具查询、[场景实例化](../../../sdk/scene/assets/Nova.SceneAssets.cs)、[发行打包](../../../tools/asset_baker/nova_baker/ref_delivery.py)和宿主固定的声明摘要。注入错库、漏工厂、裁掉所需类型均须阻止发布且保留上次可用组合。修复后分别重建、复跑。在同一版上对照项目专用读取库和注入只读注册表的通用读取库，记录冷建、增量构建、启动、体积、解析分配、裁剪和报错位置。

**同型组件的重复挂载。** 默认同一节点只允许出现一次同一具体类。需要多个实例时，在组件类本身声明 `[AllowMultiple]`。检查直接绑定 `Nova.Scene` 的符号，父类上的标记、同名本地属性无效。不同节点或两次放置同一模板分别计数。冲突时 `open` 和 `export` 指向重复项并保留上个可用目录。

**只改已有值。** 新声明随客户端成套交付，不能随业务更新改变。策划改已声明的 JSON 值时，按[直读约定](../../011-refactor/contracts/preview.md)在原进程校验，在安全点重载，失败保留旧预览，无编译、生成或烘焙。机库第三架覆盖由 [PLEDIT](edit.md) 验证。

**08 接入可玩游戏时分别核对开发与发行配置。** 本轮独立窗口在两档均使用同一套原作纹理包，单独对照结构化资产。两款可玩工程接入后，在 Windows x64 开发档由项目按读取集解码源图，交 [DirectPreview](../../../engine/library/direct_preview/README.md) 显示。发行档用 [Direct](../../../engine/library/direct/public/nova/direct.hpp) 与已挂载内容包。核对 `NovaPackOnly` 与 `NOVA_PACK_ONLY` 一致，故意混入另一档读取器应拒绝。按同一输入复核结果，玩家包剔除预览库和开发控制。

## 独立复验与迁移

保留 [V05](../../../tools/project_builder/nova_library.py) 的 C++ 模板和星辉商店回归。E1 将商店直接交给 V05 导出触发 `identity_mismatch`，跨格式迁移只在[隔离副本](../../../tools/asset_baker/nova_baker/v05_conversion.py)核对身份历史、字段映射与实例，失败整组恢复。两款主线工程均不引用商店类型。按[交证要求](../data-model.md)分项目提交命令、摘要、首次错误和修复后结果。桌面验收与[其他平台](targets.md)分开。
