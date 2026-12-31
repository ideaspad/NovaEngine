# LBPORT-04 设备采集与离线复核

先按[构建与 APK 审计](README.md)核对 07 托管探针。保留该批次独立登记的 `build.json` SHA-256，作为下文的 `$pin`。构建及设备记录只用于 Android 托管 Activity。13 的 GLES3 和 Vulkan 仍按[平台验收](../../platform/android/README.md)分别核验。

## 真机采集

在项目根执行。先独占预约一台已授权的物理 ARM64 设备和 ADB 服务。每位复核人使用独立的仓外运行目录 `$run`，包含原始 `build.json` 和按其相对路径原样放置的已签名 APK。保留 APK，不重新构建或签名。以下命令会安装并卸载临时探针。

```powershell
$runner = 'tests/library/managed/android/run_android.py'
python -B $runner --run $run device --pin $pin --serial $serial --adb $adb --port $port --pause intent
```

默认 `--pause keyevent` 通过 HOME 键触发暂停。系统限制按键注入时，可显式选用 `--pause intent` 启动系统桌面。没有自动重试或切换。两个方式都须出现同一进程的暂停、恢复、新一代令牌与清理。旧回调不得进入新实例，有效回调须恰好一次。

通过后单独留存输出的 `device-*.json` 和首读 SHA-256，以及同名工具日志。JSON 保存本轮选定的序列号、服务端口、暂停方式、启动随机标记和依次成功返回的命令及原始输出。安装路径以构建清单中的相对路径记录，便于在另一个目录只读复核。日志含设备标识，仅在约定的交证范围内保存。失败时保留日志，核实清理情况后另起一轮。

## 仓外重放

使用采集时另外保存的 `$tracePin`、构建时的 `$pin` 及预约时的 `$serial`。仅传递源文本日志、缺失独立摘要或序列号不符时，保留缺项。此前仅有文本日志的历史批次沿用原有证据，不补造新格式记录。

```powershell
python -B $runner --run $run replay --pin $pin --serial $serial --trace $trace --trace-pin $tracePin
python -B -m unittest discover -v -s tests/library/managed/android -p 'test_*.py'
```

重放不执行记录中的命令。它从固定脚本推导期望顺序，复核构建身份、APK 字节、包内传输库、物理设备属性、启动标记、PID、六条生命周期事件与卸载结果。通过时输出 `MATCHED_OFFLINE_ONLY` 和 `deviceExecution=not_run`。这项检查不能证明记录产生于独立真机实测。正式验收仍需采集者与独立复核人对同一制品分别实跑。
