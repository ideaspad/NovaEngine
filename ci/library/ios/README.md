# iOS Metal 集成作业与 Mac 交接手册（LBSHIP-02）

对应 [LBSHIP-02](../../../specs/010-library/work.md)，基线遵循 [ADR-0031](../../../docs/adr/0031-ios-metal-baseline.md) 与[平台交付矩阵](../../../docs/architecture/target/platforms.md)。前置为 `LBPORT-03`（07 iOS 托管样本真机签收）及 06、10、12。交接源码包可单独执行下列步骤。平台交付矩阵、签名规范、N03 和完整证据索引在主仓查阅。

> **状态边界（`MAC-HANDOFF-REQUIRED`）**：Windows 与 Linux 宿主机仅可执行离线契约与包体结构检查；调用 [platform_ios.py](../../../tools/project_builder/nova_builder/platform_ios.py) 在非 Apple Silicon macOS 上会显式失败关闭并输出 `MAC-HANDOFF-REQUIRED`。当前不宣称任何 macOS / Xcode 27 编译通过、签名分发或物理 iPhone / iPad 真机运行结论。

## 受控 Mac 构建前置

按 [ADR-0031](../../../docs/adr/0031-ios-metal-baseline.md) 与 [Mac 交接规范](../../../reports/handoff-mac-device-signing.md) 准备独立仓外目录与受控工具链：

- **宿主机与工具链**：Apple Silicon Mac（`arm64`）、macOS Tahoe 26.6+、Xcode 27+（拒绝 Xcode 26 及更早版本）、`iPhoneOS` 真机 SDK（拒绝 `iPhoneSimulator`）、CMake 3.24+、Ninja、Python 3.11+。
- **目标与图形基线**：单一 `arm64` iPhoneOS 目标三元组 `arm64-apple-ios15.0`，`MinimumOSVersion=15.0`，原生 Metal 单后端（Apple3 功能集合、MSL 2.4；禁止 OpenGL ES 或 MoltenVK）。
- **托管工作负载**：构建 `managed` 变体时另需 `.NET 10` SDK 及 `net10.0-ios` / `ios-arm64` 离线静态 AOT 工作负载；构建 `native`（无 VM）变体不需要 `dotnet`。
- **签名凭据**：签名证书与描述文件仅保留在受控 Mac 钥匙串与仓外配置中，严禁入库或写入日志。

## 从已验源码包准备四份内容

