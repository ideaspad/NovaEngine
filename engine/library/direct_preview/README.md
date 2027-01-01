# DirectPreview 源图显示

[源图边界](../../../specs/011-refactor/plan.md) · [开发直读契约](../../../specs/011-refactor/contracts/preview.md) · [公开头](public/nova/direct_preview.hpp)

Windows x64 开发宿主可单独安装 `Nova::DirectPreview`。项目按自己的读取集解码源图，传入内存中的 RGBA8。显示库不访问工程，不解析 PNG 或源资产。改普通字段或图像只需重载。交付程序继续使用 [Direct](../direct/public/nova/direct.hpp) 和已挂载的内容包，发行目录不带预览 DLL、导入库或源图访问入口。

## 多图预览的影响与迁移

[PLRACE 的源图验收](../../../specs/012-game/contracts/install.md)要求同时显示一组纹理，并在准备替换时保留原画面。现有 `Open` 使用三个图像槽，加载第四张将返回 `Capacity`。原有消费者继续使用 `Open` 和 `kMaxTextures`，保持这个行为。

需要更多图像的开发宿主改用 `OpenWithCapacity(window, width, height, textureCapacity, display)`。容量由调用方在开窗时指定，范围为 1 到 `kMaxTextureCapacity`（32）。白刷单独保留。候选、在用和等待回收的图像共用该额度。两组各 16 张图可以同时占用 32 个槽，图像字节与上传预算仍按原限制检查。越界容量返回 `Invalid`，不写入输出句柄。运行中需要更改容量时先关闭再重开。

新版开发宿主与公开头、导入库和 DLL 一起重建、核对安装清单后部署。公开结构布局、旧入口和玩家包依赖保持原状。缺少新入口的安装物不能运行新版消费者。回退时恢复整份匹配的开发安装。[独立消费验收](../../../tests/play/flow/capacity/README.md)覆盖默认三槽、明确的单槽和 32 槽、满载拒绝、旧句柄失效与回收后再上传。

## 应用 SDK 的整数缩放与迁移

PLPORT-01 仅在构建 Windows 应用 SDK 专用的预览 DLL 时传入
`-DNOVA_DIRECT_PREVIEW_APPLICATION=ON`。默认关闭，独立安装的 `Open` 和 `OpenWithCapacity`
仍要求固定窗口客户区与传入尺寸相等。开关只作用于本工程的私有实现，保留原有七个导出、公共头、
槽位限制和依赖。两种 DLL 使用不同的仓外安装前缀并分别记录摘要。

应用专用 DLL 接受两个轴按相同正整数缩小的固定客户区。绘制坐标与同步回读保持画布尺寸，
缩小呈现额外使用一张完整 RGBA8 纹理和一个复制四边形，按每格左上角采样。
[窗口宿主](../../../hosts/windows/application/window/README.md)仅在零参数实时预览中直接使用缩小的可见窗口。
受控会话按原采样参数显示。窗口尺寸或设备变化时仍须关闭并重开。

迁移时重建应用专用预览库和两档窗口适配器，按[同帧对照](../../../tests/play/flow/render/README.md)
复验，再用同源宿主重新[组装应用 SDK](../../../sdk/packaging/application/kit/README.md)。
脱仓游戏工程无须改动。新 SDK 的应用、基线和更新件分别重新构建并验证，回退时恢复成套安装。
等大客户区的独立消费测试与缩小客户区的应用像素测试分别留证。

## 安装与消费

在已配置 MSVC x64、Windows SDK、Ninja、DXC 和 Python 3.11+ 的环境执行。以下示例中 `$root` 是独立仓外目录，`$runtime` 和 `$resources` 是同版 Runtime 和 Resources 安装前缀。Resources 需关闭 World，开启 `NOVA_RESOURCES_SHIPPING_STRIP`。

