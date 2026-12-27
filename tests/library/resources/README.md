# 从交付目录加载资源并在帧边界切换

使用和应用同一批构建的 C++20 安装包。[资源核心](../../../engine/asset/library/public/nova/resources.hpp)只依赖 Runtime。[候选接口](../../../engine/asset/library/public/nova/resources_change.hpp)随核心一起安装。可选的[场景桥](../../../engine/asset/library/public/nova/world_resources_bridge.hpp)另需 World。版本号相同仍需用实际头和库编译、链接。新头与旧 Runtime 混装时 `BindMaintenance` 会缺失。

## 选择一个入口

| 目标 | 从哪里开始 | 验证内容 |
| --- | --- | --- |
| 最小应用 | [switching.cpp](switching.cpp) | 一个资源服务、首次挂载、换图、取消、损坏恢复与回退 |
| 两个 World | [frozen.cpp](frozen.cpp) 和 [edits.cpp](edits.cpp) | 冻结和离屏对象、旧快照、跨版本编辑与丢弃重备 |
| 直接批次 | [fallback.cpp](fallback.cpp) 和 [interleaved.cpp](interleaved.cpp) | 显式占位、实际身份、同一槽位被不同引用重用 |
| 预算和并发 | [overlap.cpp](overlap.cpp)、[subscribers.cpp](subscribers.cpp)、[late.cpp](late.cpp) | 峰值、过期通知、工作票、停机和延后回收 |
| 单独验证帧入口 | [hooks.cpp](hooks.cpp) | 无 World、无资源实例也能检验技术回调和帧号 |

先按[独立 SDK 指南](../../../specs/010-library/contracts/sdk.md)安装 Runtime。用 [Resources 的独立工程](../../../engine/asset/library/CMakeLists.txt)配置安装，给 CMake 传入 Runtime 安装前缀。项目只消费 `Nova::Resources` 时不必提供 World。需要场景桥时在生产端开启 `NOVA_RESOURCES_WORLD`，提供同版的 World 安装前缀，消费端查找 `NovaResources 1.0.0 EXACT` 的 `WorldResources` 组件，链接 `Nova::WorldResources`。参见[消费工程](CMakeLists.txt)的依赖与逐头检查。

## 装配和读取

1. 在应用生命周期里安装 `ResourceService`，保持配置地址和回调上下文有效至清场完成。启用 World 时先启动资源服务，给 World 提供同一配置生成的 `WorldResources`。项目决定启动、推进和收尾顺序。
2. 向 `Mount` 提供可信的目标、档位、ABI、兼容摘要、交付文件摘要及该目录专用的不可变来源。保留已经挂载的分包。新版本使用独立位置，避免覆盖尚有读者或工作票的旧文件。[文件适配示例](project/io.hpp)把针对此目录的引用计数与文件读取分开。
3. 首挂检查启动包和目录。对尚未驻留的项调用 `Request`。一次读取可以服务多个订阅，取消某个订阅不取消其余订阅。每张已取出的 `Ticket` 即使过期也须运行一次 `RunWork`。线程池拒收时在所有者线程兜底，销毁前等待工作线程返回。
4. 在 Ready 调用一次 `EnableChanges`。如有场景引用，在排入第一个候选前用 `IncludeWorlds` 登记同一个 World 服务，覆盖其中全部 World。资源服务占用该实例唯一的帧维护入口。普通读者用 `Acquire`，持续生效的直接引用用 `Track`，绘制前用 `Selected` 和 `AcquireBatch` 取得实际身份及可单独归还的租约。

## 由应用选择何时切版

- 将 `Current` 返回的完整版本交给 `QueueChange`。应用保留返回票据。一次仅有一个在途候选，重试取得新序号。上一份终态回执只保留到下一次成功排队，追溯所需内容要及时复制。
- 暂停期间由 Host 继续 `Pump`。一次维护有完成数量上限，并前进一个准备阶段。目录与包按同步来源读取，一个阶段可读完整分包，不能把次数上限当作耗时或字节保证。就绪并不会消耗应用帧。
- `Pump` 的状态表示技术进度。用 `InspectChange` 检查候选本身，尤其是 `Rejected`、`Cancelled`、失败文件、GUID、偏移和短缺字节。旧目录可以继续服务。挂载间要容纳新旧载荷和在途预留，固定载荷是活动量的子集，暂存是预留量的子集。
- 成功开帧前会再次核对存量引用。两次准备间改变了绑定时，必须重做计划。相同载荷集合与优先级可复用已验证字节。需要不同载荷时可先开旧版帧。成功发布以 `Published` 和 `effective` 为准。同一内容再次挂载也会取得新代次。`FrameMount` 仅认本实例最近一次成功开帧的准确令牌。
- 业务通知在成功开帧后派发。本次开帧准备中产生的新投递留到下一截点。要让已完成的读请求赶上本次截点，在开帧前调用 `Pump` 或 `PumpReads`。每次成功开帧都须配对收尾。
- 实时组件视图借用至下一次成功提交、重绑或关闭。需要跨帧保存时先取得独立租约或快照。旧租约可读和归还，禁止用来新提交。由旧目录准备的未提交预制体编辑会过期，调用 `Discard` 后从当前目录重新准备。
- 归还所有独立租约、快照和工作票，注销不用的批次。停机继续泵送至服务完成。旧载荷、在途工作和旧来源的释放点可以不同。CPU 就绪、实际绘制提交、GPU 完成、读回和呈现各自留证。

## 重建与验收

[make_inputs.py](make_inputs.py) 从 09 的分发包生成各档输入，[make_invalid.py](make_invalid.py) 生成独立的损坏与恢复对。Windows 运行 [run_isolated.py](run_isolated.py)，Web 运行 [run_web.py](run_web.py)。两者分别接收对应的上游安装树，使用不同的全新仓外输出目录。Web 的 Node 运行与浏览器验证单独记录。参数、上游制品、失败与恢复见[资源包验收](../../../specs/010-library/evidence/TASK-010-10.md)。