先用独立可信的[接收端校验器](../../../tests/library/platform/ios/README.md#生成和复核独立源码包)与单独收到的归档摘要验包。进入解包根目录，在 Bash 中将 `RUN` 设为已登记且尚未创建的仓外绝对路径，`MANIFEST_PIN` 为验包返回的 `manifestPin`。以下第一段可在非 Apple 主机运行，Python 3.11+ 即可生成内容。命令中的 `python3` 在 Windows 可换成 `python`。

```bash
set -eu
mkdir "${RUN:?}"
ios=tests/library/platform/ios
python3 -B "$ios/check_mac_handoff_bundle.py" verify --repo-root . \
  --manifest handoff.json --pin "${MANIFEST_PIN:?}"
python3 -B "$ios/prepare_content.py" --out "$RUN/cook" > "$RUN/content-receipt.json"
inputs="$RUN/cook/inputs"
read_key() {
  python3 -B -c 'import json,sys
with open(sys.argv[1], encoding="utf-8") as f:
    value = json.load(f)
for key in sys.argv[2:]:
    value = value[key]
print(value)' "$@"
}
python3 -B "$ios/prepare_content.py" --verify "$inputs" \
  --pin "$(read_key "$RUN/content-receipt.json" contentPin)"
python3 -B "$ios/build_sdk.py" --plan-only --out "$RUN/provider" > "$RUN/plan.json"
```

[prepare_content.py](../../../tests/library/platform/ios/prepare_content.py) 复用本目录对应的四包联测输入。P 使用 V05 的 2×2 原图，Q 使用任务 13 跨端回放的 4×4 绿色图。两档内容分别为 development ABI 1 和 shipping ABI 3。同档两份内容的兼容摘要与构建标识一致，内容版本不同。保留 `cook/work` 供核查。跨机转交只复制整个 `inputs` 目录，单独传递 `contentPin`。接收方把 `inputs` 变量指向新目录，用独立收到的摘要重新执行 `--verify`。四个工程文件在 `inputs/project`，各档的 `p` 和 `q` 目录是已烘焙内容。它们不包含可执行应用。

## Mac 端探针及四包构建

在受控 Mac 上先按[探针说明](../../../probes/library_managed/ios/README.md)构建 LBPORT-03，单独保存[探针日志与 v2 回执](../../../tests/library/managed/ios/README.md)。它与下面四个应用的设备证据分开核验。探针编译时将 `engine/library/public` 与 `tests/library/embed/contract` 加到头文件搜索路径，使用 C++20。复制探针项目时同级保留 `shared/Transport.cs`。发布时避免向解包树写入 `bin` 和 `obj`。

以下命令沿用上一段的变量与函数。先选中受控 Xcode 27+ 并配置本地 .NET 10 iOS 工作负载。示例只生成待签包，不会连接设备。为已获授权的安装构建时，按各档签名方案在对应的 `build` 调用中传入 `--bundle-id`、`--signing-identity`、`--provisioning-profile` 和 `--entitlements`，使用另一套全新输出。禁用命令回显，凭据不写入交接包。签名会改变 IPA 的字节，核验和日志采集必须使用最终安装包及对应回执。

```bash
python3 -B "$ios/build_sdk.py" --out "$RUN/provider" > "$RUN/sdk-receipt.json"
sdk_pin=$(read_key "$RUN/sdk-receipt.json" sdkPin)
python3 -B "$ios/build_sdk.py" --verify-only "$RUN/provider" --pin "$sdk_pin"
kit="$RUN/kit"
python3 -B tools/project_builder/nova_platform.py export --target ios \
  --sdk "$RUN/provider/sdk" --sdk-pin "$sdk_pin" --out "$kit" > "$RUN/kit-receipt.json"
kit_pin=$(read_key "$RUN/kit-receipt.json" kit)
apps=()
for profile in development shipping; do
  p_pin=$(read_key "$inputs/content.json" profiles "$profile" p delivery)
  q_pin=$(read_key "$inputs/content.json" profiles "$profile" q delivery)
  for language in native managed; do
    package="$RUN/$profile-$language"
    args=(--backend metal)
    if [ "$language" = managed ]; then args+=(--dotnet "$(command -v dotnet)"); fi
    python3 -B "$kit/nova_platform.py" build --kit-pin "$kit_pin" \
      --project "$inputs/project" --language "$language" --profile "$profile" \
      --base "$inputs/$profile/p" --base-pin "$p_pin" \
      --alternate "$inputs/$profile/q" --alternate-pin "$q_pin" \
      "${args[@]}" --out "$package" > "$package.json"
    pin=$(read_key "$package.json" receipt)
    python3 -B "$kit/nova_platform.py" verify --package "$package" --pin "$pin"
    python3 -B "$ios/verify_ipa.py" --package "$package" --pin "$pin"
    apps+=(--app "$package" "$pin")
  done
done
python3 -B "$ios/check_ios_matrix.py" --kit "$kit" "$kit_pin" --project "$inputs/project" \
  "${apps[@]}" --out "$RUN/matrix.json" --handoff-out "$RUN/mac-checklist.json"
```

保留原始 SDK 和 kit 回执、四个完整构建目录及独立记录的摘要。后续依据[采集步骤](../../../tests/library/platform/ios/README.md#场景切换和结束采集)和[设备矩阵](../../../tests/library/platform/ios/DEVICE_MATRIX.md)交付日志、元数据、测量及缺测项。

## 离线复核要点

在受控 Apple Silicon Mac 的全新仓外目录依次完成（输入布局与通用回执流程见[外部工程说明](../../../tests/library/platform/README.md)）：

1. 使用 `iPhoneOS` SDK 编译安装 `runtime`、`modules`、`ship`（Halo）、`language`（`platform=ios`、`abiVersion=1`、`callConvention=cdecl`）、`world`、`resources`、`resources/ship` 及 `graphics/metal/{dev,ship}`，并冻结 `sdk.json` 摘要。开发与发行包分别从对应前缀链接两份资源静态库。
2. **构建四组标准变体**：通过 [platform_ios.py](../../../tools/project_builder/nova_builder/platform_ios.py) 分别构建 `development`/`shipping` × `native`（无 VM 静态链接 `libnova_ios_host.a` → `NovaGame.ipa`）与 `managed`（`net10.0-ios` / `ios-arm64` 静态链接 `libnova_ios_host.a` 与同源 `Game.cs` → `NovaGame.ipa`）。
3. **静态合规与发行隔离核验**：对每份 `NovaGame.ipa` 与 `receipt.json` 执行离线验包（`tests/library/platform/ios/verify_ipa.py`）与构建器内置核验，确认：
   - 单切片 64 位 `arm64` Mach-O（`0xFEEDFACF` + `CPU_TYPE_ARM64`）、`LC_BUILD_VERSION` 指向 `PLATFORM_IOS` 且本基线包 `minos=15.0`，与 `Info.plist` 一致。
   - App Store 静态唯一规则：仅链接 `/System/Library/Frameworks/`（含 `Metal`、`UIKit`、`Foundation`、`QuartzCore`）与 `/usr/lib/`，零 `.dylib`、零内嵌 `.framework`、零 `LC_RPATH`、零 `OpenGLES`/`MoltenVK`；
   - `native` 无 VM 包不含 `.dll`/CoreCLR/Mono 产物，`shipping` 包不含 `sources.json`、开发观察符号（`novaInspect`/`NovaTrace`）与本机路径，且内嵌 `p/`、`q/` 资产与二进制内 `buildId`/清单摘要一致。

## 物理真机验收边界

离线构包与 Mach-O/IPA 核验仅证明静态编译、链接隔离与包体完整，不构成真机验收或发行批准。关闭 `LBSHIP-02` 须在独占预约的物理 iPhone / iPad 上按 [N03 验收矩阵](../../../docs/engineering/RENDERING_ACCEPTANCE.md#ios-metal-兼容性) 与 [iOS 运行壳说明](../../../shells/ios/README.md) 分别完成：

- **分代覆盖**：Xcode 27 直接连接调试从 iOS 17 起；iOS 15.x / 16.x 真机须通过兼容的签名分发独立安装并留存设备端记录与缺测项，不得以高版本调试机或模拟器外推低版本覆盖；Apple2 设备（如 iPad mini 4）须明确拒载。
- **实机场景**：验证触摸、触摸取消、屏幕旋转与安全区、电话/系统中断、切后台与恢复后首触、Metal 显示目标重建与退出清理，并经独立复核签收。
