# iOS 托管传输探针离线校验器（LBPORT-03）

对应 [LBPORT-03](../../../../specs/010-library/work.md)，遵循 [ADR-0031](../../../../docs/adr/0031-ios-metal-baseline.md) 与 [iOS Mac 交接手册](../../../../ci/library/ios/README.md)。共用跨端 `V04` 传输契约 [Transport.cs](../../../../probes/library_managed/shared/Transport.cs)、[nova_transport.cpp](../../../../probes/library_managed/shared/nova_transport.cpp) 与 [vectors.h](../../embed/contract/vectors.h)。

> **状态边界（`HOST CONTRACT ONLY / PASSED_OFFLINE_ONLY / MAC-HANDOFF-REQUIRED`）**：本目录脚本仅在宿主机执行静态工程契约与回执格式离线校验，输出固定为 `PASSED_OFFLINE_ONLY` 与 `macHandoffRequired=true`。当前不宣称任何 Apple Silicon macOS / Xcode 27+ 编译、签名或物理 iPhone / iPad 真机运行结论。

## 离线自检

运行自包含单元测试、负例篡改与还原验证：

```powershell
python -B tests/library/managed/ios/test_probe.py -v
```

## 探针源码与真机回执校验

使用 [check_probe.py](check_probe.py) 离线校验 `probes/library_managed/ios/` 工程契约及 `nova.library.managed.ios.probe.v1` 回执：

```powershell
python -B tests/library/managed/ios/check_probe.py --probe-dir probes/library_managed/ios --json
python -B tests/library/managed/ios/check_probe.py --probe-dir probes/library_managed/ios --receipt <receipt.json> --pin <sha256> --out <report.json>
```

校验器强制执行以下门禁：

- **NativeAOT 静态基线**：`TargetFramework=net10.0-ios`、`RuntimeIdentifier=ios-arm64`（拒载 Simulator）、`SupportedOSPlatformVersion=15.0`、`PublishAot=true`、`UseInterpreter=false`、`PublishTrimmed=true`、`NativeReference` 仅允许 `Kind=Static`（零 `.dylib`/动态框架/动态代码生成）。
- **物理真机准入**：拒绝 Simulator、非 `arm64`、iOS `< 15.0`、Xcode `< 27.0` 及 `Apple2` 设备（如 `iPad5,1` / iPad mini 4）。
- **V04 64 位传输对等与旧回调拦截**：核对 `vectors=22`、`pointerBits=64`、`batchBytes=48`、`resultBytes=12`、`staleCallbacks=0`、`callbacks=1`、新旧实例代次分离及暂停恢复后 `staleCallbacksDelivered=0`。
- **路径与解析安全**：`.resolve()` 前执行符号链接/NTFS 重解析点检查、拒绝 Windows 盘符相对路径与 JSON 重复键/`NaN`/`Infinity`，`--out` 独占写入不覆盖既有文件。
