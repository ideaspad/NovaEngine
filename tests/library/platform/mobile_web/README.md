# 移动浏览器同包验收工具（LBSHIP-05）

适用范围为 SPEC-010 的 `TASK-010-13`、`LBSHIP-05`、`FR-010-13` 和 `TEST-010-13`。验收口径见[平台矩阵](../../../../docs/architecture/target/platforms.md)与[桌面 Web 验收](../web/README.md)。

本目录只验证与 `LBSHIP-03` **完全同一套冻结 Web 制品**（`matrix.json` 及其 4 个标准 Web 包：`development/native`、`development/managed`、`shipping/native`、`shipping/managed`），不重新编译站点，不接受桌面仿真、无头浏览器、软件 WebGL 或缺任一真机的部分通过。

## 离线自检与矩阵绑定

在项目根使用 Python 3.11+ 运行：

```powershell
python -B tests/library/platform/mobile_web/test_mobile_web.py -v
python -B tests/library/platform/mobile_web/verify_mobile.py check-matrix `
  --matrix F:/NovaRuns/SHIP27/desktop-w2-b3/matrix.json `
  --matrix-pin 7d3c6ee8517a18310e8a46843c12a6c97a6f18ee3d431930c8c1130b2f632ec1
```

## 物理 Android Chrome 站点投放

先将冻结桌面包解包到独立仓外目录，在已获 USB 调试授权并独占预约的物理 Android 设备上，通过内存核验后的本地回环 HTTP + `adb reverse` 投放站点：

```powershell
python -B tests/library/platform/mobile_web/run_android_chrome.py `
  --matrix F:/NovaRuns/SHIP27/desktop-w2-b3/matrix.json `
  --matrix-pin 7d3c6ee8517a18310e8a46843c12a6c97a6f18ee3d431930c8c1130b2f632ec1 `
  --package-key web/shipping/managed `
  --package-dir <仓外解包目录> `
  --adb <adb.exe 路径> `
  --serial <独占设备序列号> `
  --out <仓外输出目录>/http.json
```

程序在退出时自动移除该端口的 `adb reverse` 并关闭本地 HTTP 服务。

## 门禁复核

收集 Android Chrome 与 iOS Safari 各自 4 个冻结包的独立 `session.json` 及首读 SHA-256 后，运行门禁校验：

```powershell
python -B tests/library/platform/mobile_web/verify_mobile.py verify-gate `
  --matrix F:/NovaRuns/SHIP27/desktop-w2-b3/matrix.json `
  --matrix-pin 7d3c6ee8517a18310e8a46843c12a6c97a6f18ee3d431930c8c1130b2f632ec1 `
  --session <android_dn.json>=<sha256> `
  ...
```

- 仅当 **Android Chrome** 与 **iOS Safari** 均在真实硬件设备上通过全部 4 组冻结包（逐件 HTTP 摘要一致、真实触摸与取消、横竖屏旋转重建、页面隐藏恢复、`webglcontextlost`/`webglcontextrestored` 后设备代次递增及恢复后有效触摸换色、发行档无 `novaInspect`/`sources.json`、干净退出）时，返回 `verdict: "PASSED"`（退出码 `0`）。
- 缺任一端或任一包时返回 `verdict: "BLOCKED"`（退出码 `2`）；伪造、篡改或桌面仿真返回退出码 `1`。
