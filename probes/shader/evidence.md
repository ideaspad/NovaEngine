# TEST-001-04 着色器工具链与验证层审计（SH-01）

> **当前范围**　P0-4 只编译 Sprite、SDF 与 RmlUi。线性采样透明边缘、图层顺序、绕序和 Z 转换反例改由 Sprite 承担，保留 26 个场景。透明边缘使用线性采样器和透明清屏，Sprite 开启 LESS 深度测试。以下为范围调整前的历史批次。旧计数、摘要和签收仅对原批次有效，当前版本尚待完整复跑。

对照 [实验记录模板](../../docs/templates/EVIDENCE.md)、[RHI §5](../../docs/rhi.md)、[验证标准 §1.1 / §2 / §2.3](../../docs/roadmap.md)、[SPEC-001](../../specs/001-m0/spec.md) 与 [M0 实施任务](../../specs/001-m0/work.md)。本记录仅覆盖 `SH-01`（登记工具链与验证层），不代表 `SH-02..SH-05` 或 `P0-4` 通过。

## 登记摘要

| 项目 | 记录内容 |
| --- | --- |
| 身份 | 日期：2026-12-15（UTC 2026-12-14T16:28:22Z）；运行号：`sh01-20261215`；执行者：`NovaLead-Graphics`；复核人：待独立复核；TASK：`TASK-001-04`（`SH-01`）；FR：`FR-001-04`；TEST：`TEST-001-04`；实验：`P0-4`；设备行：Windows 开发机（无微信真机占用）；前次记录：无（首次工具链正式审计，参照 [roadmap §1.1](../../docs/roadmap.md) 2026-12-14 快照） |
| 预登记 | 断言：① 检查 `slangc`、`spirv-cross`、`spirv-val`、`glslangValidator`/`glslc`、`vulkaninfo --summary`、`VK_LAYER_KHRONOS_validation`、Vulkan SDK 头/库/加载器及本机浏览器 WebGL2；② 任一必需项（`slangc`、`spirv-cross`、`spirv-val`、`VK_LAYER_KHRONOS_validation`）缺失时，严格模式必须返回非零退出码并逐项列出缺失，禁止报告 `PASS`；③ `--record-only` 允许退出 0 归档但仍必须保持 `status=BLOCKED`、`ready_for_sh02_to_sh05=false`；④ 非 PATH 第三方应用自带副本仅作信息登记，绝不计入就绪通过。预算/误差/Seed/步长：N/A（环境审计，未运行着色器编译或像素回读）。输入脚本：[audit_toolchain.py](audit_toolchain.py)（SHA-256 `8a80119585da44fea595000f5c8ce88361deb619d839674583a6f851a6481df6`）、[test_audit_toolchain.py](test_audit_toolchain.py)（SHA-256 `e1367f8b3add86c3ffb82e8195fb8cf80316649427a49ae337419f22b17ac037`） |
| 构建 | 父仓库基线：`tools/master` `339b0396f23a4b65b6634369a35c7524168d9f9b` + 未跟踪 `GameEngine/` 子树；无 C++ 编译产物或引擎依赖改动；工具链：Python 3.11.0（仅使用标准库，UTF-8）；输出目录固定在仓库外 `C:/AA/.temp/NovaEngine/TASK-001-04/sh01-20261215/`，脚本拒绝向仓库根内写入；无系统级安装操作 |
| 环境 | Windows 10 `10.0.19045-SP0` x64（AMD64）；Python 3.11.0；GPU：`NVIDIA GeForce RTX 2070`（vendorID `0x10de`，deviceID `0x1f02`，`PHYSICAL_DEVICE_TYPE_DISCRETE_GPU`）；NVIDIA 驱动 `621.24.0.0`（`driverInfo=621.24`）；Vulkan Instance `1.4.357`、`apiVersion=1.4.357`、`conformanceVersion=1.4.3.3`；浏览器：Google Chrome `158.0.8127.108`、Microsoft Edge `158.0.4370.61`；DPR/供电/温度/网络/微信基础库：N/A（本批未执行渲染或真机采样） |
| 证据 | 严格模式原始目录：`C:/AA/.temp/NovaEngine/TASK-001-04/sh01-20261215/`；`toolchain_audit.json` SHA-256 `d03e8ed332d5edb2c8c7b5ef05d7fd25b3bb37494b3494e4f24a2d9c3846e49d`；`vulkaninfo_summary.txt`（2,314 B）SHA-256 `c49bc10bf49822068522ec7222b32a5e76fbe8e44964623d467d9ef9cc340fac`；`commands.log`（10,496 B）SHA-256 `9232a92934040aae8bb72d095f9df9f03adc184cacc844597532c6f20e9a5d11`。`--record-only` 对照目录：`C:/AA/.temp/NovaEngine/TASK-001-04/sh01-20261215/record-only/`，`toolchain_audit.json` SHA-256 `d9b460f4962eb80c6774236d7a97f254f978d2a693d66a96b84861286386c5ee` |
| 判定 | **`SH-01` 审计交付完成（可进入 Review），工具链门禁结果：`BLOCKED`（`ready_for_sh02_to_sh05=false`，严格模式退出码 `2`）**。四项必需项全部缺失（`slangc`、`spirv-cross`、`spirv-val`、`VK_LAYER_KHRONOS_validation`）；Vulkan SDK 仅具备系统运行期加载器 `vulkan-1.dll` 而缺少开发头文件与导入库；本机 Headless Chrome/Edge 真实 GPU WebGL2 已验证可用。`SH-02..SH-05` 明确阻塞，不可在缺少干净工具链和验证层的情况下执行或声称通过 |
| 复核 | 复现命令见下文；单测 `6/6` 通过；复测条件为经技术负责人批准安装干净版 Vulkan SDK 与 Slang 后，重新运行严格模式 `audit_toolchain.py` 退出 `0` 且 `status=PASS`；责任人：`NovaLead-Graphics`；下一次运行号：`sh01-YYYYMMDD-recheck`（安装工具链后） |

