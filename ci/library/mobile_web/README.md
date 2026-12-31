# 移动浏览器同包集成作业（LBSHIP-05）

对应 [LBSHIP-05](../../../specs/010-library/work.md)。前置为 `LBPORT-02`（07 移动浏览器样本）与 `LBSHIP-03`（桌面 Web 冻结制品）。本作业严禁重编或替换站点文件，必须绑定 `LBSHIP-03` 签收的同一份 `matrix.json` 与四组 Web 制品。

## 07 传输探针复核

`LBPORT-05` 桌面浏览器与 `LBPORT-02` 物理 Android Chrome 使用 07 的同一份 `manifest.json` 和 `publish/wwwroot`。这份清单只对应托管传输探针。离线结果将桌面记录标为 `desktop`，保留原始用户代理以区分 Chrome 与 Edge。13 的四档部署另按[同版交接流程](../../../tests/library/platform/mobile_web/DESKTOP_HANDOFF.md)核对。

以下命令只读已有记录。使用采集时另行保存的清单与回执 SHA-256，保留每轮的 `receipt.json` 和 `response.json`。第一条核对桌面，第二条核对手机。缺少相应输入时保留该端缺项。

```powershell
$probe = 'tests/library/managed/web/run_web.py'
python -B $probe --out $probeRoot --manifest-pin $manifestPin --source-pin $sourcePin --verify-receipt "$desktopRun/receipt.json" $desktopPin
python -B $probe --out $probeRoot --manifest-pin $manifestPin --source-pin $sourcePin --verify-receipt "$phoneRun/receipt.json" $phonePin --android-serial $serial
python -B tests/library/managed/web/test_receipt.py -v
```

可选参数 `--source-pin` 使用独立保存的 `sources.json` 摘要，对照归档中 `source/` 下的各份源码副本。核对范围不包括从源码重新构建。缺少这些历史副本时可省略该参数，输出中不会给出源码核对结果。

新采集的手机回执还绑定同目录的 `android.json`。运行器先核对授权状态、物理 ARM64 设备和 Chrome 包版本，再建立端口映射。移动端复用已冻结站点时，给原来的 `--reuse` 命令追加 `--manifest-pin $manifestPin`。旧手机记录若缺少该设备绑定，应保留历史结论与原件，不能据此报告新批次通过。离线核对成功只表示 `MATCHED_OFFLINE_ONLY`，不启动浏览器或 ADB。

## 离线预检

无需真机即可在项目根验证校验器、负例拦截与当前冻结桌面矩阵绑定：

```powershell
python -B tests/library/platform/mobile_web/test_mobile_web.py -v
python -B tests/library/platform/mobile_web/test_preflight.py -v
python -B tests/library/platform/mobile_web/test_ios_safari.py -v
python -B tests/library/platform/mobile_web/run_preflight.py --matrix "$matrix" --matrix-pin $pin --adb "$adb" --idevice-id "$ideviceId" --json --out "$fresh"
if ($LASTEXITCODE -notin 0, 2) { throw '预检执行失败，查看首轮输出' }
```

这里的 `$matrix` 是桌面交接的四包 Web 矩阵，`$pin` 来自独立记录，`$fresh` 是不存在的报告路径。设备发现工具可由 PATH 提供。使用上述显式路径时，`$adb` 指向 adb，`$ideviceId` 指向 idevice_id。ADB 服务在独立端口时追加 `--adb-port`。iOS 枚举执行 `idevice_id -l`，需要主机能读取 USB 设备列表。区分工具不存在、读取失败和空列表。读取设备列表不会产生会话证据。返回 2 表示仍受阻，须检查各项原因和 `hostToolingReady`。

Safari 采集和回放核对物理 UDID。与 iOS 原生入口相同，使用 40 个十六进制字符，或 8 个十六进制字符、连字符和 16 个十六进制字符。旧的截断示例不可当作证据。使用 devicectl 时须唯一匹配，核对硬件 UDID、配对状态和 arm64 或 arm64e 架构。

## 分端实机执行

1. **Android Chrome**：在已独占预约并完成 USB 调试授权的物理 Android 手机上，使用 [run_android_chrome.py](../../../tests/library/platform/mobile_web/run_android_chrome.py) 投放冻结包，依次完成 4 组（`development/native`、`development/managed`、`shipping/native`、`shipping/managed`）实测并留存 `session.json` 与首读摘要。
2. **iOS Safari**：在可访问同一冻结 `app/` 字节的物理 iPhone / iPad Safari 上完成同样 4 组实测（触摸、触摸取消、旋转、切后台恢复、WebGL2 上下文丢失与恢复、恢复后触摸换色与退出清理），留存 `session.json` 与首读摘要。
3. **统一门禁核验**：按 [移动浏览器验收说明](../../../tests/library/platform/mobile_web/README.md)执行 `verify_mobile.py verify-gate`。仅一端有证时门禁保持 `BLOCKED`，不得合并或外推至另一端。
