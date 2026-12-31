# R02 游戏集成与实测

2026-12-30，lead-R02 与 32 个子任务，基线 22c2d92 加 410 份已有工作区差异。对应 [SPEC-010](../specs/010-library/plan.md) 的 LBLANG、LBWORLD、LBRES、LBCOOK、LBASSET、LBSHIP 和 LBAUDIT。[变更约定](../specs/010-library/contracts/integration-r02.md) 与 [Starfall 编译指南](../docs/engineering/LIB_GAMEPLAY.md) 说明如何重建与接入。

## 在新 LIB 中画一帧

1. 游戏用 [GameObject2D](../sdk/csharp/Nova.Game.cs) 保持非零身份，或用 0 绘制临时精灵。两次提交同一个非零身份会被拒绝。隐藏或漏交会退役实体，再出现时重新创建。不会跨帧保存上一帧的借用指针。
2. [原生桥](../sdk/csharp/Nova.Game.cpp) 和 [项目帧](../templates/library/shared/project.hpp) 使用新版 0x4e470002 协议。每条命令 10 个字，新增纹理槽和对象号。旧工程仅声明单图时走兼容路径。需重新生成绑定并配套重建托管游戏、原生桥和平台工具包。
3. [World 同步](../templates/library/shared/world_objects.hpp)按提交结果维护实体与变换。[帧执行](../templates/library/shared/frame.cpp)在提交前获取本帧所用纹理的租约，按画家顺序执行，绘制结束逐项释放。实测 16 个纹理、128 个持久对象、两次换版，A/B/A/A 保持三个批次。128 是全帧的共享精灵上限。
4. [UI](../sdk/csharp/Nova.UI.cs) 管理置顶命中、捕获、禁用、焦点和进度条几何，样式由游戏绘制。[VFX](../sdk/csharp/Nova.Vfx.cs) 使用 CPU 定容粒子池，接入同一绘制预算。尚不覆盖完整布局排版、RmlUi 或 GPU 粒子编辑管线。
5. 新 SDK 可用 `--no-halo` 和 `NOVA_LANGUAGE_HALO=OFF` 移除示例模块。独立安装使用两次 C# 会话验证绑定、布局和错误 BuildId 拒绝。默认继续兼容旧消费者。新示例均独立构建，没有复制 Halo 场景。当前导出仍需要两套兼容资源版本与按需内容，资源脚本用整图预览满足该契约。

## 端到端结果

| 工程 | 运行证据 | 结论 |
| --- | --- | --- |
| [Starfall](../samples/library/Starfall/README.md) | Windows，D3D12，RTX 3060 Ti，.NET 10.0.405 | 解压后重新启动，1559 帧，32 条输入边沿，峰值 64 条。启动、暂停冻结、继续、失败、重试、胜利、重玩均有像素与回执验证。 |
| Starfall | Chrome 159，WebGL，ANGLE 硬件 D3D11 | 首跑自动玩家错过换道时间窗，保留该失败。原包和同一断言复跑通过，包括上下文丢失与恢复。首次超时根因未定。 |
| Starfall | Android arm64 开发档，GLES3 与 Vulkan | 两机均完成胜败闭环。见下表。 |
| R01 双块样例 | 同一 Windows SDK 和 7 个静态库 | 旧玩法及两份内容保留。34 帧验证两次点击、切换资源、恢复。 |
| [Orbit](../samples/library/Relay/README.md) | Windows，D3D12 | 1516 帧，17 次点击，34 条输入边沿，23 次观察。Relay 两次配对到 50 分，Gate 四次计分到 40 分，均覆盖超时与返回菜单。 |
| [STARPORT](../samples/library/Starport/README.md) | 用户指定的原手机项目 | 自有原包中 9 张图、21 个字形切片，共 70,233 像素。两档资源重烘焙与原 catalog 和 startup.pack 逐字节一致。原始游戏源码未找到，C# 交互按原机行为重写，使用新动作曲线与粒子参数。 |