## 实测命令与结果

在 `C:\AA\tools\GameEngine` 目录执行：

```powershell
python -B -m unittest discover -s probes/shader -p "test_*.py" -v
python -B probes/shader/audit_toolchain.py --output "C:/AA/.temp/NovaEngine/TASK-001-04/sh01-20261215"
python -B probes/shader/audit_toolchain.py --output "C:/AA/.temp/NovaEngine/TASK-001-04/sh01-20261215/record-only" --record-only
```

- 单元测试：`Ran 6 tests in 0.049s — OK`（覆盖全量就绪通过、缺失单个 `slangc` 阻塞、仅缺失 `VK_LAYER_KHRONOS_validation` 阻塞、部分缺失加 `--record-only` 仍保持 `BLOCKED` 且不报 `PASS`、全部缺失且无 `vulkaninfo` 阻塞、非 PATH 发现不得掩盖缺失、拒绝写入仓库目录及外部落盘校验）。
- 严格模式 `audit_toolchain.py`：退出码 **`2`**，`Status: BLOCKED (ready_for_sh02_to_sh05=False)`，逐项列出全部 4 个缺失项。
- 记录模式 `audit_toolchain.py --record-only`：退出码 **`0`**，`Status: BLOCKED (ready_for_sh02_to_sh05=False)`，同样逐项列出全部 4 个缺失项，未报告 `PASS`。

## SH-01 逐项审计结果

### 1. PATH 必需工具与可选 GLSL 450 基线工具

| 项目 | 类别 | 状态 | PATH 路径 / 版本 | 说明 |
| --- | --- | --- | --- | --- |
| `slangc` | 必需（SH-01 门禁） | **Missing** | 无 | 当前 PATH 与本机已检磁盘均未发现 |
| `spirv-cross` | 必需（SH-01 门禁） | **Missing** | 无 | 当前 PATH 缺失（RenderDoc 插件目录见下表） |
| `spirv-val` | 必需（SH-01 门禁） | **Missing** | 无 | 当前 PATH 缺失（Android NDK 目录见下表） |
| `glslangValidator` | 可选（GLSL 450 对照） | **Missing** | 无 | 当前 PATH 缺失（RenderDoc 插件目录见下表） |
| `glslc` | 可选（GLSL 450 对照） | **Missing** | 无 | 当前 PATH 缺失（Android NDK 目录见下表） |

### 2. Vulkan 运行时、实例层与 SDK 可用性

