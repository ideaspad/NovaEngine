# N03 · iPhoneOS / Metal

## 首次挂载与重置

按 [ADR-0032](../../docs/adr/0032-runtime-transactions.md)，首次启动由 `native::Prepare` 填充配置。`InitializeWithPackage` 在内核发布后、首次关卡构建及脚本 `on_reset` 前同步挂载一次。回调先绑定设备支持的表现后端，再调用 `native::Ready` 登记项目内容。挂载或重置失败时不通知 Boot，保留错误码和位置，依次关闭运行时、原生包和设备。设备恢复只重绑设备与表现后端，不重挂包。需用同代 Runtime2D、原生包和壳重新构建。

Arena 开发调用方的回放由可交互的显示帧驱动，没有独立定时器。真机复核要分别注入资源登记失败和首次重置失败，确认没有 QA 操作或首帧通知残留。重试成功后检查首帧资源、候选后端与重建设备后的单次回放。主机测试覆盖挂载顺序、拒绝、重试和回放节拍。

## N03-M06/M09 单次发射的计算与绘制

默认基础包保持原四阶段。签名清单的 `presentationProfile` 为 `enhanced` 且开启计算时，除 `CpuOnly` 外，归档程序通过已锁定的 Slang、SPIR-V、SPIRV-Cross、MSL 和 Xcode 工具链生成额外的三阶段 NVSH v2，嵌入本次壳二进制。私有库位于归档目录的 `metal-compute/`。请整套重建同代壳和游戏，保留导出回执和独立采集记录。不要复用前次生成头或把主机转译通过写成实机验收。

当前增强档消费 [LiveVfxBackend](../../engine/runtime_2d/presentation/vfx/live_vfx_backend.hpp) 接受的 NEF1 单次发射 Quad 和 C18-B 定时单粒子 Quad 或固定锚点尾带。计算和顶点阶段共享一个实例缓冲区，直接实例化与单条索引间接绘制均写入预乘透明颜色附件。只有离线包、设备能力、入口、资源映射与 PSO 均通过才能装配 GPU 回调。缺少设备能力时 `Auto` 由表现层重新选路，`ForceGpu` 拒绝不可用的必需路径，错库、损坏及无效映射都拒绝启动。该子集未覆盖通用 P19 多波压紧和跨步首次排空异步通知，亦未放行 M08 可选增强。

定时路径使用新版内核 `nova_burstComputeV2` 和 80 字节参数块，必须重新生成同代 NVSH。播放层负责停止发射和提交步。Metal 从绝对步重建固定锚点采样环，每次绘制最多重放 4096 个有效步，单个线程组共享 2 至 256 个点，按步先过期再采样。失败重试、回退及重建设备不依赖前一次提交后的历史页。此方案的实机成本需要单独测量。

## C15 输入与候选窗

原生编辑器只绑定一个非零 `TextInputGeneration()`。焦点或文档切换后旧回调失效。输入被容量限制拒绝时，原生字段保留待改文本，键盘上方显示警告、取消和完成。用退格修正，结束选词后点完成或按 Return 重试。取消会丢弃未提交内容。为避免显示口令，壳不回显或记录待改文本。光标按 drawable 像素除以视图缩放，限制在视图内，位置失效时回到默认锚点。

真机复测需覆盖拼音预编辑中切换输入框、超长提交后修正、取消后迟到的选词、切后台重开、实体键盘 Return、旋转后候选窗以及 iPad 浮动键盘。主机用例只验证编辑决策和几何换算。

### 主机复核

在仓库根设置好 `NOVA_SHADER_SDK`、`NOVA_SLANGC` 和 C++20 工具链。下列命令使用全新的仓外 `OUT`。第二步转译真实 Slang 并使用结构夹具验证封装。生成的测试文件只供第三步的 C++ 消费者读取，不能用来生成 IPA。

~~~sh
python -B -m unittest discover -s shells/ios -p "test_*.py"
python -B shells/ios/tests/check_burst_bundle.py --fixture-dir "$OUT/fixture"
cmake -S shells/ios/tests -B "$OUT/host" -DNOVA_BURST_TEST_FIXTURE="$OUT/fixture"
cmake --build "$OUT/host" --config Release --parallel 2
ctest --test-dir "$OUT/host" -C Release --output-on-failure
~~~

