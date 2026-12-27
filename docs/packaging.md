# 多平台游戏导出、裁剪配置、Shader 变体治理与扩展边界（Packaging & Export）

> **[ADR-0033](adr/0033-engine-library.md) 后续开发**　[开放工程与构建](architecture/target/project.md)定义目标契约。保留按目标裁剪、包验证和安全规则。分开记录 BuildId 与 ContentRevision。旧默认脚本、固定字段及模板选项只描述旧制品，真机要求见[分端交付](architecture/target/platforms.md)。

> [方案评审稿](./design-review.md) · **所属总纲**：[architecture.md](./architecture.md) · **全平台 PAL**：[platform.md](./platform.md) · **资产与 Bundle**：[asset.md](./asset.md) · **RHI & Shader**：[rhi.md](./rhi.md)<br>
> 领域 25 的现行范围见 [ADR-0020](adr/0020-core-scope.md) 与 [ADR-0024](adr/0024-four-platform-delivery.md)（取代 [ADR-0021](adr/0021-drop-native-windows.md)）。现行正式游戏交付与开发验证目标为 **Windows、Android、iOS、Web（WASM + WebGL2，覆盖桌面与移动浏览器）四平台**；小游戏平台（微信、抖音）、鸿蒙（HarmonyOS NEXT / `ohos`）与领域 17 自研动画不纳入当前支持范围。Web 使用 `--compile-native`。原生平台分两步生成静态输入并调用对应工具链。签名清单、可执行文件、系统签发和真机验收分别核对。
>
> 构建应能离线完成。运行时仅链接必要的加载与桥接模块，导出器保留在工具侧。商业能力通过独立的版本化扩展提供。各渠道须按目标 SDK 和地区分别核验发行许可。

---

## 1. 四平台导出目标与当前代码状态

[导出器](../tools/project_builder/nova_build.py) 默认只生成模板、内容和清单；显式传入 `--compile-native` 用于触发真实可执行制品编译。按 [ADR-0024](adr/0024-four-platform-delivery.md)，`web`、`windows`、`android`、`ios` 为现行正式交付与开发验证目标（鸿蒙 `ohos` 不在当前支持范围），下表诚实区分目标定位与当前工具链代码实际支持状态：

| 目标 | 定位（ADR-0024） | 当前代码模板内容 | 当前 `--compile-native` 实际行为与待办 |
| --- | --- | --- | --- |
| `web` | 正式交付与开发验证 | HTML、JS、响应头配置与 WASM 元数据 | 已接通：编译 WebGL2 WASM 与胶水，先在 Node 冒烟 |
| `windows` | 正式交付与开发验证 | Win32、DXGI 和 D3D12，x64 | 用独立构建入口链接 EXE，系统签发及设备诊断单列 |
| `android` | 正式交付与开发验证 | GLES3 或 Vulkan，arm64-v8a | 独立构建 JNI 库，再用 Gradle 生成 APK 和 AAB，分别核对签名与安装 |
| `ios` | 正式交付与开发验证 | UIKit、CoreText 与 Metal | 需要 macOS、Xcode 和 iPhoneOS SDK 完成 Metal 库、Archive、签发与真机安装 |
| `macos` | 扩展候选（非现行四目标） | 候选模板骨架 | 拒绝编译 |
| `ohos` | **已删支持（ADR-0024/0027 Superseded）** | `templates/ohos/` 已删除 | 显式拒载（`retired_target_adr0020`），保留旧目录不变 |
| `headless` | 辅助无头验证 | 本地清单读取检查的 CMake 与 C++ 源码 | 拒绝编译 |

[构建流程](../tools/project_builder/nova_builder/pipeline.py) 对 Web 默认采用 `runtime-2d`。命令行 `--runtime-mode` 和项目 `runtimeMode` 分别校验，任一处声明 `static` 或 `full-2d` 都会以 `retired_runtime_mode` 拒载。迁移时改用 `runtime-2d`，由工程提供布局、样式与玩法资源。`release-2d-web-static` 和 `release-2d-web-source` 仍是可选的构建 Profile。历史参数 `release-2d-minigame-static`、`release-2d-minigame-source` 及 `minigame_wx`、`minigame_tt` 继续按 [ADR-0020](adr/0020-core-scope.md) 拒载。[导出模式测试](../tests/export/test_delivery_modes.py)保留退役组合的拒载检查。

**图形档。** 按 [ADR-0026](adr/0026-native-graphics.md) 与 [RFC-0014 §2.1](rfc/0014-native-graphics.md) 沿用 `--target`、`--profile`，新增 `--backend`。Android 必须显式指定 `GLES3` 或 `Vulkan`，两档各自构建和签发。按 [ADR-0028](adr/0028-android-vulkan11.md)，Vulkan 同一制品应覆盖 1.1 基础路径与具备完整能力的 1.3 增强路径，两条路径分别实测。Web、Windows、iOS 省略时分别使用唯一后端 `WebGL2`、`D3D12`、`Metal`（Windows 传入 `Vulkan` 等非表列值必须拒绝）。目标、Profile、工程声明与后端不一致就拒绝。五档文件定位见 [Shader 制品 §1](architecture/SHADER_PACKAGE.md)。

### 1.1 原生静态候选

用 `nova_build.py export` 指定 `--project`、`--out`、`--target`、`--backend`、`--profile`、`--runtime-mode runtime-2d` 和独立的新目录 `--native-package-dir`。Windows 选 `release-2d-windows-static`，Android 与 iOS 选 `release-2d-mobile`。以 `--signing-key` 引用受控签名文件。清单中的 `nativePackageSha256` 绑定生成件索引。编译器、生成源码、原始备份和私钥均不得随游戏分发。

- [原生候选构建器](../tools/project_builder/build_native.py) 支持 Windows 和 Android。传入 `--package` 指向导出目录，复用 `--native-package-dir`，以 `--trusted-public-key` 指定独立信任的 Ed25519 公钥十六进制，指定 `--dascript`、`--rmlui` 和全新仓外 `--output`。Windows 在 MSVC x64 开发环境中运行。Android 还需 `--ndk`，Vulkan 另需 `--vma` 指向头文件目录。`--check-only` 只校验输入。构建成功的 `native_build.json` 记录架构核验后的二进制摘要。
- iOS 按 [ADR-0031](adr/0031-ios-metal-baseline.md) 从 Xcode 27 起，arm64 基线包部署到 iOS / iPadOS 15.0，基础 MSL 2.4。分别校验 Xcode 产品版本、精确 build 和 iPhoneOS SDK。锁清单、目标三元组、编译及链接参数、预热清单、NVSH v2、真实 MTLB、应用 Info.plist 与 Mach-O 的部署目标须一致。低于 15.0、错平台或版本不符时拒绝，不发布半成品。按 [N03 计划](../specs/metal-plan.md)补齐检查，按 [iOS 运行壳说明](../shells/ios/README.md) 在 Mac 上签发与验证。
- 受控导出另以 `--toolchain-lock`、`--toolchain-sha256`、`--toolchain-inventory` 传入已复核的工具链锁、批准摘要和实装清单。缺锁的开发候选保留 `unlocked_candidate` 标记。即使内容验签通过，仍需独立核验编译环境、平台签发、真机运行及发布条件。

**原生锁与交接。** Windows 与 Android 的已锁导出必须将同一组三个参数传给 `build_native.py`。不允许省略其中一项，也不能给未锁包事后补锁。源树或依赖更新后，应重新核对并批准锁，从导出开始重建。受控构建使用锁内 `cmake`、`ninja`、编译器和链接器绝对位置，核对 `dascript`、`rmlui` 源树。Android 另登记 `tools.clangxx`、`sdk.components.android.toolchain.cmake`。Vulkan 的 `dependencies.vma` 指向 `vk_mem_alloc.h`。Windows 使用 `cl` 和 `link`。清理外部编译选项覆盖后再运行。构建器在配置前、配置后及编译后重新测量锁内输入，并核对 CMake 缓存中的工具与指定参数。命令、源树、缓存、编译数据库和二进制摘要随 `native_build.json` 交接。候选模式的 `releaseApproved` 始终为假。锁只覆盖登记的文件与参数，操作系统、驱动、平台签发和安装后的运行仍须独立复核。

Android 的已锁导出或启用官方 Spine 的导出还需向 `shells/android/package_game.py` 传入 `--native-build` 指向上述回执。打包记录 `audit.json` 的 `binarySha256` 对应编译输出，`shellSha256` 对应去符号后最终进入 APK 的库。按包名核对 `archives` 中的 APK 摘要。iOS 使用独立的 Mac 验证路径。

Android 的 Activity、JNI 桥、打包器须来自同一快照。输入法使用 `textGeneration`、`textCaret`、`editOperation` 三个方法。保留旧 `editing`、`text` 或布尔返回的 `attach` 时，从相同快照重新导出、编译和打包。打包器同时核对 Java 方法签名和最终动态库导出的符号。

**表现接入。** 编译及原生生成输入必须显式给出符合 `[A-Za-z0-9_-]{1,47}` 的 `gameId`。Android 和 iOS 在 `native::Ready` 中装配内嵌目录、有效载荷和项目材质，并传递 Spine、Compute 与 `Auto`、`CpuOnly`、`ForceGpu` 选路。Windows 在 Ready 之后独立核对外部清单并装配。启用能力与通过验收分开记录。工程及导出摘要的 `liveComputeHardwareVerified`、`claimOfficialVendorV15Pass` 只能为假，旧工程删除 `hardwareCaptureSha256` 及自报的通过声明并重新导出。