### Android 实测

| 设备 | Starfall GLES3 | Starfall Vulkan 最终修订 |
| --- | --- | --- |
| K20 Pro 尊享版，API 30 | 8112 帧 | 两次启动共 10104 帧，两胜，48/48 输入回执 |
| 22041216C，API 34，Mali-G610 MC6 | 18198 帧 | 15072 帧，两胜，38/38 输入回执 |

- 两机原始 Vulkan 版均出现 `stage=submit status=3`。在 [NullDevice 回归](../tests/library/resources/multi_texture/graphics.cpp)中，模拟取不到图像或呈现围栏忙，原版在玩法已运行后将 Pending 提升为 Unavailable。改为 [PrepareTarget](../engine/rendering/library/src/graphics.cpp) 在开帧前检查就绪，持图时复用，呈现与尺寸调整取消时清理标记。连续两次等待均不消耗输入，恢复后一次交付。真机日志不足以区分是哪个围栏或取图分支等待。
- 22041216C 偶发冷启动首击未进应用日志。未标记星港包冷启动后等待 2 秒和 25 秒，首次 ADB 90 毫秒原地点按都未入队。临时诊断包 4 次独立冷启动中有 1 次未到达 Android 的 DispatchTouchEvent；同位置第二次和其余 3 次的首次输入均有完整分发、回调和成功回执。不能区分系统与注入端原因，不能据此外推手指操作。未向引擎加入猜测性输入重放。诊断须为 Development 并加入 Game.TouchTrace.cs，未标记与 Shipping 产物均剔除诊断。已登记触摸和首击尝试分别计数。
- 托管开发包使用 .NET 10.0.405、Android SDK 36、NDK r28c、API 29+ 和独立调试签名。工具链有 XA1040 和 CS1701 警告，Android CoreCLR 仍为实验功能。旧的 sdkCalls 等计数不代表新游戏成本，没有用它们推算性能。

### 星港复刻与画面回归

原版在 K20 Pro 上的游戏区为 1080 × 2200。新版为全屏竖向布局。两台均完成英文和中文升降、切回英语，舷窗中心从约 51% 高度升至 31% 再复位。K20 Pro 走 GLES3，2466 帧。22041216C 走 Vulkan 1.1，3957 帧。两台各收到 12 条输入边沿。原版运动曲线与参数未知，仅按交互、关键位置和资源复核。

首次重建在高帧率下一次只生成一个粒子，每次角度都落在中线。改用逐粒累加相位后，120 Hz 仿真稳定阶段每侧最低可见数从 0 变为 6。22041216C 真机在同语种飞行图减去停泊图后，暖色像素宽度从 24 增至 123 至 140 像素。K20 Pro 采用横向 5% 至 95% 分位跨度，从 61 至 63 增至 80 至 91 像素。两种指标不能横向比较。

[画面回归](../tests/library/starport/screens.py)比较 4 组共 37 帧，拒绝 8 个错误顺序、错误按钮、错位或喷焰不足反例。最终版复验命令如下。

```powershell
python -B tests/library/starport/screens.py E:/NovaR02-a25/particle/120422 --particles
python -B tests/library/starport/screens.py E:/NovaR02-a26/starport2 --top 100 --particles
```

### 可重复检查

在仓库根目录的 PowerShell 中设置全新仓外目录 `$run` 和 .NET 10 SDK 安装目录 `$net`。宿主测试另须加载 MSVC x64、CMake、Ninja 与 DXC。脚本使用 Python 3.11+，本轮为 3.15.3。

```powershell
python scripts/check_docs.py
python -B -m unittest discover -s scripts -p "test_*.py"
python -B ci/library/verify_game.py --out "$run/cpu" --dotnet $net
python -B tests/library/relay/model/run.py --out "$run/relay" --dotnet $net
python -B tests/library/starport/model/run.py --out "$run/port" --dotnet $net
python -B scripts/library/check_lib_readiness.py --gate-mode release --json
git diff --check -- .
```

