# RFC-0021 面向游戏团队的 C# API 与场景开发体验

状态：设计已采纳，接口与平台实现待验证

2026-12-30　[ADR-0034](../adr/0034-csharp-game-api.md) 在 [ADR-0033](../adr/0033-engine-library.md) 的库式边界内确定框架与业务交付行为。关联 [PRD-001、002、004、006、008、009](../product/PRD.md) 和 [SPEC-011 重构计划](../../specs/011-refactor/plan.md)。[SPEC-010](../../specs/010-library/spec.md) 继续验证已有路径。

## 产品方向

**负责人明确的要求。** 游戏团队应当开箱可用。评估设计时要计入开发者已有的认知和学习成本。业务逻辑热更新是刚需，下载或安装完成后重启游戏生效即可。iOS 应与其他目标提供同样的业务更新能力，调整目前把业务代码随宿主整体 NativeAOT 编译的路线。

**技术授权。** 项目负责人就框架、类型系统与更新等剩余问题授权“这些问题你自己决定就行”，随后要求“把我们前面讨论的这些架构设计全部落地到我们的文档体系，制定详细的重构计划”。下列行为是据此作出的技术选择。授权覆盖设计和计划，未授予渠道发布许可，也不构成设备实测。

以 Unity 开发者熟悉的概念、操作和默认行为为 C# 场景 API 的起点。开发者应能读懂示例、预判操作结果、用公开服务替换框架。每项差异要说明给游戏团队带来的收益、可能误用的旧习惯和验证办法。兼容范围止于开发经验，不承诺 Unity 源码、程序集、插件或资产文件兼容。

**当前基线。** 以下对照取自 `22c2d92` 加 2026-12-30 共享工作区。下文 C# 是拟议用法，尚未作为 SDK 接口交付。

| 现有事实 | 用来检验设计的例子 |
| --- | --- |
| `sdk/csharp/Nova.Game.cs` 的 `Game2D.Update(ref GameFrame)` 负责逐帧提交。`GameObject2D` 保留托管属性，漏交一帧会使模板退役对应的原生对象 | 角色移出镜头再回来，游戏引用、生命值和组件实例应保留。渲染可见性单独控制 |
| `templates/library/shared/world_objects.hpp` 依绘制 ID 同步原生对象，`frame.cpp` 又构造直接绘制记录 | 批量弹幕应能与角色同屏，验证画序、资源版本和调用成本，检查是否为每条绘制重复维护实体 |
| [原生 Prefab](../../engine/scene/library/src/world_prefab.cpp) 已按集合创建对象，[卸载实现](../../engine/scene/library/src/world_commit.cpp) 按归属移除，保留外部子对象的世界变换 | 复用已验证的归属语义。当前原生证据不能代验 C# 组件回调和异步卸载 |

## 从游戏代码看接口

开发者拿到一个敌人模板，希望指定出生位置和速度，随后能停用并重新启用它。普通用法无需创建 World，也无需处理原生句柄。

```csharp
using System.Numerics;
using Nova.Gameplay;

public sealed class Enemy : Behaviour
{
    public float Speed { get; set; }

    protected override void Update(float dt)
    {
        Transform.Position -= Vector2.UnitX * Speed * dt;
    }
}
```

`Vector2.UnitX` 指向右侧。速度为正时，每步从世界位置减去这个方向上的位移，敌人就向左移动。

以下代码放在游戏方法内。调用者已持有加载完成的 `Scene scene`、单根模板 `Prefab enemyPrefab` 和世界坐标 `Vector2 spawnPoint`。模板的根对象已挂载一个 `Enemy`。

```csharp
var enemy = scene.Instantiate(enemyPrefab, obj =>
{
    obj.Transform.Position = spawnPoint;
    obj.GetRequiredComponent<Enemy>().Speed = 100;
});

enemy.SetActive(false);
enemy.SetActive(true);
```

`scene.Instantiate` 将根对象传给配置函数。`obj.GetRequiredComponent<Enemy>()` 要求该对象上恰有一个 `Enemy`，不会查找子对象。若缺失，查询会抛出 `InvalidOperationException`，指出对象编号、名称与组件类型。场景会在激活前清理本次候选，调用方可用 `enemyPrefab.Guid` 补充模板信息。修正模板后重试，场景中只出现一次敌人。若不需要注入参数，可直接调用 `scene.Instantiate(enemyPrefab)`。多根模板使用 `scene.InstantiateAll(enemyPrefab)`。

## 接口取舍

优先对齐操作结果、默认参数和回调时序，其次是类型与方法名。对有意改变的行为，优先让类型、参数名或诊断直接说明差异。以下以 Unity 6.0 脚本 API 为参照。