### iPhone 与 iPad 像素复核

在下文所述的 Mac 开发机上使用现成的测试签发配置。脚本默认生成独立开发归档。显式增加 `--install-and-run` 会在指定的配对设备上安装并启动开发包，替换同标识的测试应用。仅使用独立测试标识。需要设备支持 `devicectl`。

~~~sh
python3 -B shells/ios/device/check_burst.py --out "$OUT" --rmlui "$RMLUI_SOURCE_DIR" \
  --team "$TEAM" --bundle-id "$BUNDLE_ID" --device "$DEVICE" --install-and-run
~~~

读取 `device.log` 和 `receipt.json`。用 65 项输入覆盖 64 线程尾组，核对限速后的位置、Y 轴和过期透明像素。另在两条绘制路径分别核对 6 次尾带像素，覆盖出生前、采样间距、环绕覆盖、源死亡后保留、过期及步数回退。预期合计 16 次分派，直接与间接各 8 次，并成功呈现首帧。只在独立开发调用方中做同步读回。正式 Player 的项目挂载、降级、设备恢复、长稳与能耗另按 N03 和 P25 复核。

此目录提供主线程 UIKit 运行壳、CoreText 字形桥和离线归档入口。正式目标是 arm64 iPhoneOS，使用静态 Nano AOT、内嵌内容和 NVSH v2。引擎以 RGBA8 表示颜色，Metal 后端负责与 BGRA8 drawable 之间的附件映射。Runtime2D 当前的视口与输入共用坐标单位，壳把 UIKit 点、触摸位置和安全区统一换算为 drawable 像素，并以 DPR 1 交给 Runtime2D。

宿主在设备完成初始化后按 CADisplayLink 帧驱动。拿不到 drawable 时跳过这次显示回调。帧槽忙时保留图像，下一次仅重绘。退到后台、布局变化或设备丢失后，首次成功呈现前关闭输入，并取消旧触控。恢复时重挂静态资源并核对首绘 tick。设备重建连续失败三次后停止，不会自动切到其他图形后端。

## 可在 Windows 执行的检查

从项目根运行以下命令。

~~~powershell
python -B shells/ios/test_export_ios.py -v
python -B shells/ios/export_ios.py --help
~~~

测试覆盖模板叠加槽、版本编码、归档参数、签发配置、描述文件、签名缺失、文件摘要和 IPA 路径。它们不能代替 Apple SDK 编译、签发和真机验收。

## 在受控 Mac 生成候选

