# LBPORT-03 iOS 托管传输探针（NativeAOT / arm64）

对应 [SPEC-010 LBPORT-03](../../../specs/010-library/work.md)、[V04 公共样本契约](../../../specs/010-library/contracts/language-sample.md)、[语言接入规格](../../../docs/architecture/target/language.md) 与 [ADR-0031](../../../docs/adr/0031-ios-metal-baseline.md)。

> **状态边界（`HOST CONTRACT ONLY / MAC-HANDOFF-REQUIRED`）**：本目录仅包含 iOS 托管探针源码与工程定义。Windows 与 Linux 宿主机仅可执行离线工程核验与语法检查，无法编译 `net10.0-ios` 或在物理 iPhone / iPad 上运行。当前不宣称任何 macOS / Xcode 27 编译通过、签名分发或真机验收结论；`LBPORT-03` 在物理设备独立复核前保持未通过/待交接状态。

## 构成与契约

本探针复用与其他三端完全相同的 [Transport.cs](../shared/Transport.cs) 与 [nova_transport.cpp](../shared/nova_transport.cpp)（22 条 `V04` 批量传输向量与一次异步完成回调），不引入完整渲染壳：

- [NovaIosProbe.csproj](NovaIosProbe.csproj)：
  - `TargetFramework=net10.0-ios`、`RuntimeIdentifier=ios-arm64`、`SupportedOSPlatformVersion=15.0`（与 [ADR-0031](../../../docs/adr/0031-ios-metal-baseline.md) 一致，内置 `ValidateNovaIosProbeBaseline` 目标拒绝模拟器与部署下限漂移）；
  - `PublishAot=true`、`PublishTrimmed=true`、`UseInterpreter=false`、`AllowUnsafeBlocks=true`，静态链接 `$(NovaProbeLibrary)`（`Kind=Static`、`ForceLoad=True`，零 `.dylib` / 动态框架 / JIT / 动态代码生成）；
  - 通过 `<DirectPInvoke Include="__Internal" />` 与 `<DirectPInvoke Include="nova_transport" />` 静态绑定原生探针导出符号。
- [Program.cs](Program.cs)：
  - `[assembly: SupportedOSPlatform("ios15.0")]`，`Program.Main` 显式通过 `[DynamicDependency]` 保留 `Transport`、`AppDelegate`、`ProbeViewController` 及 `[UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]` 回调，防止 NativeAOT 裁剪丢失入口；
  - 前台启动运行全部 22 条 `V04` 向量（`vectors=22`、`pointerBits=64`、`batch=48`、`result=12`、`staleCallbacks=0`、`callbacks=1`）并打开原生令牌；
  - 退后台时调用 `NovaProbeClose` 释放旧令牌，恢复前台后重新运行 `V04` 并打开新令牌，对旧令牌重放两次 `NovaProbeDispatch` 必须返回 `Stale (3)` 且 `staleDelivered=0`，再向新令牌派发一次有效完成并验证 `resumedCallbacks=1`，退出时清理并输出 `destroyed`。

## 受控 Mac 构建与物理真机验收

在 Apple Silicon Mac（macOS Tahoe 26.6+、Xcode 27+、`.NET 10` iOS 静态 AOT 工作负载，前置环境见 [iOS Mac 交接手册](../../../ci/library/ios/README.md)）的独立仓外目录执行：

1. 使用 `iPhoneOS` 真机 SDK（`-target arm64-apple-ios15.0`，禁止模拟器）将 `engine/library/src/runtime.cpp`、`tests/library/embed/contract/v04.cpp` 与 `probes/library_managed/shared/nova_transport.cpp` 编为静态库 `libnova_transport.a`。
2. 以 `-c Release -r ios-arm64 -p:NovaProbeLibrary=<path/to/libnova_transport.a>` 发布 `NovaIosProbe.csproj`，核验产物为单切片 `arm64` Mach-O 且零 `.dylib` / 动态框架。
3. 在物理 `arm64` iPhone / iPad（拒绝模拟器及 `iPad mini 4` 等 Apple2 机型；iOS 17+ 可用 `xcrun devicectl`，iOS 15.x / 16.x 按 ADR-0031 走兼容签名分发与设备端日志采集）运行一次前台启动 → 切后台暂停 → 回前台恢复 → 退出的完整周期，留存 `NOVA_LB03` 设备日志与收据交独立复核。
