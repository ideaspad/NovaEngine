# TASK-003-01 Wave 3 · Vulkan 1.3

2026-12-15，Codex，PRD-005 / ADR-0008 / ADR-0012 / FR-003-01、02 / TEST-003-01、02 的 Vulkan 子集。依据 [工作项 VK-01 至 VK-12](../../../../../specs/003-m2/work.md) 和 [RHI §7.2](../../../../../docs/rhi.md)。父仓库 `C:/AA/tools` 基线 `339b0396f23a4b65b6634369a35c7524168d9f9b`，接手时 GameEngine 为未跟踪工作树，Vulkan 子目录尚不存在。只新增本目录七个文件。未修改父级构建、共享接口或工作项状态。

## 复现

在 GameEngine 根执行以下命令。三条均退出 0，脚本单测 43 项通过。

```powershell
python -B engine/rendering/rhi/backends/vulkan/verify.py --output C:/AA/.temp/NovaEngine/TASK-003-01/vulkan-20261215
python scripts/check_docs.py
python -B -m unittest discover -s scripts -p "test_*.py"
```

Windows 10 专业版 x64，RTX 2070，NVIDIA 621.24，MinGW GCC 15.1.0，Python 3.11.0，CMake + Ninja。使用 `C:/AA/.temp/NovaEngine/tools/vulkan-sdk-1.4.363.1`，子进程 `VK_LAYER_PATH` 指向其 `Bin`，显式开启 `VK_LAYER_KHRONOS_validation` 和同步验证。GLSL 450 夹具走 glslangValidator、spirv-val、SPIRV-Cross 反射。仅使用现有 `C:/AA/.temp/NovaEngine/deps/rmlui-58c75153/Backends/RmlUi_Vulkan/vk_mem_alloc.h` 原版 VMA 3.0.1 单头，SHA-256 为 `087975b663fb5e5c0fd0ff9aac7f9fd5a0fada72f8d1f65b6bd8fcfd3a388359`，无需链接 RmlUi。可用 `--sdk` 和 `--vma` 指定相同环境的其他目录。

## 实测

正常进程完成三次独立启动、绘制、呈现与销毁。共 72 次呈现，验证层错误与警告各 0。负例单独启动，只接受指定同步错误一次。

| 编号 | 输入和判据 | 结果 |
| --- | --- | --- |
| VK-01 | 枚举实例扩展、层、设备扩展、队列，查询并单独启用三项特性 | 图形与呈现同族 0，dynamicRendering、synchronization2、timelineSemaphore 均为真，D32 支持深度附件 |
| VK-02 | Win32 隐藏窗口，按真实表面查询每个队列族、格式、尺寸及模式 | 排除 3 个不支持呈现的族，5 种格式、5 种模式，选择 BGRA8Unorm、FIFO |
| VK-03 | 实际交换链图像逐一导入，查询数量与视图、存活表计数对照 | 每次 3 张图像及 3 个视图，零尺寸暂停，恢复后绘制成功 |
| VK-04 | VMA 专用分配，按映射和用途选择内存类型。创建并绑定真实图像后注入 OutOfMemory，先释放图像与分配再撤销前端句柄 | VMA allocationCount / blockCount、存活纹理均归零，下一次创建成功。未耗尽实体显存 |
| VK-05 | 上传 2048 B，偏移 68 B，原子大小 64 B。强制调用 vkFlushMappedMemoryRanges。另测末端越界和 UINT64_MAX 偏移 | 刷新范围 [64, 2176)，越界均被拒绝，令牌不变。此卡 3 个主机可见类型均为 coherent，未覆盖物理非一致内存的可见性差异 |
| VK-06 | 反射 set 0，binding 0 为独立图像、1 为采样器。映射布局、池、集合、管线布局，实际采样 | 上限 2，第三次返回 OutOfCapacity，释放一个集合后重建成功 |
| VK-07 | 请求 RGBA8 两次，再换 BGRA8、附加 D32、换成两个 RGBA8 附件 | 5 次请求实际创建 4 条动态渲染管线。原单色 Pass 拒绝另三条不兼容管线 |
| VK-08 | 空命令、上传及两次全屏三角形绘制，最后经图像复制与主机失效操作读回。先清中间目标再对未初始化目标 Load 的反例 | 每轮 32 × 16 个像素的 RGBA 全部相等，C++ 和 Python 均检查。非法加载定位到第 3 条命令，提交令牌未前移 |
| VK-09 | BarrierCompiler 合并后的缓冲及图像屏障、逐次用途转换经 vkCmdPipelineBarrier2 发出。对照组重复覆盖同一缓冲区 512 B，负例仅漏第二次写之前的依赖 | 正常零诊断。负例录制时命中一次 SYNC-HAZARD-WRITE-AFTER-WRITE，丢弃录制，未提交。首次脚本误从正文取 ID，保留 negative-first.log，修正为 pMessageIdName 后复测通过 |
| VK-10 | 两个帧槽各有取图信号量，三张图像各有呈现信号量和 EXT 呈现围栏。独立时间线只记录提交成功值 | 注入取图 OUT_OF_DATE，令牌与等待次数不变。跨帧槽轮转、中途 WaitIdle 后复用均通过 |
| VK-11 | SetWindowPos 实际调整客户区，从 320×240 到 512×384、0×0、400×300 | 每个非零尺寸呈现 8 帧纹理绘制。旧纹理、旧视图、旧命令及旧图像 Present 被拒绝。隐藏窗口无肉眼显示验收 |
| VK-12 | 延迟释放、带在途对象析构、模拟设备丢失、重开设备 | 每轮 Foundation 活跃分配和字节、VMA 分配和内存块均为 0。模拟前安全排空健康 GPU，保留前端未观察完成状态。丢失后代次清零，不等待令牌，新设备拒绝旧句柄和令牌。未制造真实驱动重置 |