| 开发者熟悉的操作 | Nova 约定行为 | 选择依据 |
| --- | --- | --- |
| `GameObject`、`Component`、`AddComponent<T>()` | 保留对象和组件模型。公共属性用 `GameObject`、`Transform`、`Position` 等 PascalCase 名称 | 便于识别概念，统一 C# 代码和生成说明。沿用 [GameObject 的基本分工](https://docs.unity3d.com/6000.0/Documentation/ScriptReference/GameObject.html) |
| `SetActive(bool)` | 改 `ActiveSelf`。父级失活时，子对象的 `ActiveInHierarchy` 仍为假。有效启用状态改变才触发 `OnEnable` 或 `OnDisable` | 单独管理组件 `Enabled` 和显示状态，防止隐藏图片暂停业务。[Unity SetActive](https://docs.unity3d.com/6000.0/Documentation/ScriptReference/GameObject.SetActive.html) |
| `Transform.SetParent(parent)` | 默认保持世界变换，显式选项可保留局部变换。成环、跨 World 或需逆变换却不可逆时拒绝并保持原状 | 默认与 [Unity SetParent](https://docs.unity3d.com/6000.0/Documentation/ScriptReference/Transform.SetParent.html) 一致。改变父级不隐式转移卸载归属 |
| `GetComponent<T>()` | 无匹配返回 `null`，唯一时返回该实例，多项时报告歧义。`TryGetComponent<T>` 对缺失返回 `false`。需要全部时用 `GetComponents<T>()` | [Unity 返回首个匹配且顺序未定义](https://docs.unity3d.com/6000.0/Documentation/ScriptReference/GameObject.GetComponent.html)。沿用 [Nova 单值查询的歧义检查](../../engine/scene/library/src/world.cpp)，避免选错同型组件 |
| `Awake`、`Start`、`Update`、`OnDestroy` | 用户脚本继承 `Behaviour`，用 `override` 声明。`Update(float dt)` 接收本次推进的秒数 | 与 [Unity 无参 Update](https://docs.unity3d.com/6000.0/Documentation/ScriptReference/MonoBehaviour.Update.html) 有意区分，让编译器核对签名，支持独立暂停和预览 |
| `Destroy` 与空引用 | `null` 沿用 C# 引用语义。接受请求即令 `IsAlive` 为假，帧末统一提交移除，旧引用不可修改后来复用的对象 | 避免引入 [Unity Object 的特殊相等判断](https://docs.unity3d.com/6000.0/Documentation/ScriptReference/Object-operator_eq.html)。销毁范围见[场景约定](../architecture/target/scene.md#托管对象的生命期) |
| 位置、旋转与画序 | 使用 `Vector2`、`Position`、`LocalPosition`、`RotationDegrees`、`SortingOrder`。世界到屏幕由相机转换 | `Nova.Spatial.cs` 当前像素空间从左上起算，Y 向下，顺时针弧度。公开角度和底层弧度只转换一次，画序单独表达 |

**构造顺序。** [Unity Instantiate](https://docs.unity3d.com/6000.0/Documentation/ScriptReference/Object.Instantiate.html) 创建激活实例时可在调用返回前触发生命周期方法，随后再调用 `Init` 可能太晚。Nova 在所有组件就位、模板引用解析完成后执行可选的同步初始化函数，成功后再将整组对象交给场景。首次激活时执行 `Awake`，有效启用时执行 `OnEnable`，首次更新前执行一次 `Start`。重新启用不重复 `Awake` 和 `Start`。准备阶段只配置候选对象，失败仅撤销未发布的引擎状态。已发布后的用户回调异常照实报告，禁止自动重放业务。

**默认入口。** `SceneManager.LoadSceneAsync` 只替换当前游戏默认 World 的主场景，首次调用填入空位。附加场景、常驻对象和独立预览保持原状。附加加载显式指定模式，卸载指定实例。便利入口只在已绑定的游戏上下文内有效，缺失或歧义时要求使用 `world.Scenes`、`world.Time` 和 `scene.Instantiate`。完成异步替换前复核发起时的游戏、World、主场景代次和请求号。后发的有效替换请求使先前未提交请求失效，失败保留旧主场景。

**组件查询。** 单实例类型拒绝重复挂载。可多实例的类型按组件身份分别查询。多个匹配项使 `GetComponent<T>`、`TryGetComponent<T>` 和 `GetRequiredComponent<T>` 均报告歧义，列出候选身份。只有零匹配才允许 `TryGetComponent<T>` 返回 `false`。需要按业务规则筛选时使用枚举接口。

## 场景与对象归属

| 概念 | 对游戏作者意味着什么 | 例子 |
| --- | --- | --- |
| World | 一组可以相互查询、共同推进的运行对象。默认每个游戏实例提供一个 | 主世界暂停，另一个 World 的换装预览继续播放。增加摄像机只增加绘制 |
| Scene 资产 | 独立加载的内容入口 | `Town.scene` 可以放置多个 `House.prefab`，也可以分区引用按需装入的内容 |
| Scene 实例 | 一次装入或代码创建得到的归属范围，包含此后动态加入的对象 | `town.Instantiate(enemyPrefab)` 产生的敌人随本次城镇卸载 |
| Prefab | 描述初始对象、组件与内部引用的可复用模板 | 同一房间生成两次，每个开关只控制本房间的门 |
| GameObject 与 Component | 对象提供身份和存活状态，组件提供能力，Transform 表示空间关系 | 常驻玩家暂挂到城镇马车上。卸载城镇后，玩家脱离马车并保持位置 |

**保留两种资产的使用意图，共用一套创建规则。** 游戏作者能区分关卡入口和可放置模板。两者复用稳定标识、嵌套、属性覆盖、引用重映射与批量构造。示例后缀仅为表达用途，源文件按 [ADR-0037](../adr/0037-structured-assets.md) 使用 JSON。普通 Prefab 实例默认归调用方指定的 Scene，无需为每个子模板建立独立 Scene。独立卸载的分区应显式加载，避免一次递归装入整张地图。

**对象来源、挂接和归属分别记录。** 来源说明对象由哪个模板生成，`Transform.Parent` 说明它跟随谁，归属决定卸载时谁负责清理。改变任一项都不自动改写另两项。框架检查跨集合引用是否有效，拒绝跨 World 的场景字段绑定和父子挂接。游戏自行持有的普通 C# 引用由游戏管理。

**异步和共享资源。** 用 `await scene.Assets.LoadAsync<T>(key, scene.CancellationToken)` 表达作用范围。卸载时取消尚未完成的请求，迟到结果不得进入同名新场景。只归还当前场景所持的引用，其他场景和已提交绘制的读者仍可使用共享资源。替换场景准备失败时旧场景仍可运行。资源切版沿用[现行内容版本和租约规则](../architecture/target/delivery.md)。

## 对游戏团队开放的能力

| 层次 | 维护者和职责 | 使用方式 |
| --- | --- | --- |
| 游戏逻辑 | 游戏团队决定规则、数据结构、场景流程、时间策略和更新顺序 | 用普通 C# 对象或自有 ECS 实现战斗，按需挂接表现 |
| 场景框架 | 引擎团队提供 GameObject、组件、Scene、Prefab、默认 World 和常用表现组件 | 默认模板可用，允许项目跳过框架 |
| C# 服务 | 引擎团队维护资源、输入、空间变换、绘制批次、专业模块及诊断的公开契约 | 框架和游戏共享同一入口。角色用组件，弹幕按数组批量提交 |
| 原生实现与绑定 | C++ 提供独立服务、设备与资源生命周期、原生场景能力和提交检查。语言适配器封装 ABI 和运行时 | 原生程序无需 C#。其他语言可另接公开服务，既有 C# 玩法和框架不自动跨语言迁移 |

场景框架只依赖公开服务。宿主提供应用帧机会，游戏决定模拟零次、一次或多次。工具与 Agent 根据同一公开声明查询接口和定位实际实例，发行物移除开发控制入口。实现取舍、原生消费者和回退条件见 [ADR-0034](../adr/0034-csharp-game-api.md)。

首期提供有归属的取消、随 World 时间推进的定时器、强类型事件订阅和 `async/await` 入口。暂停游戏模拟不阻止资源请求结算。卸载时取消定时器和订阅，清理迟到结果。游戏决定对象池的容量、复位规则和租借策略。停用复用不触发销毁，使用者需更新租借代次并取消旧请求。首期不内置第二套协程调度器、全局事件总线、通用对象池或玩法 ECS。

## 重启后的业务逻辑更新

**目标。** 维持同一客户端、引擎和资源版本，仅替换业务逻辑。运行中的 A 继续服务，完整重启后首次执行 B。无需进程内卸载程序集、迁移活动对象或同时运行两套规则。贴图与资源目录仍可按既有帧边界切换，不能用换图成功证明逻辑更新。

**版本边界。** 首期允许在同一公开契约内调整已有规则。例如领奖条件从 10 改到 12 可以单独更新。增加公开组件、可序列化字段、动作签名或原生能力必须先生成并验证新兼容基线，旧宿主拒绝按单一业务补丁载入。业务持久数据兼容和外部副作用归游戏。首次启动确认及异常回退按[语言适配契约](../architecture/target/language.md#回调退出与更新)执行。

**现状与迁移。** [Windows 工程](../../templates/library/windows/Game.csproj)及 [iOS 工程](../../engine/modules/managed/ios/NovaIos.csproj)均把项目源码纳入编译。后者启用 `PublishAot` 且关闭解释器。[iOS 构建器](../../tools/project_builder/nova_builder/platform_ios.py)和 [IPA 验证器](../../tests/library/platform/ios/verify_ipa.py) 还依赖当前产物形态。应一并评审宿主入口、SDK 和业务模块拆分、裁剪保留项及包内检查，保留无 VM 对照。不能仅切换工程开关或删除旧断言。

iOS 按相同的业务模块契约选型，保留 [ADR-0031](../adr/0031-ios-metal-baseline.md) 的部署要求。Native 和 Web 分别验证执行后端，统一行为不要求同一个二进制文件。技术实测与渠道准入分别记录，发行前复核 [App Store 审核指南 2.5.2](https://developer.apple.com/app-store/review/guidelines/#software-requirements) 和 [Google Play 设备与网络滥用政策](https://support.google.com/googleplay/android-developer/answer/9888379)。未能证明许可的渠道不得标为支持。

## 验收与反例

以下是待补的消费者用例。编号指向 [SPEC-010 的相关回归](../../specs/010-library/spec.md)，现有用例的通过记录只覆盖原范围。

| 场景 | 操作与预期结果 | 关联回归 |
| --- | --- | --- |
| 首次接入 | 让熟悉 Unity 的开发者仅凭公开包与示例完成生成、移动、停用和换关。记录首次运行耗时、查阅点及误判的默认行为，和当前 SDK 同题比较 | TEST-010-04、TEST-010-06、TEST-010-11 |
| 对象生命周期 | 隐藏两帧、停用父级后启用子级、再恢复父级。身份保留，回调次数符合约定。注入缺失和重复组件，修复后只创建一次 | TEST-010-04、TEST-010-05 |
| 多场景与预览 | 加载两份房间，玩家临时挂接，卸载其中一份。另一份的开关、常驻玩家和共享纹理都可用。战斗暂停时推进预览一次，再画两个视口，事件只发一次 | TEST-010-02、TEST-010-05、TEST-010-12 |
| 取消与恢复 | 加载中卸载并重建同名场景，旧结果迟到。新场景无旧对象，旧请求释放一次。另注入替换失败，旧场景可继续操作并重试 | TEST-010-02、TEST-010-10 |
| 框架可选 | 比较无 VM 原生、C# 直接批次和框架混合绘制。相同输入和画序下核对图像、实体数、跨边界调用、分配、帧耗和包体。过期资源必须拒绝 | TEST-010-01、TEST-010-05、TEST-010-06、TEST-010-14 |
| 业务模块 A → B | 仅改同一敌人的受击规则。原进程继续 A，冷启后看到 B。分别注入坏签名、错误契约与启动失败，核对回退，再提交修正版本验证成功 | TEST-010-07、TEST-010-09、TEST-010-13 |

仓外同源游戏以 Windows 为首个完整对照。并行调查各端装载及渠道，分列 Android、iOS 真机与 Web 桌面和移动浏览器的开发及发行制品。SDK 负责人留接口、调用和回调记录，平台负责人留构建清单、版本标识、设备、启动日志与成本。性能预算先按[验证矩阵](../roadmap.md)核对，缺目标、预算或原始记录时标明缺口。新增用例按 [SPEC-011](../../specs/011-refactor/spec.md) 验收，不改变既有完成状态。

<a id="待决项"></a>

## 四项评审结论

以下保留原评审入口。四项行为均已决定，具体实现随重构验证。

| 原问题 | 决定与检验 |
| --- | --- |
| 销毁和卸载 | [Unity Destroy](https://docs.unity3d.com/6000.0/Documentation/ScriptReference/Object.Destroy.html) 的父子连带销毁在 Nova 遇到归属边界即停止。销毁马车后同帧查询不含马车，跨归属玩家仍在原世界位置 |
| 默认调用范围 | 并存两个游戏时，缺失绑定不能默认选择其中一个。只换目标主场景。查找组件时能区分缺失和歧义 |
| 原生与托管分工 | 仅显式选择原生持久实体的消费者持有该身份。对照纯直绘与原生快照，复核画序、资源有效期和诊断，再移除模板的强制同步 |
| 各端业务模块 | 业务采用[同一冷启动约定](../architecture/target/language.md#回调退出与更新)。首启未确认的版本隔离。iOS 与 Web 的具体执行方式按目标实测，未获渠道许可单列缺口 |
