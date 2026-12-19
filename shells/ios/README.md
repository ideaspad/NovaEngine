# N03 · iPhoneOS / Metal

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