每个输入像素取 `(7x, 13y, x XOR y, 255)`，两次采样都按 GBRA 重排。期望输出为 `(x XOR y, 7x, 13y, 255)`，左上角为原点，零容差。输出目录的 `frame0.rgba` 到 `frame2.rgba` 均为 2048 B，SHA-256 均为 `c431f12c0af164eef02068594a491f4629035c00894c1e41b9f2c708c823620e`。原始记录见同目录 `normal.log`、`negative.log`、`reflection.log`。本机另保存 `vulkaninfo.log`。

## 边界和集成

- `vulkan_device.hpp` 只包含共享 DeviceBase。独立翻译单元的 `header.log` 未引入 Vulkan、Win32 或 VMA。自有目标按 `-std=c++20 -O2 -Wall -Wextra -Werror -fno-exceptions -fno-rtti` 编译。源码检查、`symbols.log` 与 `build/compile_commands.json` 区分自有代码和实例化供应商实现的 `vma.cpp`。链接图为 `build/vulkan_verify.map`，`imports.log` 仅含 vulkan-1、KERNEL32、msvcrt、USER32。clang-format 18.1.8 检查通过，未执行 clang-tidy。
- 单渲染线程、单窗口、单队列，调用者持有窗口、ISurface 和诊断存储。需要 EXT_swapchain_maintenance1 呈现围栏。表面丢失需重建窗口和设备。夹具只验证 Windows。未覆盖无该扩展的后端、真实 SurfaceLost、移动端或跨后端 Golden 对照。
- M2 当前实现限定 512 个存活或待回收原生对象、最多 8 张交换图、单采样单 mip 单层 2D、独立采样器和图像、普通 uniform 缓冲。未覆盖存储绑定、动态偏移、MSAA、独立混合和完整模板路径。Shader 输入为可信离线 SPIR-V。写缓冲会等待已提交工作，未测性能。
- 共享契约的编译屏障类型为 `Barrier`，`CommandBuffer::Barriers()` 不含插入索引。显式列表作为提交前导处理，后端按复制与 Pass 预扫描派生中间转换。需要任意位置的显式屏障时由共享契约补充位置。当前未更改共享代码。
- 本目录 CMake 可独立配置，父级后续可在定义 nova_rhi 后按平台加入此目录，私有依赖 VMA 和 Vulkan SDK。撤回时移除该接入即可。共享索引、独立复核和完整 TEST-003-02 留给集成负责人。