[15 步游戏 CPU 检查](../ci/library/verify_game.py)全部通过，包含 256 条路线、35,136 帧飞行与暂停比较、四档 HUD、真实静态库与 NullDevice。Relay 与 Gate 对原脚本函数体做语法适配后，21,938 局、1,054,210 拍和 34 项数值检查一致。此次没有运行旧 daScript 虚拟机。星港覆盖 5 种竖屏，2,165 帧，包括 120 Hz 逐帧单发导致尾焰居中的旧反例。

以下实机命令记录本轮包和回执。重新构建时用实际生成的新 SHA-256。D3D12 测试保持窗口可见，Web 测试用 Playwright 驱动 Chrome，测试期间独占该桌面。

```powershell
python -B tests/library/starfall/windows.py E:/NovaR02-a22/unzipped02 063e9ce1aad8b5dd2c44ad5e1f91293953cb18fd6ddd16a414d2fd23f07ae8fd "$run/starfall.log"
python -B tests/library/relay/windows.py E:/NovaR02-a22/alternate/relay01-unzipped 48542cd888d7afbe6acb2aa33568888277ef4dd9a0faf7d6cd605c1d675401e8 "$run/orbit.log"
python -B tests/library/gameplay/windows.py E:/NovaR02-a22/alternate/gameplay01/package b18acad16c0dc55d22443159b51f9fd90216d94a5d73b0e2ab9590f9e3a194c1 "$run/legacy.log"
node tests/library/starfall/web.cjs E:/NovaR02-a23/x01/game de834f25ae503d13a2361c34fd357ad032403a800093b052724a390e069a76db E:/NovaOff29/chrome-win64/chrome.exe E:/NovaOff29/playwright-core/package E:/NovaOff29/pngjs/package "$run/browser"
```

## 回归与发布界限

- 工作区脚本测试 230/230。首批 42 步快照的 project-builder、iOS、Web 三组旧夹具失败，更新后分别 11/11、151/151、29/29。
- 第二批 43 步快照通过 40 步，原始报告 SHA-256 为 `1913cd5dfc5aa0e8139d28ec4b95b9aaefd692a9609770fa3e0a3f59a27c63ba`。失败项包括漏分类的验证入口、旧窗口恢复夹具未提供 AcquireTarget，以及旧调用方扫描超过 120 秒。补充精确分类与相邻未知文件反例、补齐夹具后，在当前工作区用同一 verify_host 计划与判定函数复跑，final-review 46/46、android-recovery 313 条断言、engineering 14/14 均通过。保留原超时设置。另复验发布状态，仍为 BLOCKED。原快照保留 FAILED 结论，分组复跑不等同于单次全绿。
- 22041216C 的星港冷启动复验共 7 次，首次自动点击缺失 3 次，原位再试均成功。已同签回装无诊断标记的最终版，首触切换中文后正常退出。按用户确认清理 18 个原有测试安装实例和 4 个本轮临时安装实例。每台保留 Starfall GLES3、Starfall Vulkan v3 和一份新版星港。
- [发布仪表板](../scripts/library/check_lib_readiness.py)工程检查 14/14，发布检查退出 2。LBPORT-03、LBSHIP-02、LBSHIP-04、LBSHIP-05 的正式设备证据、旧入口退役与重跑、跨平台签名清单和下游审计仍未闭合。两台 Android 开发包与桌面浏览器实测仅覆盖本报告环境。未在 iOS 真机、Safari 或其他 GPU 上复验。
- 本轮在 E:/NovaR02 及任务独立目录保留原始失败、测试输出和应用回执。E:/NovaR02/deliver 内的 packages.json 记录本地交付件摘要。设备旧包清理按用户确认清单执行。没有提交 Git 或发布制品。