| 检查项 | 实测结果 | 备注 |
| --- | --- | --- |
| `vulkaninfo --summary` | **Present**（`C:\windows\system32\vulkaninfo.EXE`，exit `0`） | Loader 输出告警：`WARNING: [Loader Message] Code 0 : windows_read_data_files_in_registry: Registry lookup failed to get layer manifest files.`（注册表 `HKLM\SOFTWARE\Khronos\Vulkan\ExplicitLayers` 不存在） |
| Vulkan Instance Version | `1.4.357` | Instance Extensions 17 项（含 `VK_EXT_debug_utils`、`VK_KHR_surface`、`VK_KHR_win32_surface`） |
| Physical Device (`GPU0`) | `NVIDIA GeForce RTX 2070` | `apiVersion=1.4.357`、`driverVersion=621.24.0.0`（`NVIDIA` `621.24`）、`conformanceVersion=1.4.3.3`、`vendorID=0x10de`、`deviceID=0x1f02`、`PHYSICAL_DEVICE_TYPE_DISCRETE_GPU` |
| 枚举实例层（共 5 个） | `VK_LAYER_NV_optimus` (`1.4.357` v1)、`VK_LAYER_NV_present` (`1.4.357` v1)、`VK_LAYER_RENDERDOC_Capture` (`1.4.324` v46)、`VK_LAYER_VALVE_steam_fossilize` (`1.4.303` v1)、`VK_LAYER_VALVE_steam_overlay` (`1.3.207` v1) | 均为隐式层（NVIDIA / RenderDoc / Steam） |
| `VK_LAYER_KHRONOS_validation` | **Missing**（必需，SH-01 门禁失败项） | 5 个实例层中未枚举该显式验证层 |
| Vulkan SDK（头/库/加载器） | **`RuntimeLoaderOnly`** | `VULKAN_SDK`、`VK_LAYER_PATH`、`VK_ADD_LAYER_PATH` 均未设置；`C:/D:/E:/F:\VulkanSDK` 均不存在；无 `vulkan/vulkan.h`、无 `vulkan-1.lib`；仅系统运行期加载器 `C:\Windows\System32\vulkan-1.dll`（1,695,280 B，版本 `1.4.357.0`）存在 |

### 3. 本机浏览器 / Headless WebGL2 可用性

| 检查项 | 状态 | 实测详情 |
| --- | --- | --- |
| Google Chrome（`158.0.8127.108`） | **Available** | `C:\Program Files\Google\Chrome\Application\chrome.exe`，`--headless=new --dump-dom` 成功创建真实硬件 WebGL2 上下文：`WebGL 2.0 (OpenGL ES 3.0 Chromium)`、`WebGL GLSL ES 3.00`、`ANGLE (NVIDIA, NVIDIA GeForce RTX 2070 (0x00001F02) Direct3D11 vs_5_0 ps_5_0, D3D11)`、`MAX_TEXTURE_IMAGE_UNITS=16`、`MAX_COMBINED_TEXTURE_IMAGE_UNITS=32`、`MAX_UNIFORM_BUFFER_BINDINGS=24` |
| Microsoft Edge（`158.0.4370.61`） | **Available** | `C:\Program Files (x86)\Microsoft\Edge\Application\msedge.exe`，同参数实测成功创建相同 RTX 2070 ANGLE D3D11 WebGL2 上下文与相同限制值 |
| Playwright | **Missing** | Python `playwright` 包与全局 CLI 均未安装（SH-05 可直接用 Headless Chrome/Edge DevTools 协议或后续按需决定是否引入无头驱动） |

### 4. 非 PATH 磁盘检索与包管理器现状（仅信息披露，不计入通过）

按要求在不动系统环境的前提下，只读排查了 `C:`、`D:`、`E:`、`F:` 常见工具/引擎目录以及 `winget` / `scoop` / `choco`：