**N03-M01 主机与导出边界。** [导出工具](export_ios.py)、[工具链锁](../../tools/project_builder/nova_builder/toolchain_lock.py)、[CMake 入口](CMakeLists.txt)、[诊断包脚本](device/prepare.py)与 [Info.plist 模板](../../templates/ios/Info.plist.tmpl)已按 [ADR-0031](../../docs/adr/0031-ios-metal-baseline.md) 强制 iOS/iPadOS 15.0 起与 Xcode 27 起（拒绝 13/14、Xcode 26、空版本三元组与模拟器目标），并在导出与 IPA 内部独立核验工具版本、build、SDK、三元组、部署目标与 Mach-O `LC_BUILD_VERSION`。Windows 主机测试仅覆盖主机契约（HOST-ONLY）；实际 Xcode 27 归档、Apple 签名与物理真机验收需在受控 Mac 完成（MAC-HANDOFF-REQUIRED），按 [A0–A4](../../docs/engineering/RENDERING_ACCEPTANCE.md#ios-metal-兼容性)分验。Xcode 27 直接连接调试从 iOS 17 起，15、16 的签名安装与运行单独留证。

1. 在同一份源码快照准备 [RFC-0014 §2](../../docs/rfc/0014-native-graphics.md) 的受控实装清单与经独立核对的工具链锁。目标为 ios / Metal / release-2d-mobile / arm64 / Release。按 [ADR-0031](../../docs/adr/0031-ios-metal-baseline.md) 使用 Xcode 27 起的工具链，基线设 `minimumOS=15.0`、`platform.msl=2.4`，目标三元组为 `arm64-apple-ios15.0`。核对 `xcodebuild -version` 的产品版本，`platform.xcodeBuild`、`sdk.build` 分别取 Xcode 和 iPhoneOS SDK 的实际构建号。使用同一份锁定的 RmlUi 和 daScript 源树。实际选中的 Xcode 工具必须与清单一致。
2. 在实装清单的 dependencies 中以 dascript 和 rmlui 索引两份源码根目录，在 tools 中登记系统 xcrun、codesign、security 和构建所用的 cmake、xcodebuild、apple-clang、ld、metal、metallib 及离线 Shader 工具。归档前后均会复查受控输入。源码树摘要使用 [CI 快照](../../ci/verify_clean_build.py) 的口径。
3. 在本机钥匙串预置签名身份，并安装与 Bundle ID 精确匹配的签发描述文件。签发 JSON 仅含下表七个字符串字段。私钥、密码、签名种子均留在受控环境中。引擎清单 Ed25519 签名与 Apple 代码签名分开验证。

| 字段 | 取值来源 |
| --- | --- |
| bundleId | 已注册 App ID 的 Bundle ID |
| teamId | 开发团队的 10 位标识 |
| profileUUID | 已安装描述文件 UUID |
| certificateSHA1 | 描述文件允许的签名证书指纹，40 位大写十六进制 |
| method | 真机包用 release-testing。另支持 enterprise 和 app-store-connect，均只导出至本机 |
| version | 三段数字的用户版本 |
| buildNumber | CFBundleVersion 数字构建号，独立于 NovaBuildId |

4. 在仓外指定互不覆盖的全新输出目录。以下 shell 变量由构建机提供。第一步编译 Metal 库并生成签名内容与静态 C++ 输入，第二步按相同锁、外部信任公钥及独立签发配置生成 Xcode 工程、Archive、dSYM 和 IPA。

~~~sh
python3 -B tools/project_builder/nova_build.py export \
  --project "$PROJECT" --target ios --backend Metal --profile release-2d-mobile \
  --runtime-mode runtime-2d --native-package-dir "$NATIVE" --out "$PACKAGE" \
  --signing-key "$MANIFEST_SIGNING_FILE" --toolchain-inventory "$INVENTORY" \
  --toolchain-lock "$LOCK" --toolchain-sha256 "$APPROVED_SHA256"

python3 -B shells/ios/export_ios.py \
  --package "$PACKAGE" --native "$NATIVE" --inventory "$INVENTORY" --lock "$LOCK" \
  --sha256 "$APPROVED_SHA256" --trusted-key "$PUBLIC_KEY_HEX" \
  --signing "$SIGNING_JSON" --profile "$MOBILEPROVISION" \
  --dascript "$DASCRIPT_DIR" --rmlui "$RMLUI_SOURCE_DIR" --out "$ARCHIVE_ROOT"
~~~

目录内保留 configure.log、archive.log、export.log、NovaGame.xcarchive 与 candidate 子目录。只有在归档应用和导出的安装包均完成核验后才会写入 verified.json。检查日志和摘要，失败目录保留给诊断，重试使用新目录。签发材料和描述文件可能包含设备标识，归档应保存在受控位置。脚本不上传、不安装、不接受许可。

## 官方骨架扩展

启用官方 Spine 的项目需在原工具链实装清单中登记 `spine-cpp`，路径指向获批检出的 `spine-cpp/spine-cpp`。保留检出根目录的许可文件。归档从已核验的项目清单选择模式，版本、源码或许可不符时中止。未启用扩展的项目显式关闭 CMake 开关并清空目录。切换项目时请使用新输出目录。

归档器在配置后、归档后和导出后复核 CMake 缓存、清单与工具链。开启时 `verified.json` 的 `spine` 对象记录厂商提交、源码和许可摘要，不含本机路径。检查这些字段并在真机上核对角色动画、挂点和恢复。Windows 的参数测试无法验证 Xcode 链接或 Metal 绘制。

## 真机验收交接

使用与登记设备匹配的可安装包，保留设备型号、系统、构建号、包与工具锁摘要和 dSYM。按 [验收矩阵](../../docs/engineering/RENDERING_ACCEPTANCE.md) 逐项核对四角异色、裁剪、旋转与安全区、CJK 字形与输入法、双指取消、切后台和恢复首触、低内存、空 drawable、命令错误与恢复首绘、冷启及长稳。Metal 验证和内存诊断使用单独的开发配置。导出报告固定记录 physicalDeviceExecuted=false，真机记录独立保存。

## iPhone 开发签名回归

[设备测试入口](device/arena.cmake)单独链接 Runtime2D 的 Arena 测试调用方。在同一台 Mac 上准备 Xcode、iPhoneOS SDK、Metal 工具、CMake 3.31、Python 3.11+、锁定版 RmlUi 源码和着色器 SDK。设置 NOVA_SHADER_SDK 与 NOVA_SLANGC，将 SDK 的 bin 目录加入 PATH。设置 RMLUI_SOURCE_DIR、TEAM、BUNDLE_ID、DEVICE，分别指定源码目录、开发团队、独立开发包标识和已配对的开发设备。OUT 指向仓外尚不存在的目录。以下命令从仓库根运行，允许 Xcode 更新开发描述文件。已安装的同标识应用会被替换。

~~~sh
python3 -B shells/ios/device/prepare.py --out "$OUT"
cmake -S . -B "$OUT/xcode" -G Xcode \
  -DCMAKE_PROJECT_NovaEngine_INCLUDE="$PWD/shells/ios/device/arena.cmake" \
  -DCMAKE_SYSTEM_NAME=iOS -DCMAKE_OSX_SYSROOT=iphoneos -DCMAKE_OSX_ARCHITECTURES=arm64 \
  -DCMAKE_OSX_DEPLOYMENT_TARGET=15.0 -DCMAKE_CONFIGURATION_TYPES=Release \
  -DCMAKE_XCODE_ATTRIBUTE_SKIP_INSTALL=YES -DNOVA_TARGET=ios -DNOVA_BACKEND=Metal \
  -DNOVA_BUILD_RHI_BACKENDS=ON -DNOVA_BUILD_SHELLS=ON -DBUILD_TESTING=OFF \
  -DNOVA_SHIPPING=ON -DNOVA_DIAG_PROFILE_MODE=SHIPPING -DNOVA_BUILD_FOUNDATION_TESTS=OFF \
  -DNOVA_IOS_MIN_VERSION=0x000f0000 -DNOVA_MSL_VERSION=0x00020400 \
  -DRMLUI_SOURCE_DIR="$RMLUI_SOURCE_DIR" -DNOVA_IOS_TEMPLATE_DIR="$OUT/tpl" \
  -DNOVA_IOS_TEAM_ID="$TEAM" -DNOVA_IOS_BUNDLE_ID="$BUNDLE_ID" \
  -DNOVA_IOS_VERSION=1.0.0 -DNOVA_IOS_BUILD_NUMBER=1
xcodebuild -project "$OUT/xcode/NovaEngine.xcodeproj" -scheme NovaGame \
  -destination "platform=iOS,id=$DEVICE" -configuration Release -allowProvisioningUpdates \
  -derivedDataPath "$OUT/derived" -archivePath "$OUT/QA.xcarchive" archive
xcrun devicectl device install app --device "$DEVICE" "$OUT/QA.xcarchive/Products/Applications/NovaGame.app"
xcrun devicectl device process launch --device "$DEVICE" --terminate-existing --console "$BUNDLE_ID" -- -NovaQAReplay
~~~

在 iOS 16 及以上允许旋转的设备上，观察由竖屏转为横屏再回到竖屏，简体切换为繁体。日志应出现两次双指取消，分数从 0 到 10 再到 20，fatal 和 lost 为 0。回放将事件送入 Runtime2D，真机手势、候选框和系统输入法需要另外实测。省略最后的 `-- -NovaQAReplay` 可手动操作。这个调用方不包含项目脚本，也不生成发行验签记录。正式导出使用上面的独立签发流程，不能复用测试构建目录。