```powershell
cmake -S engine/library/direct_preview -B "$root/build" -G Ninja -DCMAKE_BUILD_TYPE=Release -DNOVA_SHIPPING=ON "-DCMAKE_PREFIX_PATH=$runtime;$resources"
cmake --build "$root/build"
cmake --install "$root/build" --prefix "$root/sdk"
```

`NOVA_SHIPPING=ON` 选择已有 Direct 的裁剪后端。预览包只通过上述独立工程显式构建。构建时把同一源码树下的 Direct 静态实现、着色器、资源服务和 Runtime 私有链接到 DLL，使用相同的图形布局与编译选项。安装步骤仅导出预览包。项目只需把新前缀加入搜索路径，把 `NovaDirectPreview.dll` 部署到开发程序旁，并在项目的 CMake 中为已有的 C++20 目标加入以下两行。

```cmake
find_package(NovaDirectPreview 1.0.0 EXACT CONFIG REQUIRED)
target_link_libraries(external PRIVATE Nova::DirectPreview)
```

## 每个窗口的调用顺序

1. 在窗口所属线程用零初始化的 `Display` 调用 `Open`，传入 HWND 及实际客户区像素宽高。宿主负责消息循环。每线程同时一个固定尺寸显示。窗口保持有效直到关闭完成。设备重建、窗口更换或尺寸变更时关闭再开，重新上传所需内容。
2. 向 `Stage` 传入完整图像及非空切片，原点在左上角。像素紧排、直通 alpha，字节数必须严格等于宽 × 高 × 4。单次上传受当前 32 MiB 暂存上限及设备限制。成功后可复用输入内存。每次使用零初始化的输出句柄，成功会占用一个槽，即使使用同一图像的另一切片。
3. 用 `Draw` 提交 1 到 65,536 个按画序排列的矩形。行主序仿射矩阵将单位正方形映射到客户区，颜色为 `0xRRGGBBAA`。白刷 `kWhite` 用于纯色图元。只合并连续同纹理的记录。宿主维护非零递增的提交序号，独立于游戏步进与来源版本。返回的 `frame` 对应该序号。
4. 新视图确实呈现后再切换交互状态。仍被任一视图引用的句柄必须保留。最后一次使用之后调用 `Release`，立即撤销句柄。旧实例、已显示的新版和替换候选可以同时占用三个独立槽。白刷单独保留，禁止释放。复制句柄不增加引用。显示及纹理标识限当前加载的 DLL，不能持久化或在模块间传用。
5. `Query` 推进回收。正在等待最后一次提交完成的纹理仍占槽，`textureBytes` 含在用和待回收纹理的整图字节，不含白刷、临时顶点或驱动开销。容量不足时保留原视图，稍后重试。`Close` 也会收回尚未释放的图像，并在设备排空后关闭未挂载的资源服务。返回 `Busy` 时在原线程重试，完成前不可销毁窗口或卸载模块。

## 失败与诊断

| 结果 | 宿主处理 |
| --- | --- |
| 图像或矩形参数不合法、容量不足、旧句柄、旧序号 | 不发布候选，保留旧视图。被拒绝的绘制不修改输出回执，不消耗提交序号。 |
| `Draw` 返回 `Ok` | 提交已发生。检查回执的设备、代次、完成号、呈现和读回。不得再次提交相同序号。 |
| `present` 失败 | 保留旧业务与输入状态。窗口恢复后以新序号重画旧视图。设备丢失或提交结果无法确认时须先关闭并重建显示。 |
| `present` 成功，`readback` 失败 | 新视图已经呈现。单独记录诊断缺口，需要取证时用新序号重画，禁止再次执行业务。 |

读回是可选同步操作。传 `Pixels{}` 时返回 `Unavailable`。空指针配非零容量会拒绝整个绘制。非空缓冲区不足时，读回单独返回 `Capacity`，不向缓冲区写入，仍尝试呈现。成功时得到左上起始的紧排 RGBA8。提交输入和读回缓冲区分开传入，仅在调用期间借用。服务不做业务重放，不保存上一帧的项目数据，也不虚构资源挂载版本。