- **非 PATH 第三方应用自带副本**（版本零散或隶属其他商业引擎/工具，**绝不作为 SH-01 干净工具链通过依据**）：
  1. RenderDoc 插件（`C:\Program Files\RenderDoc\plugins\spirv\`）：`spirv-cross.exe`（`Git commit: vulkan-sdk-1.4.357.0-9-g9c3c8e2c`）、`glslangValidator.exe`（`11:16.5.0`），另含 `spirv-as.exe`、`spirv-dis.exe`；不含 `spirv-val.exe` 与 `slangc.exe`。
  2. Android NDK 28.2.13676358（`D:\Android\Sdk\ndk\28.2.13676358\shader-tools\windows-x86_64\`，另 27.x / 23.x 亦有旧版）：`spirv-val.exe`（`SPIRV-Tools v2022.4 ndk-r27-beta1`，较旧）、`glslc.exe`（`shaderc v2022.3 ndk-r27-beta1`，较旧）。
  3. Unreal Engine 5.7 自带第三方目录（`D:\UE_5.7\Engine\Binaries\ThirdParty\Vulkan\Win64\` 与 `D:\UE_5.7\Engine\Source\ThirdParty\Vulkan\Include\vulkan\`）：存在未向系统注册的 `VkLayer_khronos_validation.dll/.json`（`api_version=1.4.304`）与 `vulkan.h`（`VK_HEADER_VERSION 321`），无独立 Vulkan SDK 布局与导入库，且带有 UE 分发许可边界。
  4. **`slangc`**：在 PATH、常见 SDK 路径、`C:`/`D:`/`E:`/`F:` 已检工具及引擎目录下均**完全不存在**。
- **包管理器只读核查**（未执行任何安装）：
  - `winget`（`C:\Users\Administrator\AppData\Local\Microsoft\WindowsApps\winget.EXE`）、`scoop`（`scoop list` 为空）、`choco`（无 Vulkan/Slang 包）均在 PATH。
  - `winget list` 确认当前未安装 Vulkan SDK 或 Slang。
  - `winget search` 确认官方源可直接获取干净安装包：
    - `KhronosGroup.VulkanSDK`（版本 `1.4.363.0`）— 提供 Vulkan 头文件、`vulkan-1.lib`、`VK_LAYER_KHRONOS_validation` 注册、`spirv-val`、`spirv-cross`、`glslangValidator`、`glslc`（以及现代 SDK 可选携带的 `slangc` 组件）。
    - `shader-slang.slang`（版本 `2026.21`）— 提供独立版本锁定的 `slangc`。

## SH-02..SH-05 阻塞边界与恢复条件

1. **当前阻塞原因**：必需的 4 项门禁全部未就绪（`slangc` 完全缺失；`spirv-cross`、`spirv-val` 与 `VK_LAYER_KHRONOS_validation` 未经干净 Vulkan SDK 安装注册；且缺少构建 SH-05 Vulkan 1.3 真绘制探针所需的 Vulkan SDK 头文件与导入库）。
2. **明确边界**：
   - 不允许拼凑 RenderDoc + Android NDK 旧版 `spirv-val (v2022.4)` + UE 5.7 私有目录伪造通过；
   - 不允许跳过 `VK_LAYER_KHRONOS_validation` 或改用手写 GLSL 替代 Slang 来宣告 P0-4 通过（见 [RHI §5.1](../../docs/rhi.md) 与 [roadmap §2.1](../../docs/roadmap.md)）。
3. **恢复条件（需技术负责人审批后执行）**：
   - 安装干净版官方 **LunarG/Khronos Vulkan SDK**（例如 `winget install --exact --id KhronosGroup.VulkanSDK` 或官方安装器至独立目录，并注册 `VULKAN_SDK`、`PATH` 与 `VK_LAYER_KHRONOS_validation` 显式层清单）；
   - 安装锁定版本的 **Slang**（如 `winget install --exact --id shader-slang.slang` 或使用 Vulkan SDK 内附带并锁定的 `slangc`，确认 `slangc -v` 可用）；
   - 重新运行 `python -B probes/shader/audit_toolchain.py --output "C:/AA/.temp/NovaEngine/TASK-001-04/sh01-<date>-recheck"`（不加 `--record-only`），必须退出 `0`、`status=PASS`、`ready_for_sh02_to_sh05=true`、`missing_required=[]`，再解封 `SH-02..SH-05`。

## 2026-12-15 · TASK-001-04 / FR-001-04 / TEST-001-04 · SH-01 复查及 SH-02 至 SH-05

**本机 P0-4 功能实测通过，待独立复核。** 同一 RTX 2070 上，Slang 主线和手写 GLSL 450 对照分别跑完 26 个场景。每组都比对 Vulkan 离屏、WebGL2 纹理 FBO 和 WebGL2 默认帧缓冲，总计 156 张读回。任意同题的后端间、两种前端间最大通道差均为 0。对预登记理想值，SDF 与两项透明边缘过滤最大差 1，其余全部精确。上方首次 SH-01 阻塞记录保留。

### 运行身份与复测

执行者 Codex，父仓库 tools 基线 `339b0396f23a4b65b6634369a35c7524168d9f9b`，GameEngine 子树未跟踪。接手时目录已有审计脚本、审计单测、证据三份文件，仅追加本记录。参见 [PRD-005](../../docs/product/PRD.md)、[ADR-0008](../../docs/adr/0008-rhi.md)、[RHI §5.1–5.2](../../docs/rhi.md)、[UI 预乘](../../docs/ui.md) 与 [P0-4 判据](../../docs/roadmap.md)。图形主机在本批测试结束后释放，无微信设备占用。

在 GameEngine 目录使用以下 PowerShell 命令。正式结果为 `run-20261215/accept/`。复测时将 accept 换为新的空目录名，保留本次原始记录。最初单独执行的 SH-01 命令也请使用新目录以免覆盖。

```powershell
$env:VULKAN_SDK="C:\AA\.temp\NovaEngine\tools\vulkan-sdk-1.4.363.1"
$env:VK_LAYER_PATH="$env:VULKAN_SDK\Bin"
$env:PATH="$env:VK_LAYER_PATH;F:\w64devkit\bin;$env:PATH"
$out="C:\AA\.temp\NovaEngine\TASK-001-04\run-20261215"
New-Item -ItemType Directory -Path $out -Force | Out-Null
$env:TEMP=$env:TMP=$out
python -B probes/shader/audit_toolchain.py --output "C:/AA/.temp/NovaEngine/TASK-001-04/run-20261215/sh01-recheck"
python -B probes/shader/run.py --output "$out/accept"
$env:PYTHONDONTWRITEBYTECODE="1"
python scripts/check_docs.py
python -B -m unittest discover -s scripts -p "test_*.py"
python -B -m unittest discover -s probes/shader -p "test_*.py"
python -B scripts/board.py
```

- 严格复查退出 0，`status=PASS`、`ready_for_sh02_to_sh05=true`、`missing_required=[]`。独立 `sh01-recheck/toolchain_audit.json` SHA-256 为 `ae36ae3bd51d6b6c19b1ec6117f101491150a2a27f6ff301a9fd15b5de1dedde`。其中可选的 Chrome 快速探测取得硬件字符串但子进程超时（124）。[完整驱动](run.py)重新执行四项严格检查，跳过可选浏览器快速探测及非 PATH 搜索，单独启动隔离配置的 Chrome 真绘制，两次均退出 0。
- 完整驱动退出 0。文档检查退出 0，scripts 回归 43/43，shader 回归 12/12，均退出 0。新增 [test_pipeline.py](test_pipeline.py) 覆盖跨阶段冲突、首个字段偏差、输入范围、哨兵、裁剪深度、像素容差和首差坐标。
- Windows 10 19045 AMD64，Python 3.11.0，MinGW GCC 15.1.0。Vulkan SDK 1.4.363.1，实例 1.4.363，设备 Vulkan 1.4.357，申请 API 1.3，Khronos validation 1.4.363 v1。NVIDIA GeForce RTX 2070，10de:1f02，驱动 621.24。Chrome 158.0.8127.108，headless=new，WebGL 2.0 / ESSL 300，ANGLE NVIDIA RTX 2070 Direct3D11 vs_5_0 ps_5_0，DPR 1。功耗、网络、温度、帧耗时与内存未采样，本次为固定功能样例，无随机输入或模拟步长。
- SDK 内 slangc `2026.17-25-gc7954ebd1`，SPIRV-Cross `vulkan-sdk-1.4.363.0`，SPIRV-Tools `v2026.4-0-gef96ed76`，glslangValidator `11:16.6.0`。未使用独立 Slang 2026.24。未修改工具源码。二进制版本和 SHA-256 分别见 `accept/sh01-recheck/toolchain_audit.json`、`accept/inputs.json`。

### SH-02 / SH-03 / SH-04

[固定输入](fixtures.py)与 [Slang 公共入口](shaders/common.slang) 共享一份主机布局。Sprite 用点采样，SDF 在距离场上做 smoothstep，RmlUi 以覆盖率乘预乘颜色四通道。各自同名 .frag 与 [公共顶点](shaders/common.vert)、[公共片元](shaders/common.glsl) 构成独立手写 GLSL 450 对照。

以下为 Sprite 主线的一组命令，文件名按各域替换，工作目录为 accept/slang，$src 为仓库内 probes/shader/shaders 绝对路径。完整逐条命令、退出码、编译器输出保存在 `accept/{slang,glsl450}/commands.log`。GLSL 对照用 glslangValidator -V --target-env vulkan1.3 编译。正常 16 个与反例 3 个 SPIR-V 模块全部通过 spirv-val，生成代码无手工修补。

```powershell
slangc "$src/sprite.slang" -entry vertexMain -stage vertex -target spirv -profile spirv_1_5 -matrix-layout-column-major -O1 -o sprite.vert.spv
slangc "$src/sprite.slang" -entry fragmentMain -stage fragment -target spirv -profile spirv_1_5 -matrix-layout-column-major -O1 -o sprite.frag.spv
spirv-val --target-env vulkan1.3 sprite.vert.spv
spirv-val --target-env vulkan1.3 sprite.frag.spv
spirv-cross sprite.vert.spv --reflect --output sprite.vert.json
spirv-cross sprite.frag.spv --reflect --output sprite.frag.json
spirv-cross sprite.frag.spv --es --version 300 --output sprite.frag.es
spirv-cross sprite.vert.spv --es --version 300 --rename-interface-variable in 1 attrUvMode --rename-interface-variable in 2 attrColor --rename-interface-variable out 0 v_uvMode --rename-interface-variable out 1 v_color --fixup-clipspace --flip-vert-y --output sprite.fbo.es
```

| 四类共用契约 | Slang | 手写 GLSL 450 | 主机与 WebGL2 链接后实测 |
| --- | --- | --- | --- |
| 顶点位置、UV 与模式、颜色 | location 0/1/2，vec4/vec3/vec4 | 相同 | 主机偏移 0/16/28 B，步长 44 B，Vulkan 静态断言，WebGL2 三项活跃 |
| set 0 binding 0 | Frame_std140，M 标签 row-major，tint.data[2] | Frame，M 标签 column-major，tint[2] | 绑定点 0，96 B，M/tint[0]/tint[1] 偏移 0/64/80，矩阵与数组步长均 16 B |
| set 0 binding 1 + 2 | atlas + pointFilter | 相同 | SPIRV_Cross_CombinedatlaspointFilter → 单元 0 |
| set 0 binding 1 + 3 | atlas + linearFilter | 相同 | SPIRV_Cross_CombinedatlaslinearFilter → 单元 1 |

[反射校验](reflection.py)用 SDK C API 构建 combined image samplers，读取原始 image、sampler、combined ID 及 set/binding。按声明顺序统一标识符后逐词比较库和 CLI 片元输出，记录各域 `*.BackendBindingRemap.json`，由 [WebGL2 程序](webgl.js) 绑定并查询活跃变量。顶点偏移来自主机契约，SPIR-V 验证 location 与类型。两种矩阵标签对应不同的运算顺序，主机均按列写入。非对称矩阵乘 (1,2,0.5,1) 命中 tint[1]=(7,4,0.5,1) 输出绿色。Vulkan 最小对齐 64 B、动态步长 128 B，WebGL2 步长 256 B。偏移置零或上传转置矩阵均变红。

- [槽位冲突](shaders/conflict.slang) 编译退出 0 并给出 E39001，反射检查拒绝 `set=0 binding=1 conflict: badAtlas and badFilter`。
- 真实编译 `-DLAYOUT_DRIFT=1` 在 M 后多插一个 float4，首差为 `tint.offset: expected 64, got 80`，保留 drift.vert.spv 和反射。
- [不支持的采样](shaders/unsupported.slang) 通过 SPIR-V 验证，转译退出 1，`textureGather requires ESSL 310`。三项预期拒绝均由驱动断言，见 `slang/negative.json`。
- 首次整链 `trial1/` 退出 1。Slang 顶点输入与片元输入同名，Cross 将顶点输出改为 v_uvMode_1、v_color_1，接口检查在 sprite.fbo.es 处拒绝。仅调整转译参数为顶点属性另命名，`trial2/` 完整重跑通过。最终 `accept/` 增加真实布局编译反例并以 1 像素视口验证缩小过滤，重新从源码跑全量。

### SH-05 实测

[Vulkan 探针](vulkan.cpp)为单独 C++20 可执行程序，私有 Vulkan C API，启用 dynamic rendering、VK_LAYER_KHRONOS_validation 与 VK_EXT_debug_utils，负高视口、CCW、背面剔除，D32。每次提交等队列完成后读取一致性映射，复用资源。WebGL2 用 DEPTH_COMPONENT24 纹理 FBO 配套深度缓冲，另测默认目标。两个顶点变体各修正 Z 一次，纹理 FBO 翻 Y 一次、CW、直接读取。默认目标保留 Y、CCW、反转读回行序。每帧交替绘制两类目标。所有 16 次 WebGL2 链接及着色器日志均为空。

| 用例 | 预期 RGBA8 | Vulkan / Chrome FBO / Chrome 默认目标实测 | 两种前端最大差 |
| --- | --- | --- | --- |
| Sprite 四角、离屏再采样 | 左上红、右上绿、左下蓝、右下黄 | 三者四角均 (255,0,0,255)、(0,255,0,255)、(0,0,255,255)、(255,255,0,255) | 0 |
| SDF 半覆盖 | (128,128,128,128) ±1 | 三者均 (127,127,127,127) | 0 |
| RmlUi 红覆蓝、透明目标再合成 | (128,0,127,255) ±1 | 三者均 (128,0,127,255)，另加 R8 字形均 (64,0,191,255) | 0 |
| 深度夹具两种提交顺序及清深 0.375 | 近绿 (0,255,0,255) | 三者均为绿，远层单绘为红，正面中心绿、交换绕序黑 | 0 |

其他断言按全图比较，纯色和覆盖集合精确，插值与混合最大容差每通道 1，超差像素允许数 0。65×37 和改高 65×43 非零视口，裁剪 (7,3,11,5) 均仅 55 个白点，默认目标原生 y 分别 29 和 35。黑白 2×1 在 (0.375,0.5) 返回 (0,64,0,255)，交换采样器变 (64,0,0,255)。预乘透明边缘放大及缩小时中心 (127,0,0,127)，无绿渗漏。额外翻 V 使上下颠倒，重复预乘变 (64,0,127,255)。深度夹具以 LESS 写深度，w=2、z=0.5/1.5。用错误裁剪输入等效注入遗漏和重复 Z 转换，清 0.375 时均变黑。各反例还要与对应正例超出容差。

正常主线与对照进程分别报告 `frames=26 unexpected=0 injected=0`。独立运行 `vk.exe --inject`，回调捕获且阻止零长缓冲区创建，退出 0。原始日志在 `accept/commands.log`。

```text
injection vkCreateBuffer(): pCreateInfo->size is zero.
The Vulkan spec states: size must be greater than 0 (https://docs.vulkan.org/spec/latest/chapters/resources.html#VUID-VkBufferCreateInfo-size-00912)
unexpected=0 injected=1
```

构建在 accept 下用 `g++ -std=c++20 -Wall -Wextra -Werror -fno-rtti -fno-exceptions -O2 -MD -MF vk.d -I"$env:VULKAN_SDK/Include" "$src/../vulkan.cpp" "$env:VULKAN_SDK/Lib/vulkan-1.lib" -Wl,-Map=vk.map -o vk.exe`。无公共头或引擎链接改动。传递头见 vk.d，标准 C 头经 MinGW 的 cstdlib 转发，未引入 STL 容器。链接图 vk.map，objdump -p 仅见 vulkan-1.dll、KERNEL32.dll、msvcrt.dll，nm -C 未见 std:: 符号。工具 DLL 内部实现属第三方。未运行 clang-tidy。

### 证据定位与范围

- `accept/inputs.json` 保存源码、include、工具散列和宏，SHA-256 `538c0f02135b3cacb14bf33ee5d75d8c7fbd537a3379a7c075085faf91254801`。每次新目录构建，未复用旧产物。输入散列与交付文件复查一致。
- `accept/manifest.json` SHA-256 `01b9e5309f757616190426c7f9fdbbe76ae8fcedcf892ea4c8b77be3c9928083`，374 项散列复查一致。浏览器用户配置目录不属于交付清单。两组子目录均有 cases.json、原始字节、逐帧 *.vk.rgba、*.fbo.rgba、*.direct.rgba、*.expected.rgba、*.diff.rgba、webgl.json 和 comparison.json。vk 文件按 cases.json 的零基序号，其他图按用例名。
- `slang/comparison.json` SHA-256 `37039bb1db77ce642d7a78210e07d7e4e9265c5a8293f630fc58d44de2a2731a`，`glsl450/comparison.json` SHA-256 `220f5a03094dc9dfc41a3dc393c46309f8e13ca142b0c8b1ebf1216776da2957`。
- 结论限本机、上述工具和四类最小样例。未覆盖微信、移动设备、其他 GPU、正式引擎管线、RmlUi 库集成或性能预算。任务表与决策状态由集成负责人在独立复核后处理。

## 2026-12-15 独立复核签收（PASS）

由集成负责人（独立于实现者 Codex）在全新隔离目录 `C:/AA/.temp/NovaEngine/TASK-001-04/review-20261215/` 完成独立复测，结论：**PASS**。

- **独立重跑命令与结果**：
  - `python -B -m unittest discover -s probes/shader -p "test_*.py" -v` -> 12/12 通过（exit 0）。
  - `python scripts/check_docs.py` -> OK（零 ADR-0012 STL 违规，exit 0）。
  - `python -B probes/shader/audit_toolchain.py --output "C:/AA/.temp/NovaEngine/TASK-001-04/review-20261215/sh01-audit"` -> `Status: PASS (ready_for_sh02_to_sh05=True)`，SHA-256 `4a26eff40ce20db2c0be0a3f0b294b119d44d70f54eaf10d18f69e04400f6b2e`（exit 0）。
  - `python -B probes/shader/run.py --output "C:/AA/.temp/NovaEngine/TASK-001-04/review-20261215/recheck"` -> Slang 与 GLSL 450 两条全链路在 RTX 2070 Vulkan 1.3（`frames=26 unexpected=0 injected=0` + 错误注入命中 `VUID-VkBufferCreateInfo-size-00912`）与 Chrome Headless WebGL2 全部一致，`PASS`（exit 0）。
- 准予签收 `TASK-001-04`（`SH-01..SH-05`）为 **Done**。移动端、微信小游戏、其他 GPU 与正式 RHI 管线按上文保留未覆盖范围。

## 2026-12-20 RTX 3060 Ti 独立复验

本次复核 TASK-001-04 的 SH-01 至 SH-05。依据 [FR-001-04](../../specs/001-m0/spec.md) 和 [RHI §5.1–5.2](../../docs/rhi.md)，在第二台主机上对照 Vulkan、WebGL2 和原参考图。RTX 2070 仍是默认档。新档需显式选择，两台设备的证据分开记录。

在装有 Vulkan 加载器、Khronos 验证层、Chrome 和 w64devkit 的 Windows x64 主机上，将 `VULKAN_SDK` 指向带有头文件、导入库和着色器工具的 SDK，确保该 SDK 的 Bin 和 w64devkit 的 bin 位于本次进程的 PATH 前部。为两条命令分别指定新的仓外空目录。以下为本次在隔离副本根目录执行的入口，使用相同的四个改动文件及原来的全部着色器输入。

```powershell
python -B probes/shader/run.py --device-profile rtx3060ti --output F:/NovaChecks/high20/build/graphics/gpu-p1-a1/local
python -B probes/shader/run.py --output F:/NovaChecks/high20/build/graphics/gpu-p1-a2/default
```

- **显式档通过**。Windows 10 19045，NVIDIA GeForce RTX 3060 Ti 独显，PCI `10de:24c9`，驱动 560.94，Vulkan 设备 API 1.3.280，申请 1.3，Khronos 验证层 1.4.363。Chrome 159.0.8154.110 使用 ANGLE Direct3D 11 和同一型号及设备 ID。w64devkit 2.3.0 提供 GCC 15.1.0，Vulkan SDK 1.4.363.1 提供 Slang 2026.17。注入错误命中 `VUID-VkBufferCreateInfo-size-00912`。正常绘制未产生验证告警或错误。
- **像素复核**。Slang、手写 GLSL 450 路线各运行 26 帧。逐帧重读 Vulkan、WebGL2 FBO、画布与参考图。两条路线相同输出之间、各路线的 Vulkan 与 WebGL2 之间，最大通道差均为 0。对参考图最大通道差为 1，各帧均满足原容差。保留槽位冲突、布局漂移、不支持的采样负例。355 项清单哈希复核一致，`manifest.json` SHA-256 为 `7c4dbc6e6c8eb101c5be4eacfdfe9f3f23b2a083a3cc388068aea1710f68f209`。
- **默认档按预期拒绝**。同一 RTX 3060 Ti 不传选项时，工具链审核通过，Vulkan 设备选择报 `FAIL RTX 2070 with Vulkan 1.3`，进程退出 1。没有改写 12 月 15 日的 RTX 2070 结果。Python 测试 13/13 通过，额外在 CPU 上核对两种设备过滤逻辑，覆盖错卡、错误 PCI ID、软件渲染、错误 API 版本和未知档位。
- **证据范围**。仓外 `F:/NovaChecks/high20/build/graphics/` 下的 `p1/inventory.json`、`gpu-p1-a1/readback.json` 及 `gpu-p1-a2/default.log` 分别保留源文件摘要、读回复核和默认拒绝。仅证明该机的独立探针，不外推到其他设备、正式 RHI 管线、性能预算或发布审批。