原生生成器在 `native::Prepare` 填充只读的 `ProjectConfig.initialProjectTextures`。初始化期间借用嵌入的 PNG，运行时在脚本首次 `on_reset` 前解码并注册，`native::Ready` 不重复上传。图集清单最多 64 张纹理，纹理 ID 非零且唯一，宽高均为 1 至 4096，单张 PNG 上限 32 MiB。缺图、尺寸不符或解码失败应修复源资源，禁止跳过检查。该字段改变了配置布局，旧导出须重新生成，应用壳、运行时和 RHI 一并从同代源码重编。

图集清单由 `runtime2d.atlasManifestJson` 指向。每张纹理可提供 `tiles`，例如 `[{"index":7,"x":24,"y":0,"w":40,"h":32}]`。省略或使用空数组时按整图处理。每页最多 4096 项，按唯一的 32 位无符号索引查找，矩形以左上角为原点。归一化端点须与像素矩形吻合。[导出器](../tools/project_builder/nova_builder/atlas_tiles.py)逐项校验。Wave 10（`0ed53cd`）在 [atlas_tiles.py](../tools/project_builder/nova_builder/atlas_tiles.py) 扩展支持切片可选 `nineSlice`（`validate_nine_slice` 校验四边距非负且不超切片宽高）与 `flipbook`（`validate_flipbook` 校验 `cols`/`rows`/`frameCount`/`fps`/`loop`）元数据校验与规范化（`normalize_atlas_entry`，保持 `parse_atlas_tiles` 兼容），并同步在 [action_map.py](../tools/project_builder/nova_builder/action_map.py) 支持 Wave 9 输入 `profiles`/`analogCalibration`/`combos` 失败关闭校验与编译（回归见 [test_action_map.py](../tools/project_builder/test_action_map.py)）；Wave 11（`069edf8`）进一步在 `starter-2d` 脚手架默认生成 `input/actions.json` 与含 `flipbook`/`nineSlice` 的 `assets/atlas.json`，并在 `run_project_check` 接入带行号定位的校验（[test_e2e_scaffold_game.py](../tools/project_builder/test_e2e_scaffold_game.py)，`project_builder` 套件 **266/266** 通过）。请同时更新 Web 页面、宿主、WASM 和内容。原生的 `InitialProjectTexturePng` 增加了借用的切片表，须用同一版头文件重建。详见[重导与兼容说明](./rfc/0019-runtime-transactions.md#项目-png-图集索引)。

首次重置也可以打开项目窗口。`ProjectConfig.initialProjectUiFiles` 同步提供嵌入的 RML 和 RCSS。使用 UTF-8、以正斜杠分隔的项目相对路径，路径最多 127 字节，扩展名为 `.rml` 或 `.rcss`。文件内容须为非空 UTF-8 且不含 NUL。旧模板在 `Ready` 中注册界面文件，首次重置可能报告样式表缺失。迁移时将模板和运行时一同更新。

**语言表和回退。** 项目的 `locales` 将规范语言标签映射到 `requiredProjectFiles` 中的 CSV 文件。标签使用小写的两至三字母语言、可选的首字母大写四字母脚本、可选的大写两字母或三位数字地区，如 `zh-Hant`、`de-DE`。三种固定覆盖和扩展表合计最多 16 张，每张不超过 16 MiB。Nano AOT 将全部语言表的键取并集，每个键按最长翻译预留空间，最多 256 个不同键。

可用 `runtime2d.localeFallbackGraphJson` 指向已登记的 JSON 依赖。文件使用 `schemaVersion=1`，`locales` 必须与导出器解析的标签和路径完全一致，`defaultLocale` 必须存在。`fallbackEdges` 是按优先顺序排列的 `{"from":"zh-Hant","to":"zh-Hans"}` 对象数组。每个节点最多八条出边，单个起点所有可达语言含自身至多九种。未登记的端点、重复边和环均拒绝。非空图完整替换默认规则。未提供图或数组为空时，Web 和原生均由运行时建立项目默认链。

显式 `runtime2d.initialLocale` 优先，否则选图内 `defaultLocale`，无图则沿用 `zh-Hans`。有语言表时必须登记所选语言。无表应用可使用空根表。导出器生成的 `runtime2d.localeFallbacks` 随启动清单交付，勿在源项目中手填该字段。

**Spine 准入。** 原生运行包中 `presentationProfile.spine.required` 或 `officialVendorAdmitted` 任一为真时，必须显式启用 Spine 并提供非空目录。三端都将该条件传给挂载选项 `requireOfficialSpineVendor`，由运行时检查实际官方桥。纯模板可留给接入方继续配置，只有经实际装配、播放及独立验收的包才能作为 V15 证据。

Windows 与 Android 的官方包须同时有签名的 `officialVendorAdmitted=true`、`OfficialSpineCpp42` 模式、4.2.x 版本和 Spine 许可声明。向 `build_native.py` 传 `--spine-vendor-dir` 指向与 [P03 准入](../engine/extension/spine/private/spine_vendor_42_admission.hpp) 相符的完整仓库根。保持上游字节原样，关闭检出时的换行转换。构建器在配置前后和编译后校验 `LICENSE`、`spine-cpp/spine-cpp` 源树及实际配置的目录和开关，生成回执记录提交号、源码与许可摘要。未声明官方准入的包不接受供应商目录，编译默认关闭 Spine。

启用官方 Spine 且交付原生目录时，三种原生目标统一按工具链锁复核厂商检出。iOS 归档根据签名清单显式设置 `NOVA_ENABLE_SPINE` 和 `NOVA_SPINE_VENDOR_DIR`，关闭时清空路径。启用时从实装清单取目录，配置、归档和导出后各复核一次。旧归档需重新构建并按 [iOS 归档说明](../shells/ios/README.md#官方骨架扩展)复核。

WebGL2 的解释执行和 Nano AOT 档用 `nova_build.py export --target web --compile-native`。启用官方实现时增加 `--spine-vendor-dir` 和既有的签名参数。必需或已准入均须满足上文的官方声明、4.2.x 版本、许可证和 P03 输入校验。若配置了工具链锁，实装清单必须指向同一已验证检出。编译的官方包在签名清单的 `webSpineVendor` 中记录提交、源码和许可摘要。只交付编译产物，不复制本地检出。关闭档传入供应商目录、纯模板传入目录、要求官方实现却缺少准入或真实链接证据都会失败。旧版带官方声明的 Web 编译包需同版重导，旧模板可保留为配置参考。挂载成功不等于独立 V15 验收。

受控导出的实装清单还要登记 `dependencies.spine-cpp`。其 `path` 指向上述根下的 `spine-cpp/spine-cpp`，`origin` 填上游来源，`version` 填 `0cc0803ea7003a51a1939b87262c8bedb4986494`。由锁工具测量目录，独立复核后重导。开发候选的官方源码核对不代表整套工具链获批，也不能代替产品许可审查。

**P24 同制品硬件回读。** [复核入口](../tests/presentation/P24/verify.py) 的 `--v01-evidence` 单独使用时只检查 V01 记录。独立 D3D12 专项目标单列结果。复核正式游戏帧时，同时传入 `--v01-archive` 指向帧回执、`--v01-reviewed-sha256` 指向独立复核人事先确认的回执原始字节摘要、`--v01-game-manifest` 指向已签名的最终清单。复核人与采集方分离。摘要不得从本次待检材料自行推导后作为批准输入。

| 回执或附件 | 核对内容 |
| --- | --- |
| 帧回执 | `schemaVersion=1`、`scope=runtime-2d-game`、`gameId`、`toolchainLockSha256`，另附下列文件摘要和帧身份 |
| `n04.json`、`native_build.json`、`game.bin` | 对应 `n04Sha256`、`nativeBuildSha256`、`binarySha256`。按 N04 目标公钥摘要复核签名和 `manifestSha256`。Android 的 `game.bin` 对应已去符号库，另附 `audit.json`、实际 APK 及 `androidAuditSha256`、`apk`、`apkSha256` |
| V01 记录与 `frame.json` | 对应 `hardwareCaptureSha256` 和 `frameSha256`。帧回执与这两份记录共享 `revision`（编译输入源树 SHA-256）、`batch_id`、`device`、`driver`、`worldPlayDeviceGeneration`、`resourceId`、`buildId`、`manifestSha256`、`binarySha256`、`target`、`backend`、`frame`、`submitId`、`stateSha256`、`pixelsSha256` |
| `state.bin`、`pixels.rgba` | 非空状态与实际 RGBA 回读，尺寸取 `frame.json` 的 `width` 和 `height`。同一资源的 `events` 列表按 `op` 记录 `dispatch`、`storageBarrier`、`drawInstanced` 或 `drawIndexedIndirect`，每项携带 `resourceId` |

缺少同制品回执时保持未验。提交不完整、跨批次、重封装错配或回读缺失均失败。通过只限该帧和制品，不能替代完整游戏画面评估、N04 或发布审批。格式定义与反例见[回读工具](../tools/project_builder/nova_builder/hardware_evidence.py)和[合成测试](../tools/project_builder/test_hardware_evidence.py)。

生成目录与项目源码分开维护。模板定制通过 `--overlay` 指向允许覆盖的文件，手工修改应保留在源工程中，成功发布时交付目录会被替换。

---

## 2. `FeatureProfile` 平台编译裁剪矩阵与依赖解析

[Profile 与平台策略](../tools/project_builder/nova_builder/profiles.py) 约束目标、模块、程序表示和来源。清单中的 `capabilityTableScope=profile_policy` 表明 `capabilityTable` 描述策略允许或要求的能力。下表列的是策略目标。是否编入、是否裁除要查实际二进制和链接图，是否执行要看同一制品的运行记录。

| `FeatureProfile` 预设 | 计划启用 | 计划裁除 |
| :--- | :--- | :--- |
| **`dev-desktop`** | 全部核心 + `daScript` 解释器 + `RmlUi` + 对应目标后端 + DebugDraw + `AI Probe` + Validation（现行 `supportedTargets`: `macos`, `web`） | — |
| **`release-2d-web-static`** | Kernel + Scene + `daScript` (`Standalone AOT` + Nano) + `Graphics2D` + `VFX` + `RmlUi`(无FreeType) + WebGL2 | D3D12/Vulkan/Metal、DebugDraw、Validation、AI Probe、编译器前端、解释器、JIT |
| **`release-2d-web-source`** | 与静态档共用 2D 功能，保留前端/解释器与允许的宿主绑定，仅限 `target=web` | D3D12/Vulkan/Metal、DebugDraw、Validation、AI Probe、JIT |
| **`release-2d-windows-static`** | Windows x64、静态 AOT、二维核心、Direct3D 12（`rhi_d3d12`） | 沿用移动发布档裁剪项，裁除 Vulkan/Metal/WebGL2 等其余后端及 D3D12 Debug Layer/PIX/DRED |
| **`experiment-2d-serialized`** | 共用源码档宿主绑定，由目标匹配的 Program 恢复并 simulate（仅限 `target=web`） | 排除 Probe、DebugDraw、Validation、JIT；能否裁除前端以依赖分析和链接图实测 |
| **`release-2d-mobile`** | 核心、二维渲染、CPU 特效、固定步时钟、RmlUi、daScript AOT、目标原生后端（`android` / `ios` / `macos`） | DebugDraw、Probe、Validation、JIT、前端、WebGL2、D3D12、模拟 SDK |
| **`headless`** | 本地离线，保留 Kernel、Scene、资产、打包运行库、固定步时钟与静态脚本档 | RHI、Renderer、UI、视觉特效、窗口壳与开发工具 |

**从清单核对本次交付**

CLI 成功返回的 JSON 与 `build-manifest.json` 共用 `delivery` 和 `smokeResult`。先读 `delivery`，再核对清单中入口文件的相对路径、实际字节数与 SHA-256。旧清单若缺少这些字段，应重新导出验证，不能按文件扩展名推定可执行。

| `delivery.kind` | `compiled` 与 `entryPoint` | `renderBackend` | 成功导出时的 `execution` |
| --- | --- | --- | --- |
| `template` | `false`，入口为空 | 空 | `not_run` |
| `web_wasm` | `true`，WASM 入口 | `WebGL2` | `node_wasm` |

- 模板的 `gameplay` 为空。`templatePayload=wasm_metadata` 标识 Web 模板的元数据，`elf_header` 标识 Android 的 ELF 头样本，其余为空。模板中的 `.wasm` 或 `.so` 文件不能作为游戏已编译的证据。
- 已编译的 Web 包核对 `runtimeMode=runtime-2d`、`gameplay=runtime_2d_generic` 和 `renderBackend=WebGL2`。脚本驱动项目显式声明 `simulationMode=script-driven`，同时检查项目脚本入口、布局、样式、资源及实际执行的规则。
- 核对 `webScriptProfile`、`scriptBackend` 和链接图。源码档使用 `interpreter`，静态档运行脚本驱动工程时显式指定 `--web-script-profile nano-aot`，另查生成代码、前端裁除与拒载新脚本的实测结果。
- 清单完整性与发行资格单独核对。发布检查核对实际类型、入口、运行状态、链接证据和设备字段，Web 单列浏览器验证。模板、仅有 Node 调用、缺少链接证据或只有注入符号均不能据此批准发行。
- Node 只能验证 WASM 逻辑。当前 CLI 的 `browserExecuted` 和 `physicalDeviceExecuted` 均为 `false`。浏览器画面、输入和真机结果须另附与制品摘要一致的记录。
- `linkMapEvidence=not_collected` 表示未采集链接符号，`injected_test_symbols` 表示测试注入。两者均不能证明模块已链接或已裁除。尤其不能从 `capabilityTable.gpuBackend` 推断实际渲染后端，或从 `dynamicScriptAllowed` 推断脚本已经运行。

**组合验收**按[验证标准 §2](./roadmap.md)分别记录。E09 在两类浏览器中以源码壳运行玩法 A，封存后再制作 B，另验静态档拒载新脚本。E07 须对各档分别测量包体和整机成本，禁止把最小静态包与其他档的动态能力拼成同一结果。

### 2.1 显式依赖解析器与保留白名单的目标要求
- **依赖 DAG 校验**：Feature Resolver 显式建模 `required / optional / conflicts` 关系，解析模块、反射类型、资产、Shader 与扩展闭包；例如静态发布时若仍有场景引用 DebugDrawGizmo，**导出直接失败并精准列出违规资源路径**（仅在配置了显式 `StripPolicy` 且不改变关键玩法时才允许移除/替换）。
- **防 LTO / 死代码误删保留清单**：针对静态链接与 LTO，导出器自动生成显式保留白名单（Allowlist），强制保留动态反射类型、`daScript` AOT 绑定/序列化器、字符串路径引用的资源与项目声明的 UI 及特效绑定；同时校验链接 Map/Symbol 表，防止全局静态初始化意外拉入被裁剪模块。

### 2.2 发布产物的边界（核心审核门禁）
- 开发壳与发布壳分别生成能力表、依赖锁定清单和链接图。禁止将`AI Probe` 指令处理器与测试授权逻辑带入发布档。**仅依靠取消注册无法证明代码已被裁除**（必须以链接符号审计证实）。
- 记录目标架构、编译器、依赖提交和补丁、开关、绑定与 Shader 反射摘要。保留第三方许可及资源清单。相同输入两次干净构建比较未签名产物和内容清单，时间戳、签名等差异应可解释。
- 导出记录分别生成**壳摘要、逻辑内容摘要和目标派生物摘要**。微型样例与 E09 均锁定壳可执行文件、WASM 主模块及所有随壳发布的代码分包、胶水、运行库和绑定表。在壳构建完成后单独制作玩法包 B，不能把 B 的实现藏入新的可执行模块。程序序列化档额外声明程序文件、目标布局、恢复器和可信来源。在脚本运行链中只允许替换清单声明的逻辑包，恢复器及其依赖计入壳。
- 静态、源码与序列化实验均须声明可接收的程序表示。构建类型不能从平台名推断。能力表、启动检查和制品实际行为不一致时阻止该档通过验收。
- 检查静态程序表是否与 Bundle 相符，运行**开发包、静态包、错误 ABI、未知脚本和缺分包**五组启动用例。平台插件只能通过版本化接口入场，Mock 标记必须在真机报告中可见。

---

## 3. 本地构建流水线、CLI 与产物门禁

### 25 实施决定

**当前实现**　[构建器](../tools/project_builder/nova_builder/pipeline.py)要求 Runtime2D 工程明确指定脚本驱动和入口，检查两处声明冲突及必需文件。第 3 阶段以项目、入口、源码、实际模板、目标、编译模式和可选工具链锁等生成 `buildId`。短 ID 只取摘要前 16 个十六进制字符。未锁候选无法据此证明编译环境一致。最终身份另核完整清单及[三类文件摘要](../tools/project_builder/nova_builder/manifest.py)。[模块解析器](../tools/project_builder/nova_builder/profiles.py)处理必需依赖、冲突和环。

**配置与迁移决定**　按[游戏职责边界](architecture/GAME_BOUNDARY.md)，第 1 阶段读取一次 `nova.project.json`，拒绝重名键，分别校验命令行和工程中的运行模式。Web 的 `runtimeMode` 可缺省为 `runtime-2d`，玩法驱动必须显式声明。下表用于后续修改构建器、[宿主](../templates/web/runtime2d_host.js.tmpl)和 [Runtime2D](../engine/runtime_2d/runtime_app.cpp)，当前代码尚未全部执行这些检查。

| 输入 | 导出与启动处理 | 工程调整 |
| --- | --- | --- |
| 根或 `runtime2d` 已声明 `simulationMode=script-driven` | 两处同值合并为一个有效值。核对 `entryScript` 属于 `requiredProjectFiles`、实际后端可用且能绑定 `on_step`。模板、启动包、清单和实际驱动逐项比对 | 保留已有显式配置和解释档、Nano AOT 两条路径。原来依靠推断入口的工程补写路径 |
| 两处均缺、值为空、未知或冲突 | 返回阶段、字段路径和迁移提示，构建失败保留旧包。宿主遇到同类坏包拒绝首步，禁止按项目名、脚本文件顺序或沙盒补齐 | 旧工程及工具夹具先明确驱动和入口，再重导。不能只改清单绕过检查 |
| 旧工程依赖 `default-sandbox` | 正式 Web 路径拒载。由调用方迁出角色、计分和输入规则，以固定输入轨迹对照迁移前后行为 | 重新生成配套壳和内容，禁止静默推断脚本驱动。宿主注入自定义实例的既有接口另验 |

**按以下顺序实施和复核**　沿用 [PKG-01 至 05、EXPORT-10](../specs/005-m4/work.md) 与 [C25-01](../specs/009-industrial/work.md)。仅使用调用方工程或仓外临时输入，遵循 [ADR-0022](adr/0022-showcase-regression.md) 的退役范围。

1. **冻结输入与依赖图。** 更新工程输入和测试夹具，与上表拒载规则一起生效。将有效配置、Profile、目标策略和锁定工具传给各阶段，禁止重复猜测缺省值。模块闭包连接到脚本绑定、布局、样式、图片、译文、Shader 变体、分包和许可。按规范化相对路径或稳定 ID 排序，先构建依赖再构建消费者。缺边、重名、禁用模块或强依赖环返回从入口到失败项的引用链。分包互引按 §4.2 处理。用两个脚本交换文件名、删除必需绑定和禁用间接依赖验证。
2. **再启用增量。** 每个节点对规范化输入计算完整 SHA-256，纳入节点种类及格式版本、实际读取的源码与资产摘要、直接依赖的有序键、生成器与工具链锁、目标 ABI、Profile、相关开关和 Cook 参数。生成工程另计模板与 Overlay，编译节点区分脚本档、编译选项和依赖补丁。冻结后源文件变动则中止该次构建。

   命中时重验产物大小和摘要，坏缓存隔离重建，失败结果不得入库。沿反向边只使受影响的消费者失效，签名与验收每次重做。对照全量与增量构建，单改样式、模板和编译选项，核对失效集合与未签名输出。记录散列字节、命中数、耗时和峰值磁盘占用。图遍历在排序后为 O(节点数 + 边数)，文件校验成本随实际读取字节增长。

3. **固定清单和制品身份。** 当前 `build-manifest.json` 写入 `schemaVersion=1`、`engineABI=1`。CLI 与宿主均须拒绝未知版本、重复路径、缺必需记录和入口摘要不符。按 [ADR-0030](adr/0030-pre-release-iteration.md)，破坏性变更同步更新对应格式或 ABI 的契约摘要、生产者、读取端和测试夹具。换代时隔离旧缓存，从源全量重建各目标的壳、绑定、烘焙内容和清单，禁止新壳加载异代包。第 2 步增量复用仅限同代。用同代夹具构造版本错配和编号相同但载荷布局摘要不同两类输入，分别验证拒载。

   按 §2.2 分别核对壳、逻辑内容与派生文件。最终冒烟结果写入并签名后重新校验整包，将**最终清单原始字节的 SHA-256** 记在包外验收记录中，与 `gameId`、`buildId`、目标、Profile 和三类摘要一起传给本地验证工具、桌面及移动浏览器。各端对实取清单和文件复算，禁止以短 ID 拼接不同构建的成绩。规范化清单只用于重建比较。用同 ID 换胶水、错 ABI、坏签名和缺许可验证拒载。

4. **区分安装中断与交付后回退。** 离线导出沿用同盘、单写、独立暂存。现有[发布回归](../scripts/test_publish_recovery.py)覆盖旧目录改名后进程退出、重试再次失败、安装成功后中断和日志目录重叠。仅有备份时，下次有效导出先恢复原路径，恢复失败保留备份。新旧目录并存时以已安装目录为准。两次改名之间路径可能暂时不可读。日志目录与成品、备份和暂存树必须互不包含。

   安装所需空间计入旧包、候选包、构建中间产物和缓存，空间不足时停止安装。提交成功会清理临时备份，同代候选交付后冷启失败时按 §6 核对原活动制品的完整性和安全下限，可用时恢复原活动集合并复测首击。无同代有效制品时停止启动，从源修复重建。[本地原子恢复回归](../scripts/test_publish_recovery.py)覆盖发布中断与目录重叠，不能据此推断物理断电恢复。

   提交前再次比对目标模板摘要，核对原生输入副本的完整文件集与每件摘要。生成目录必须未被占用，阶段日志使用专用目录。导出遇到可捕获的异常时，撤销本轮生成目录和日志替换，移除未发布的暂存清单，保留脱敏诊断。若日志恢复也遇到占用，按 `auxiliary_restore_failed` 指出的路径查找原日志，解除占用后再恢复。跨卷生成目录、日志和包无法在单次改名中同时提交。进程被强制终止后须核对正式目录、备份和生成输入的签名关联，不能直接引用暂存包。若两次改名之间中断且生成目录已落盘，重试会在目标、项目、锁与路径检查通过后先恢复旧包，再以 `invalid_native_package_dir` 拒绝覆盖已有生成目录。保留该目录供核对，换用未占用的 `--native-package-dir` 和独立日志目录重新导出。恢复旧包时应使用与之匹配的旧生成输入。

### 3.1 9 阶段本地构建流水线

以下列出完整发行流程的目标。模板跳过编译，当前 CLI 第 9 阶段仅执行 §2 所列本地冒烟，真机另验。
```text
1. Validate 项目配置、锁定 SDK 与版本化 PlatformPolicy
→ 2. Resolve FeatureProfile 依赖闭包与版本锁定
→ 3. Freeze 源码/内容 ID 与 Schema 哈希
→ 4. Cook 资产 + 纹理 + Shader 变体 + daScript AOT 目标代码
→ 5. Plan 分包闭包 + Generate 目标平台工程（保留用户 Overlay）
→ 6. Compile & Link（含符号剥离与大小/链接图审计）
→ 7. Assemble & Sign（密钥仅来自本地受控凭据，绝不入库/入日志）
→ 8. Validate 制品完整性、能力表、字体/第三方许可与隐私清单
→ 9. Device Smoke Test & 输出 BuildResult（BuildId/manifest/size report/symbols）
```

使用声明了 Nano AOT 入口的待验项目。在 shell 中将 `PROJECT_DIR` 设为含 `nova.project.json` 的工程目录，切换至 GameEngine 根目录。下列命令把模板和已编译的交付包输出到独立目录。

```sh
python -B tools/project_builder/nova_build.py export --project "$PROJECT_DIR" --target web --profile release-2d-web-static --web-script-profile nano-aot --out ./dist/web-template
python -B tools/project_builder/nova_build.py export --project "$PROJECT_DIR" --target web --profile release-2d-web-static --web-script-profile nano-aot --out ./dist/web-play --compile-native
python -B tools/project_builder/nova_build.py validate --manifest ./dist/web-play/build-manifest.json
```

`validate` 检查清单和文件。对同一目标的两次独立构建，可用 `diff-build --base <旧清单> --new <新清单>` 比较。正式游戏验收另见 [GAME-01 与 GAME-02](../specs/006-m5/work.md)。

**C25 开发者工作流、统一 CLI、SDK 打包、Windows/Android/iOS 清单插件与 QA 预检入口（Wave 1 `b70c059`/`bbf657b` + Wave 2 `e64e338` + Wave 3 `fb3dd7b`/`9ccd9ea` + Wave 4 `c81aa8a`/`038dac3` + Wave 5 `4ea8649`/`230b557` + Wave 6 `c26ac8c`/`3920ca0`/`262aeae` + Wave 7 + Wave 11 `069edf8` + Wave 12 `d868868`/`c14f88b`/`4bb7130`）**：
- **统一 DX 工作流、丰富 `starter-2d` E2E 旅程与快速预检**（[nova_build.py](../tools/project_builder/nova_build.py)）：
  - `init <out_dir> --name <game_id> [--template minimal|starter-2d]`（[scaffold.py](../tools/project_builder/nova_builder/scaffold.py)）：在仓外目录生成自包含外部 2D 工程脚手架（遵守 [ADR-0022](adr/0022-showcase-regression.md) 与安全 `gameId` 规则）；Wave 3（`fb3dd7b`）与 Wave 11（`069edf8`）丰富 `starter-2d` 模板（多主题令牌 `theme_tokens.rcss` / `themes.json`、别名字段元数据、Wave 9/10 多配置档/摇杆校准/连招 `input/actions.json`、含 `flipbook`/`nineSlice` 切片的 `assets/atlas.json`、VFX 与多语言表）；
  - `plugin-init <out_dir> --name <plugin_id> [--force] [--json]`（Wave 4 `038dac3`，[plugin_scaffold.py](../tools/project_builder/nova_builder/plugin_scaffold.py)）：在仓外目录生成可独立构建的纯 C99 原生动态插件工程（`plugin.manifest.json`、`CMakeLists.txt`、`src/plugin_main.c` 导出 `nova_extension_get_entry` / `nova_extension_get_contract` / `nova_plugin_export_state` / `nova_plugin_import_state`，零 STL 且严格拒绝仓内路径）；
  - `vfx-init <out_file> --preset <burst_sparks|smoke_plume|hit_flash|weapon_trail> [--force] [--json]`（Wave 4 `038dac3`，[plugin_scaffold.py](../tools/project_builder/nova_builder/plugin_scaffold.py)）：在仓外目录生成 4 项 Wave 3 Schema-2 VFX 作者预设（缺 `nova_vfx_cook_cli` 时回退确定性纯 Python 生成器，遵守 ADR-0022 仓内拒载）；Wave 5（`230b557`）扩展端到端回归 [test_e2e_scaffold_game.py](../tools/project_builder/test_e2e_scaffold_game.py) 串联 `init` / `vfx-init` → `vfx-preflight` → `check` → `export --target web` → `validate`、`plugin-init` 符号与清单元数据核验、ADR-0022 仓内拒载及损坏主题/循环 VFX 拒载；
  - `doctor [--json]`（[doctor.py](../tools/project_builder/nova_builder/doctor.py)）：检测本机 Python、CMake、Ninja、Node、MSVC、Clang、Emscripten、Slang、DXC、Android SDK/NDK 与 Xcode 工具链状态，并分目标输出就绪摘要；
  - `check --project <dir> [--json]`（[pipeline.py](../tools/project_builder/nova_builder/pipeline.py) + Wave 6 `3920ca0` [locale_graph.py](../tools/project_builder/nova_builder/locale_graph.py)）：导出前快速预检工程清单、资产路径安全、脚本语法/入口、语言表（含 `{placeholder}` 对等与语法硬错误 `locale_placeholder_mismatch` / `locale_malformed_placeholder`，以及缺键、空译文、`.rml`/`.das` 未定义键引用告警；另提供伪本地化与 Translator Pack 工具，见 [test_locale_graph.py](../tools/project_builder/test_locale_graph.py)）、VFX 与运行时/UI 配置 Schema；
  - `dev --project <dir> [--interval 0.5] [--once] [--json]`（Wave 2 `e64e338` + Wave 6 `262aeae`，[dev_watch.py](../tools/project_builder/nova_builder/dev_watch.py)）：面向 `nova.project.json`、`scripts/`、`ui/`（含 `ui/themes.json` JSON 结构、主题 ID 与令牌校验）、`locales/`、`vfx/`（对修改的 `vfx/*.effect.json` 运行定向 `vfx-preflight` 并输出结构化发射器/预算/环路诊断）的增量轮询监视，在人类可读与 `--json`（NDJSON）模式同步输出每轮 `elapsedMs`、`changedDomains` 与 `vfxPreflight` 摘要；
  - `vfx-preflight --project <dir> [--effect <path>] [--tier 0..3] [--json]`（Wave 2 `e64e338`，[dev_watch.py](../tools/project_builder/nova_builder/dev_watch.py)）：Schema-1/Schema-2 VFX 验证与各质量档预算预检（本地缺 `nova_vfx_cook_cli` 时自动回退确定性纯 Python 分析器）；
  - `shader-inspect <file.nvsh> [--json]`（Wave 12 `d868868`，[shader_inspect.py](../tools/project_builder/nova_builder/shader_inspect.py)）：纯 Python 零外部二进制依赖的 NVSH v1（SPIR-V / GLSL ES 3.00 / DXIL）与 NVSH v2（Metal / MTLB）着色器包完整性检查器，校验包头、校验和、规范变体哈希、载荷边界与 Metal 绑定行并输出人类可读或 `--json` 报告（损坏或非法包失败关闭）；对应回归见 [test_dx_workflow.py](../tools/project_builder/test_dx_workflow.py)；
  - **Windows DX12、Web、Android Native 与 iOS / Metal 宿主清单对等、显示/震动桥与插件策略（Wave 4 `c81aa8a` + Wave 5 `4ea8649` + Wave 6 `c26ac8c` + Wave 12 `c14f88b`/`4bb7130`）**：
    - Windows 侧在 [windows_manifest_wiring.hpp](../shells/windows_dx12/windows_manifest_wiring.hpp) / [windows_manifest_wiring.cpp](../shells/windows_dx12/windows_manifest_wiring.cpp)、[windows_plugin_wiring.hpp](../shells/windows_dx12/windows_plugin_wiring.hpp)、[windows_startup.hpp](../shells/windows_dx12/windows_startup.hpp) 与 [windows_host.cpp](../shells/windows_dx12/windows_host.cpp) 于 `LoadAndWireWindowsPackagePresentation` 阶段解析清单 `ui.defaultTheme` / `ui.themesJson` 与原生 `.dll` 插件列表，经加载前 SHA-256 预检与 ABI 协商加载（任一失败全量回滚零句柄泄漏），停机时 `UnloadWindowsManifestPlugins` 按 LIFO 逆序卸载（回归见 [test_win32_plugin.c](../shells/windows_dx12/tests/test_win32_plugin.c) 与 [test_windows_manifest_wiring_wave4.cpp](../shells/windows_dx12/tests/test_windows_manifest_wiring_wave4.cpp)）；Wave 12（`c14f88b`）进一步在 [windows_display_haptics.hpp](../shells/windows_dx12/windows_display_haptics.hpp) / [windows_display_haptics.cpp](../shells/windows_dx12/windows_display_haptics.cpp) 接通 `WindowsDisplayHapticsBridge`（PAL `DisplayMetricsTransaction` DPI/安全区事务）与 `Win32XInputHapticsSink` 自动静音（[test_windows_display_haptics.cpp](../shells/windows_dx12/tests/test_windows_display_haptics.cpp)）；
    - Web 侧在 Wave 12（`4bb7130`，[runtime2d_main.cpp.tmpl](../templates/web/runtime2d_main.cpp.tmpl) 与 [runtime2d_host.js.tmpl](../templates/web/runtime2d_host.js.tmpl)）新增 Gamepad `dual-rumble` 自动静音桥（`createWebGamepadHapticsController` / `pulseHaptics` / `muteHaptics`，后台/失焦/断连/`webglcontextlost`/销毁自动停震）以及 `batchStats` / `setWorldYSort` / `clearWorldYSort` 运行时导出（回归见 [check.cjs](../tests/web_host/check.cjs)）；
    - Android 侧在 [startup_diagnostics.hpp](../shells/android/game/startup_diagnostics.hpp) / [startup_diagnostics.cpp](../shells/android/game/startup_diagnostics.cpp)、[game_bridge.cpp](../shells/android/game/game_bridge.cpp) 与 [game_device.hpp](../shells/android/game/game_device.hpp) / [game_device.cpp](../shells/android/game/game_device.cpp) 对齐清单 `runtime.workerThreads`、`ui.defaultTheme` / `themesJson` 及相对路径 `.so` 插件 SHA-256 预检与 `nova_extension_loader.h` 生命周期契约（`ParseAndroidHostManifest`、`ResolveAndroidWorkerPolicy`、`AndroidPluginSession`），覆盖主机侧单测 [test_android_host_manifest.cpp](../tests/android/test_android_host_manifest.cpp) 与 [test_android_host_manifest.py](../tests/android/test_android_host_manifest.py)；**明确边界：当前仅通过 Windows 宿主机契约测试，Android NDK 实编与物理 Android 真机 `.so` 加载运行尚未验证**；
    - iOS / Metal 侧在 [ios_host_manifest.hpp](../shells/ios/ios_host_manifest.hpp) 与 [metal_player_contract.hpp](../engine/rendering/rhi/backends/metal/metal_player_contract.hpp)（Wave 6 `c26ac8c`）落地零 STL、零 ObjC++ 宿主清单解析与预检（`ParseIosHostManifest` / `ParseIosHostManifestWithThemes`、`ResolveIosWorkerPolicy`、`ValidateIosThemesJsonDocument`、`MetalHostManifestPreflight` / `MountInitialWithHostManifest`），对齐 `runtime.workerThreads` 与 `ui.defaultTheme` / `ui/themes.json`，并严格执行 App Store 静态插件合规策略（对 `.dylib`/`.so`/`.dll`/`.framework` 等动态插件路径或动态链接失败关闭返回 `ErrorCode::UnsupportedPlatform` / `HostManifestDynamicPluginUnsupported`，仅放行声明的静态内置插件元数据），覆盖宿主机单测 [ios_host_manifest_test.cpp](../shells/ios/tests/ios_host_manifest_test.cpp) 与 [test_metal_compute_and_enhancements.cpp](../engine/rendering/rhi/backends/metal/tests/test_metal_compute_and_enhancements.cpp)；**明确边界：`HOST CONTRACT ONLY / MAC-HANDOFF-REQUIRED`（仅 Windows 宿主机契约校验，macOS / Xcode 27+ 实编、Archive、签名与物理 iOS Metal/Safari 真机仍为外部阻塞）**；
  - **QA CLI 预检门禁与 i18n 占位符对等校验**（Wave 3 `9ccd9ea` + Wave 7，[nova_qa.py](../tools/qa_cli/nova_qa.py) / [qa_core/pipeline.py](../tools/qa_cli/qa_core/pipeline.py)）：提供 `preflight` 子命令以及 `build`、`run`、`replay`、`session-qa02` 的可选 `--preflight` 开关，在运行期 QA 执行前统一调用 `nova_build check`、`vfx-preflight` 与结构化 `localeAudit`（逐语种覆盖率、硬性 `{placeholder}` 对等错误与缺键告警），并在存在占位符失配或预检失败时确定性阻断发布/运行（[test_qa_cli.py](../tools/qa_cli/test_qa_cli.py)）。
- **正式 SDK 打包、SemVer 兼容策略与升级检查**（`nova_build.py sdk pack|verify|upgrade-check`，[sdk_pack.py](../tools/project_builder/nova_builder/sdk_pack.py) 与 [release_checklist.hpp](../engine/packaging/release_checklist.hpp)）：
  - `nova_build.py sdk` 统一收口 `pack`、`verify`、`upgrade-check` 子命令，分别用于仓外可复现 SDK 打包、`sdk_manifest.json` 完整性与校验和验证，以及将外部工程 `nova.project.json` 与目标 SDK 清单做升级兼容性比对；
  - [release_checklist.hpp](../engine/packaging/release_checklist.hpp) / `release_checklist.cpp` 补充运行时 `SemVer` / `SemVerRange`、`SdkReleaseChannel`、`CompatibilityClassification`、`SdkCompatibilityPolicy`、`ConsumerSdkRequest` / `SdkCompatibilityResult` 与 `ExternalConsumerManifest` 校验契约；回归覆盖 [test_sdk_pack.py](../tools/project_builder/test_sdk_pack.py)、[test_packaging_runtime.cpp](../tests/export/test_packaging_runtime.cpp) 与 [purity_probe.cpp](../tests/export/purity_probe.cpp)。工具与运行时兼容校验通过不替代正式签名、工具链锁与人工发布审批（`product_release_gate` 仍为 `BLOCKED`）。

子进程按参数列表调用，失败保留脱敏日志。增量缓存按本章实施决定逐节点验证。

#### 单发射器预检与迁移

[RFC-0019](rfc/0019-runtime-transactions.md) 覆盖 Web 两档及 Windows、Android、iOS 原生导出。项目顶层或 `runtime2d.vfxJson` 指定的文件须登记在 `requiredProjectFiles` 中。第 4 阶段将实际入包字节交给同版 P12 主机工具的 `validate-emitter` 子命令，复用运行时 High 档单发射器解析器并核对源摘要。未使用 `vfxJson` 的项目不因这项检查新增依赖。原有表现目录 Effect 的烘焙依赖照旧。

在仓库根目录使用已配置 MSVC、CMake、Ninja 和 Python 的开发者 PowerShell。将 `$Project` 设为游戏工程目录，`$Work` 设为仓外独立工作目录。同一版本的主机工具可复用。以下命令导出 Web 解释器模板。

```powershell
cmake -S tests/presentation/P12 -B "$Work/p12" -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build "$Work/p12" --target nova_vfx_cook_cli --parallel 1
$Cook = "$Work/p12/vfx/nova_vfx_cook_cli.exe"
python -B tools/project_builder/nova_build.py export --project "$Project" --target web --profile release-2d-web-source --runtime-mode runtime-2d --out "$Work/web" --effect-compiler "$Cook"
```

也可在当前会话设置 `$env:NOVA_VFX_COOK_CLI = $Cook` 并省略参数。显式参数优先。旧版工具缺少该子命令时应从同版源码重建。工具缺失、命令失败、回执不匹配或数据无效均会中止导出，保留上一次成功的包。受控工具链和发布审批仍按原流程执行。

- `vfxJson` 对应 schema 1 的单发射器。补齐 `lifetimeMin` 和 `lifetimeMax`，尺寸要写为二维数组，例如 `"initialSizeMin": [4, 4]` 和 `"initialSizeMax": [9, 9]`。schema 2 的单节点和多节点效果均通过 `presentationCatalog` 登记 Effect 及其依赖，沿用 NEF1 烘焙。
- 顶层或 `outputs[]` 的非空 `textureKey` 最多 63 个 UTF-8 字节。可用 `particle`、`white`、`trail`、`sprite` 及对应的 `tex/` 前缀形式，也可使用图集中唯一指向一个纹理 ID 的原始 PNG 路径。仅登记 PNG 依赖不足以建立映射。保留原始路径的大小写和目录，不使用导出包中的 `content/` 前缀。顶层简写与 `outputs[]` 不能混用。
- 原生 `InitialProjectTexturePng` 末尾新增借用的 `assetPath`，配置与素材无需重写。升级时重新生成原生输入并用同版头文件重编运行时与应用壳。已发布的旧包保持原样。解析通过后仍需在目标平台核验真实资源和渲染。

### 3.1.1 在导出前检查实际入口脚本

在项目的 `nova.project.json` 中填写 `simulationMode` 为 `script-driven`，把相对入口写入 `entryScript` 和 `requiredProjectFiles`。检查命令和导出器共用入口及依赖解析。使用已初始化的 Emscripten、Node、CMake、Ninja 及工程锁定的 daScript 源码和两个 WASM 归档。以下 PowerShell 命令在引擎根目录执行。`$Work` 为仓外工作目录，`$Project` 指向可信项目目录。两个环境变量分别指向 daScript 检出和包含 libnova_das_full.a 与 libnova_das_uriparser.a 的目录。

```powershell
emcmake cmake -S engine/runtime_2d -B "$Work/check" -G Ninja -DCMAKE_BUILD_TYPE=Release -DNOVA_BUILD_RUNTIME_2D_TESTS=OFF -DNOVA_RUNTIME_2D_ENABLE_UI=OFF -DNOVA_RUNTIME_2D_ENABLE_DASCRIPT=ON "-DDASCRIPT_DIR=$env:DASCRIPT_DIR" "-DNOVA_DAS_ARCHIVE_DIR=$env:NOVA_DAS_ARCHIVE_DIR"
cmake --build "$Work/check" --target nova_check_script --parallel 2
python -B tools/project_builder/nova_build.py check-script --project "$Project" --runner "$Work/check/bin/nova_check_script.js"
```

首次构建之后，仅修改项目脚本时重复最后一条即可。输出 JSON 包含相对路径、真实输入的 SHA-256、原始诊断和可用的行列。退出码 0 表示解释器加载和绑定成功，1 表示脚本编译或绑定失败，2 表示项目、环境、进程或输入变化。结果为 `source_changed` 时重新运行。检查器在独立进程加载源码，可能执行模块初始化，只传入可信源码和自行构建的工具。它不推进游戏，不检查 Nano 转换或画面。可用 `tests/authoring/fixture_project` 试编译，该夹具的 ID 和布局不适用于直接发行 Web 游戏。

需要运行预览时，在完整项目的解释档导出命令上加 `--compile-native`，保留项目必需的签名、特效与 Spine 输入。只在本地回环地址提供导出目录的 HTTP 服务。页面就绪后等待 `globalThis.__novaRuntime2DReady` 返回成功，再调用 `globalThis.__novaRuntime2D.tryReload(name, dasSource)`，两个参数分别是相对入口名和新源码文本。检查 `ok`、`lastError` 与 `snapshot` 并实际推进下一步。不要修改已签名的发行包。Nano AOT 静态包需要重生成和构建。参见[解释档热更回归](../tests/reload_dascript/verify_web_reload.py)。

### 3.1.2 用 P0 示例确认第一步交互

[示例脚本](../tests/fixtures/p0_hud/p0_hud_world_rules.das)与同目录的 [HUD](../tests/fixtures/p0_hud/default_hud.rml) 和 [样式](../tests/fixtures/p0_hud/default_hud.rcss) 用于验证已启用 UI 的脚本世界。将两份界面文件挂载到 `ui/default_hud.rml` 和 `ui/default_hud.rcss`。把移动映射到 `Axis2D` 动作 ID 1。字段 ID 1、2、3 分别保存 i64 分数、i64 波次和 bool 存活标记。

- 首次点击 **Action** 前，调用 `LoadVfxEmitterJson` 加载一个发射器。单独演示也可显式启用 `enableCompatibilityEmitter`。缺省发射器不存在时，事件会在下一固定步被拒绝。
- 切换 **Language** 前，注册 `zh-Hans` 与 `en-US` 两张语言表。检查运行时的当前语言。该示例用固定英文标注按钮，未注册目标语言会导致切换失败。

首帧应显示 `Nova2D P0 HUD`、关卡 1、分数 0 与 `READY`。连续点击两次 **Action**，分数应为 20。切换两次语言后仍为 20。点击 **Restart** 后分数归零，再点一次 **Action** 应为 10。按下移动键应改变角色位置，松开后停止。

### 3.2 正式导出验收（PKG-05、EXPORT-10）

[EXPORT-09 已归档](../specs/retired-0020.md)，原独立游戏专属测试已退役。验收时须按各自项目声明核对游戏规则、异常后的旧局状态与重试结果。保留缺脚本、项目 JSON 损坏、PNG 签名损坏三类失败输入，并核对旧目录全部文件摘要。旧批次的分数与文件数量不能作为新工程的验收结果。

独立复核按[部署规程](operations/DEPLOYMENT.md)在本地隔离目录核验源码快照、构建结果与清单。各工程的项目声明须列出实际使用的脚本、布局、样式、译文、图片、着色器变体和许可。核对实际依赖、工具链版本、清单中的 `gameId`、`buildId`、壳、内容与派生文件摘要及签名。用同一制品复验中文点击、脚本分支、换图、重开和 GPU 回读。补测截断 PNG、链接失败、发布中断及图形上下文失效，核对同代有效包仍可启动、恢复后首击仅生效一次。设备、预算及渠道放行分别登记。

### 3.3 正式四平台与辅助目标的核查边界

按 [ADR-0024](adr/0024-four-platform-delivery.md)，正式游戏交付核查覆盖 **Windows、Android、iOS、Web** 四平台；Headless 作离线开发检查，macOS 仅作远期候选，鸿蒙（HarmonyOS NEXT / `ohos`）不纳入当前支持范围。

| 目标 | 工程与发行产物 | 必做门禁（由版本化 `PlatformPolicy` 驱动，不写死易变商店数字） |
| :--- | :--- | :--- |
| **Windows（正式交付）** | 原生 x64 可执行程序、运行库、静态脚本、NVSH v1 DXIL 包、内容包与签名清单 | 工具链锁（MSVC/WinSDK/DXC/`dxil.dll`）、PE 导入表与无 SDK 环境启动、签名与 PDB 调试符号分离、D3D12 Debug Layer/GBV 校验与实机实测。已有 [Windows 运行壳](../shells/windows_dx12/CMakeLists.txt)，系统签发和 GPU 调试证据单列 |
| **Android（正式交付）** | Gradle Wrapper、JNI ABI、签名 AAB/APK 及由 AAB 生成的安装包 | `min/target SDK`、ABI、权限声明、签名、GLES3/Vulkan 分档、前后台生命周期、真机实测 |
| **iOS（正式交付）** | Xcode 工程 / Archive / 已签名 IPA | Provisioning、Entitlements、隐私声明、代码签名、严格禁 JIT、NVSH v2 Metal 库、真机实测 |
| **Web（正式交付）** | HTML / JS / WASM / 压缩资产 Manifest | HTTPS、Cache/CORS/MIME、多线程时的 COOP/COEP、桌面与移动浏览器同包分测 |
| **Headless（辅助）** | 离线清单读取检查模板 | 只验证本地清单可读，完整内容校验由 CLI 执行，模拟回放另验 |
| **macOS（远期候选）** | `.app`、DMG/pkg 可选 | `arm64 / x64` 或 Universal、签名与 Notarization、Entitlements（非现行四目标） |

---

## 4. `daScript` AOT、纹理 Cook 与分包启动策略

### 4.1 `daScript` AOT 与资源 Cook
- **多端 AOT 校验**：若产物选用 `Standalone Context AOT`，按 [scripting.md §6.3](./scripting.md) 针对**目标平台 ABI** 独立生成静态代码并链接 `libDaScriptNano`；Web/WASM 工具链独立实测验证，**不假定一份生成产物可跨架构直接复用**；脚本与运行时 ABI/Schema 不匹配直接构建失败。
- **纹理与 KTX2 / Basis Universal 务实策略**：
  - `KTX2 / Basis Universal`（`ETC1S` 高压缩 / `UASTC` 高质与法线适用性需实测）可作为跨平台中间分发容器；Cooker 按目标平台优先**预转码**或受控运行时转码为WebGL2 实际扩展支持的格式或兼容回退格式；
  - **诚实说明**：`KTX2` 是容器而非所有 GPU 原生格式；选型须同时评估 sRGB/Linear、Alpha、Mipmap、法线精度、图集 Padding、WASM 转码内存峰值与首屏耗时；
  - 按目标字集执行字体子集化，字体嵌入/子集许可纳入导出门禁检查。

### 4.2 Bundle 分包闭包与冷启动流程
- **Manifest 完整契约**：记录 `BuildId / engineABI / schemaHashes / featureHash / platform / minRuntime / contentVersion / bundleId / contentHash / size / dependencies / downloadPolicy / signature`。
- **四层依赖闭包**：`bootstrap`（极简启动壳 + 默认语言 + 最小 UI + 必需 Shader + 故障提示页）-> `initial_level` -> `feature / scene groups` -> `optional DLC / locale`。
  - 共享大资源上提公共组，**禁止主包隐式引用尚未加载的分包**；仅允许把相互引用但可两阶段解析的组按强连通分量（SCC）合包并复核配额。必须先完成对方初始化的强依赖环即使合包也要拒绝，见[资产](./asset.md)；
  - **Web 资源组**　按清单记录首屏资源与按需资产。离线验收时从本地资源包逐组挂载，校验摘要与依赖闭包。缺少可选组时允许降级，缺少必需组时报告具体资源和阶段并保留活动包。
  - **冷启动与健壮下载**：`宿主初始化 -> 最小 Runtime -> bootstrap 校验 -> 关键资产/Shader 就绪 -> 可交互首屏 -> 后台按需预取`；下载限并发、指数退避、超时、哈希校验与临时区隔离（仅在服务器与宿主支持时启用断点续传），断网/弱网给出明确重试界面不黑屏；导出输出压缩体积、解压磁盘占用、WASM/JS 峰值、GPU 常驻估算与 Top Contributors 体积 Diff 报告。

---

## 5. Shader 变体治理与 PSO 预热清单

### 5.1 正式导出契约

项目材质输入由 [Shader 包 §1.1](architecture/SHADER_PACKAGE.md) 的 `shaderPasses` 显式指定阶段配对、状态和用途。静态引用与动态声明合并，旧 `shaderVariants` 不含完整配对，不能据此反推。表内格式错误阻断整包。仅设备能力不足时淘汰超限档，按相同用途、方向及附件选择下一已声明合法档。必需用途无可用档、合法档实际创建失败均不得静默降级。

当前[生成端](../tools/project_builder/nova_builder/prewarm.py)与[消费端](../engine/rendering/shader/warmup_manifest.hpp)仍读写预热清单 v1。下表概述 [RFC-0013](rfc/0013-rendering-architecture.md) 的目标格式。**实现以 [Shader 制品与预热清单 v2](architecture/SHADER_PACKAGE.md) 为准**，其中给出五个目标的精确路径、JSON 字段与类型、跨阶段映射、摘要输入、层级闭包和互操作样本。G06 提供阶段反射，G07 负责组合与解析，G12 负责导出、校验与原子替换，G13 和各端宿主使用同一个解析结果。

| `pso_prewarm.json` v2 记录 | 必需内容 | 拒载条件 |
|---|---|---|
| 包头 | `schemaVersion=2`、`target`、`backendType`、`buildId`、`diskCacheHeader`。每个目标档独立生成，Android 两档分开索引 | 版本、构建、目标或后端与制品不符。运行设备与磁盘缓存身份不符时只丢弃派生缓存 |
| `stages` | 稳定键、阶段、入口、载荷路径及摘要、NVSH 版本、方向、布局摘要与反射。内置项也要能定位对应产物 | 引用悬空、重复键、错阶段、摘要不符、入口或目标不可用 |
| `programs` | 程序键、VS 与 FS 键、目标档、顶点输入、材质布局、UBO 与纹理采样器组合、映射摘要 | 配对不全、同一逻辑绑定类型冲突、整数属性不匹配。实机容量只淘汰超限档，按包规格 §5 选择已声明合法档 |
| `pipelines` | 管线键、程序键、固定状态、附件格式、采样数与顶点布局。引用状态必须能在包内解析 | 缺描述或键指向多种内容。纯混合变化可共享程序，不能合并管线 |
| `uses`、`tiers` 和必需集合 | 从材质与 Pass 的用途生成 `bootstrap`、`scene`、`optional` 管线键集合。保留 `builtinPipelines` 和 `requiredVariants`，明确区分项目与内置成本 | 任何必需变体缺失、层级未知、去重后计数不符或项目声称有材质却无可绘制组合 |

同一管线出现在多个层级时取最早层级，保留所有使用场景。按完整规范描述去重并稳定排序，先校验整个引用关系再发布。每份预热清单最多 4 MiB，阶段和管线分别最多 4096 条，引用计数与区间须检查溢出。开发跟踪数据只校正优先级，不能删去未在样本中命中的必需组合。

Web 与 Android GLES3 分别选择各自的 ESSL 档，Android Vulkan 选择 SPIR-V，Windows D3D12 选择离线已签校验 DXIL（SM 6.0+，`BackendType::D3D12 = 4`、`ShaderPayloadFormat::Dxil = 3`，不写 ESSL 映射表），均保留 NVSH v1。iOS Metal 采用 [RFC-0014](rfc/0014-native-graphics.md) 规定的 NVSH v2 目标库。预热清单、阶段载荷和外层 `build-manifest.json` 分开判版。预热清单切至 v2 时从源重导全部目标，用本代夹具构造错误版本验证拒载。各后端仍按各自的 NVSH 格式验收。

### 5.2 变体裁剪、预热与派生缓存

1. **显式变体轴与死变体裁剪（Variant Stripping）**：
   - 源 Shader 定义 Feature 轴、互斥/必选约束、目标后端与画质档位；**禁止无约束 Uber Shader 笛卡尔积**；
   - Cooker 扫描场景、材质、RenderPass、`FeatureProfile` 与动态材质显式声明，保留可达闭包并记录裁剪前后数量、体积与编译耗时。按[分层键](architecture/SHADER_PACKAGE.md)区分阶段、程序和完整管线。单改附件格式、顶点流步长或混合只改变管线键。若同时改变宏、Shader 输入或目标代码，再重建相应阶段和程序。
   - WebGL2 保留实际需要的默认帧缓冲和纹理 FBO 顶点变体，并按[二维批处理 §4](./renderer-2d.md)覆盖目标设备允许的 K。逐一核验真实链接和跨目标切换。缺变体导致的功能或画面差异独立登记，使用替代材质的次数必须计入失败样本。
   - 必需变体缺失时所有档位拒载该候选并定位缺项。可选内容仅能使用工程事先声明且同包通过验证的备用材质，记录替代次数。不得现场补编缺失变体。
2. **分层 PSO 预热清单（`PSOWarmupList`）**：
   - 构建器以可达变体及程序配对为准，结合开发跑测记录的首用优先级，输出按 `bootstrap / scene / optional` 分级的 `pso_prewarm.json`；
   - D3D12 / Vulkan / Metal 在 Loading 界面通过 `PipelineCache` 结合允许的异步分帧编译提前预热高频 PSO（避免无限预热无限推迟首屏）；WebGL2/GL 等无显式 PSO 后端采用 Program 编译/链接预热与受支持的并行编译扩展；
   - **磁盘缓存安全头**：强绑定 `{ gpuVendorId, deviceId, driverVersion, backendType, engineCacheVersion, buildId }`，硬件或驱动变更自动安全丢弃重建，加载失败无缝退回常规路径；运行时持续观测 `variant_miss / warmup_ms / cache_hit / first_use_hitch`。

---

## 6. 逻辑更新、内容发布与崩溃恢复

### 6.1 四类能力分别验收（D2）

| 能力 | 如何验证 | 明确失败的例子 |
| --- | --- | --- |
| 开发热重载 E08 | 开发进程内替换方法或字段，继续操作并检查旧状态、订阅和界面 | 重开世界后新脚本生效，原局得分丢失 |
| 本地同壳换包 E09 | 封存壳及其可执行依赖后再制作 B，同一运行实例中 A→B→A 进入不同玩法世界 | 只换数值，或 B 的状态机藏在新胶水、预链接菜单里 |
| 发行数据更新 | 只接受已声明 Schema 的数据、文案和媒体。禁止用可编程配置越过声明的能力 | 新文件借扩展名隐藏可执行语义，或签名正确但目标不匹配 |
| 发行新逻辑 | 产品要求时，限有明确分发依据的渠道。使用实际发行构建、获准入口和来源，验证签名、同代契约、执行新分支与异常回退 | 只有本地调试证据、渠道依据缺失或只更新成旧逻辑的新参数。技术结果与渠道结论分列 |

**渠道选择。** Web 的本地脚本换包、远程内容和线上逻辑分别记录适用范围。仅本地换包通过时不启用远程逻辑。其他原生目标另行评估各自 SDK、地区和政策，登记来源、核验日期、适用产品和未决条件。

### 6.2 发布前检查与提交协议

1. **合规红线（数据内容 vs 可执行代码严格分离）**：
   - 默认仅支持平台政策允许的**数据型内容更新**（关卡数据、配置、贴图、模型、本地化文本等）；
   - 脚本源码、字节码、WASM、动态库与 AOT 代码**即便打入 Bundle 也不自动视作普通数据资产**，必须严格遵守目标渠道代码下载审核条款（如 Apple App Store Review Guidelines 2.5.2 等发布期复核）；**引擎绝不提供任何规避商店审核或绕过签名的热更机制**。
2. **强制非对称签名验证**：
   - 更新 Manifest 必须由离线可信发布端进行**非对称密码学签名**（公钥内置并支持轮换策略），每个 Bundle 校验内容哈希与字节数，同时校验 `engineABI / schemaHashes / featureHash / minRuntime / contentVersion` 兼容性；**HTTPS 仅保护传输通道，绝不能替代 Manifest 签名**；以 `gameId + 渠道 + 平台 + 内容版本` 绑定签名范围，同时校验每个目标程序的 ABI、绑定与依赖摘要。仅同代内容可在当前壳热替换。ABI 或协议换代须走整包重建和安装。
3. **热更事务状态机与防崩溃回退**：
   - 状态流转：`Check -> VerifyManifest -> Download Staging -> VerifyPayload -> Prepare -> Trial -> Health Check -> Commit / Rollback`。
   - **准备**。下载前先验证清单的签名、目标、版本和大小上限，下载后再核对实际字节与摘要。在独立目录准备候选 Manifest 与依赖闭包。限制同时驻留的旧版、候选、解码缓存和临时文件。活动记录绑定内容摘要、安全版本与提交代次（存档配对已按 [ADR-0016](./adr/0016-drop-save.md) 移出）。
   - **试运行**。在隔离 World 启动并验证脚本绑定、首场景与必要 UI。试运行禁止真实支付、发奖、云写入或覆盖活动内容。失败释放候选，旧内容仍须可运行。
   - **发布**。在安全点通过原子替换提交完整的内容版本记录，按宿主实际确认级别报告。确认后才放开活动切换。旧资源等 GPU 围栏与读者退出再释放。提交结果不明时先核对活动摘要，再决定继续或回退。
   - [配对提交模型](../engine/packaging/paired_commit.hpp)用预期提交代次区分相同内容的多次安装。写凭据前断电继续旧批次，写凭据后按实际落盘记录校验并切换槽。未知代次不确认成功，代次耗尽时禁止启动新批次。此次追加字段改变试运行标记与内存存储的布局，需重编直接使用方，未改变配对记录和正式包格式。内存故障模型只验证状态转换。
- **恢复**。试运行前标记候选和启动批次，达成健康条件后清除。按 Profile 登记连续失败阈值。残留标记仅代表异常中断，见[诊断](./diagnostics.md)。自动恢复先校验签名、吊销与可信最低安全版本（MinSecurityVersion）。候选的 Manifest 无权降低既有安全下限。若旧版本被吊销，进入修复界面，禁止自动切回不安全版本。无可信单调存储时明确离线防回滚能力的局限。
   - **验证**。在下载、校验、健康检查与切换提交前后分别注入中断，预期恢复完整旧版或完整候选版。另验旧版已吊销、空间耗尽、签名错误与健康检查超时。记录更新失败和恢复结果两项。灰度策略归外部发布服务，引擎不存发布私钥。

---

## 7. 商业化与原生能力桥（`IPlatformExtension` SDK Bridge 标准）

账号登录、内购支付（IAP）、激励视频广告、社交分享、排行榜、震动、成就、权限与隐私合规弹窗，**严禁硬编码进入引擎 `core / scene / platform`**，全部封装为 `plugins/platform_sdk/<vendor>/` 独立扩展：

```cpp
namespace nova::ext {

struct ExtensionDescriptor {
    StringView id;               // 稳定插件 ID（如 "wx_minigame_sdk", "apple_storekit"）
    uint32_t         abiVersion = 1;
    uint32_t         targetMask = 0;   // 支持平台位掩码
    uint64_t         capabilities = 0; // Login / IAP / RewardedAd / Share / Haptics / PrivacyConsent
    StringView privacyManifestPath;
};

class IPlatformExtension {
public:
    virtual ~IPlatformExtension() = default;
    virtual ExtensionDescriptor Describe() const = 0;
    virtual Result<void>        Init(const ExtensionContext& ctx) = 0;
    virtual void                OnLifecycle(LifecycleEvent ev) = 0;
    virtual void                Shutdown() = 0;
};
// 标准化业务桥接（通过类 GDExtension 纯 C ABI + 异步事件暴露给 daScript）：
// LoginAsync / PurchaseAsync / RestorePurchasesAsync / ShowRewardedAdAsync / ShareAsync / RequestConsentAsync

} // namespace nova::ext
```

- **跨平台 C99 动态原生插件加载器与事务热升级（Wave 3 `551cd75`）**：在 [nova_extension_loader.h](../engine/extension/nova_extension_loader.h) / [nova_extension_loader.c](../engine/extension/nova_extension_loader.c)（[engine/extension/CMakeLists.txt](../engine/extension/CMakeLists.txt)）提供零 STL 的纯 ISO C99 动态库加载契约：Win32 使用 `LoadLibraryW` / `GetProcAddress` / `FreeLibrary`，POSIX（Linux / macOS / Android）使用 `dlopen(RTLD_NOW | RTLD_LOCAL)` / `dlsym` / `dlclose`，而 **Emscripten/WASM 与 iOS 静态目标一律失败关闭返回 `NOVA_EXT_ERR_UNSUPPORTED`**（严守 §6.2 商店与静态链接红线）。支持加载前校验钩子 `NovaDynamicPluginValidateFn`（可用于摘要/签名门禁）及 `NovaDynamicPlugin_LoadIntoHost` / `LoadIntoSlot` / `UpgradeInHost` 事务性热升级（仅在提交成功后释放旧库句柄，任何失败或回滚均立即关闭候选句柄，保障零 OS 句柄泄漏）；实测覆盖真实 Windows DLL 热升级回归 [test_dynamic_plugin_loader.cpp](../engine/extension/tests/test_dynamic_plugin_loader.cpp)（[test_plugin_v1.c](../engine/extension/tests/test_plugin_v1.c)、[test_plugin_v2.c](../engine/extension/tests/test_plugin_v2.c)）。
- **跨语言桥接安全**：Web JS Bridge 与原生候选桥（JNI / ObjC++ / ArkTS） 一律使用类型化消息，携带 **`requestId + sessionGeneration + cancel/timeout`**，保证单次回调完成；异步数据按 [PAL §4.1.1](./platform.md) 申请短期写入票据，扩容后重新取得视图。构建清单注明内存参数，固定容量和可增长档分别报告。
- **缺省与 Mock 治理**：目标平台未安装对应 Provider 时明确返回 `Unsupported`；桌面开发与 Headless 自动挂接 `MockPlatformSDKPlugin` 供开发者和 `AI Probe` 本地闭环测试，且 **Mock 标记必须在导出清单与真机测试报告中显式可见**，严禁误入生产发行包。
- **支付、广告与隐私合规红线**：
  - **内购发货零信任客户端**：客户端仅发起支付与回传交易凭证，必须由服务端验单、走**幂等发货账本**并支持“恢复购买（Restore Purchases）”；广告奖励按可信确认策略发放；
  - 权限按需申请，地区隐私/跟踪/广告同意（Consent）走扩展层处理；所有日志与崩溃上报严格脱敏，引擎核心不存任何渠道密钥。

---

## 8. CI 矩阵、SBOM 与发布门禁

[Godot Web 工作流](https://github.com/godotengine/godot/blob/4.5-stable/.github/workflows/web_builds.yml#L17-L36) 区分构建配置。Nova 的构建、验证、发布记录应核对相同的制品摘要和实际启用模块。仅清单、仅编译、专项执行和全量执行分别登记。

- **CI 矩阵**　按 [ADR-0024](adr/0024-four-platform-delivery.md) 覆盖 Windows、Android、iOS、Web（桌面与移动浏览器共用同一 Web 制品分测）四个正式交付与开发验证目标。Emscripten WASM CTest、Chrome WebGL2 与 Android NDK 工程回归按批次留证。Windows D3D12 已有开发包实测，iOS Metal 已有 [iPhone 12 开发签名 IPA 复验](../reports/ios-N03-device.md)。N04 逐端比对同版引擎、游戏输入、制品和设备证据，缺少的正式工具链锁、发行签发或设备测试逐项标为待验。各批次范围见 [R32 交接](../reports/r32-status.md)。
- **合规产物清单**：每次正式构建输出 **SBOM**、第三方开源与字体/商业库许可声明（如 Spine 商业许可提示）、`BuildId`、`build-manifest.json`、私有调试符号、测试报告与体积 Diff，并执行漏洞、密钥泄露与禁用 API 扫描及人工合规签核。
- **GA 核心准入门槛**（按目标与已声明功能适用，裁除的功能须用制品证明不存在，未实现的必需项不可标为不适用）：
  - 纯 2D 静态 Profile 经符号表验证零编译器、零 DebugDraw、零 `AI Probe` 残留；
  - 主包与分包全部低于锁定 `PlatformPolicy` 与项目预算；同一源码快照在本地隔离目录两次构建未签名内容哈希一致；
  - 热更新签名/同代契约/断电/磁盘满/防回滚/自动回退测试 100% 通过；登录/支付完成 Mock 与真实 Sandbox 端到端实测；
  - 持续记录冷启动耗时、下载字节、峰值 RSS/WASM、变体数、PSO Miss、更新失败率与构建可复现性。

> 其他原生产品的渠道政策只在评估对应产品时核对，不纳入当前 Web 验收。
