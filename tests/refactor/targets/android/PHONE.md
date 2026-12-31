# RFPORT-02 · Redmi 冷启动采集与复核

[TEST-011-13](../../../../specs/011-refactor/tasks.md) · [更新契约](../../../../specs/011-refactor/contracts/updates.md) · [离线构建](README.md) · [应用入口](../../../../probes/refactor/targets/android/MainActivity.cs)

本轮使用已封存的 arm02 调试探针。APK 含固定的 Host、Binding、积分与 A，B、缺入口的 Missing 和修订版 B2 均在封包后准备。APK 无 INTERNET 权限，最后一次冷启动前须确认没有收件目录。网络状态保持原样，物理断网标为 `not_tested`。Android CoreCLR 的 XA1040 实验性提示仍适用。本轮不判断发布渠道资格、性能、断电耐久性或其他设备兼容性。

## 原始失败与目标校验

首轮在首帧验签后因 `target` 不符停止。诊断版保留校验，增加本应用的异常记录。两轮均未产生启动回执，调度方的记录均表明已回收。诊断显示 .NET 10.0.16 在此 Android 14 设备上返回 `rawRid=unknown`，系统与进程架构均为 Arm64。两项 Android 判断均为真，Linux 判断为假。

[宿主验签器](../../../../probes/refactor/startup/Host/VerifiedPackage.cs) 在以上平台条件同时成立且原始 RID 为 `unknown` 或 `android-arm64` 时，将执行目标确定为 `android-arm64`。签名清单必须精确匹配该目标及实际运行时版本，清单写 `unknown` 不能通过。非 Android 拒绝未知或矛盾的 Android 标识，正常平台仍匹配原始 RID。回执同时记录原始 RID、目标、系统、进程架构和运行时。采集与复核均校验整批平台信息一致。

构建和收集脚本按下表的 SHA-256 前 16 位配对。完整摘要见 `C:/NovaRefPort02Phone` 下对应源码快照的 `snapshot.json`。保留早期批次仅供追查失败，不可将旧采集结果与新脚本混用。

| 构建目录 | 源码快照 | build.json | phone.py | 用途 |
| --- | --- | --- | --- | --- |
| `C:/NovaRefPort02/run04` | `src-run04` | `9d30c856b0ff889b` | `7dbcaa19de3887dc` | 初始目标不匹配 |
| `C:/NovaRefPort02Phone/diagnostic02` | `src-diagnostic02` | `56d2ac3db9960565` | `47c0eafc0eea0eea` | 复现失败并保留原始运行时信息 |
| `C:/NovaRefPort02Phone/arm01` | `src-arm01` | `5ba08f9a0d1c28b9` | `eee859f8b0bdda23` | 首帧成功，首个 B 模块在传输后摘要不匹配，停止并回收 |
| `C:/NovaRefPort02Phone/arm01` | `src-wire01` | `5ba08f9a0d1c28b9` | `c13cb415b97c962e` | 保留同一签名 APK，使用无换行 Base64 传输 |
| `C:/NovaRefPort02Phone/arm02` | `src-arm02` | `09ebeae694c68fa8` | `101ad4e990e68b9d` | 补齐动态宿主依赖并核实 APK 中的程序集 |

首个 B 的原始 Rule.dll 为 4096 字节，接收摘要精确匹配将 CRLF 转为 LF 并在首个 `0x1a` 处截断后得到的 1123 字节。固定资产、候选清单和签名均完整。新脚本在安装前用公开文本检查设备解码器，向本包私有文件传输内容时使用无换行的 Base64 标准输入，禁用覆盖，再按原始字节核验设备端 SHA-256。临时凭证也走相同传输路径，原文与可还原的编码均不归档。

随后一次本地预约检查超时，设备命令数为零。再次采集时收到五条回执，随后在恢复中遇到 `System.Threading.Thread` 缺失，已回收。arm01 的裁剪输出和 APK 程序集表均缺该项。arm02 保留原来的 `Thread.Sleep` 与确认前中断逻辑，补齐固定资产引用的框架程序集。构建审计校验 14 个保留根、53 个裁剪输出和 54 个有非空数据的 APK 程序集条目。回放会从原 APK 再读程序集表。离线测试另从九个宿主、绑定和业务 DLL 的 PE 元数据读取直接引用，防止新增依赖遗漏。

## 上机前

在项目根用 Python 3.11 或更新版本。以下命令仅使用本地文件。单测在临时目录内替换命令执行器，阻断外部进程和连接，涵盖预约别名、占包、身份丢失、有限回收、启动失败、指令和证据被改动等情况。模拟输入不能用于真机验收。

```powershell
$dir = 'tests/refactor/targets/android'
$run = 'C:/NovaRefPort02Phone/arm02'
$pin = '09ebeae694c68fa816745750a50d301bcf0d932bd211931f795bbe926930ab9c'
python -B "$dir/device.py" --run $run --pin $pin
python -B "$dir/test_phone.py" -v
python -B -O "$dir/test_phone.py" -v
```

另按[离线构建说明](README.md)设置 `RFPORT02_BUILD`、`RFPORT02_PIN`、`RFPORT02_DOTNET` 和全新仓外 `RFPORT02_SCRATCH`，执行 `python -B "$dir/test_android.py" -v`。其中 `test_frozen_target_resolver` 使用临时 Windows 测试程序直接调用封存 Host.dll 的目标判定函数，覆盖标准和未知 Android RID、非 Android、架构错误和标识冲突。Windows 伴随进程另验同一宿主和业务字节。两类测试均不计作 Android 实测。

由调度人在独立审查通过并取得独占时段后执行采集。调度人从本机私有记录传入 `$serial` 和当前预约的 `$slotOwner`，另存该序列号原文 UTF-8 字节的 SHA-256。仓内不保存序列号、设备摘要或临时凭证明文。`$out` 必须是本轮已预约仓外目录下的新路径。每次失败保留原目录，不复用。

```powershell
python -B "$dir/phone.py" collect --run $run --pin $pin --out $out --slot-owner $slotOwner --serial $serial
```

采集只使用 `E:/NovaRecheck30/HostTools/sdk/platform-tools/adb.EXE -P 5037 -s` 指定的一台设备。每条命令前先检查本地已有监听。保留共享服务，不枚举设备、不重启服务、不改设置、网络或其他应用，不解锁、模拟按键或截屏。

1. 检查 `RFPORT-REDMI-SLOT` 的 Active 状态、负责人、`android-devices` 和两项精确的设备资源键。型号别名与私有序列号小写形式缺一不可。安装前和回收前再核预约。
2. 校验序列号、设备状态、xaga、22041216C、arm64-v8a、Android 14（SDK 34）、模拟器标记和当前用户 0。设备须已唤醒并解锁，系统 HOME 解析结果和当前焦点均为 MIUI 桌面。焦点在设备端过滤，仅返回是否匹配。任何一项不符即停止。
3. 核实系统的 `-R` 表示禁止覆盖。检查本轮固定随机包名包含保留数据在内的占用情况。仅在未占用时执行一次 `install -R -t --user 0 client.apk`。安装后核对唯一 UID、用户 0、实际安装路径和设备端 APK 的 SHA-256。封存的构建审计提供同一 APK 的 v3 证书摘要。
4. 核对 `run-as` 的实际 UID，在本包私有目录以不覆盖方式写入随机 32 字节凭证并校验摘要。启动、暂存、恢复、停止和回收时重新核实本轮归属。仅在本包与明确的系统 HOME 之间切换前台。

## 九次冷启动与十九条回执

每次冷启动使用独立的 24 位十六进制随机串，启动前验证本包没有进程且 `files/inbox` 不存在。回执中的 PID 对照实际进程。以下五次暂存都在 A 运行时进行，写入仅限本应用私有目录并核实字节摘要。通过 HOME Intent 触发暂停，返回同一 Activity 后核实恢复过程仍使用原 PID、原随机串和原规则。

| 冷启动 | 回执 | 核实内容 |
| --- | --- | --- |
| 1 | A 启动、暂停、恢复 | B 缺 Eligibility，拒绝暂存 |
| 2 | A 启动、暂停、恢复 | 暂存 Missing |
| 3 | Missing 入口失败 | 缺少 Business.Reward，未确认 |
| 4 | A 回退、暂停、恢复 | 暂存完整 B |
| 5 | B 的 cut | 观察 B 已执行，旧记录为第 5 代，第 6 代确认文件尚未替换。自发出启动命令至定向停止并核实 PID 消失用时须小于 45 秒。停止后再次读取两份记录，内容均不变 |
| 6 | A 回退、暂停、恢复 | 同一 B 已隔离 |
| 7 | A 启动、暂停、恢复 | 暂存 B2 |
| 8 | B2 启动 | 确认第 9 代已生效，Missing 与 B 已隔离 |
| 9 | B2 再启动 | 无新收件目录，沿用第 9 代，选择记录未变 |

## 回收与证据

成功与失败均走回收检查。常规回收在核准 UID、路径、APK、私有凭证后，仅对本轮包执行 `uninstall --user 0`，随后确认无占用并复核桌面、唤醒和解锁状态。仅 `cleanup.json` 中的 `verified` 表示回收核验完成。若卸载返回成功但占用核验失败，记录 `uninstalled_unverified`。占用核验通过而桌面复核失败则保留 `uninstalled`。

有限回收仅适用于已确认新装成功并取得首次完整包身份，首次 `run-as` 明确拒绝调试且从未尝试写凭证或启动 Activity 的情况。只有两次都查无 PID，第二次独立读取的唯一 UID、路径和实际 APK 摘要完全匹配，才允许仅卸载本轮包，记录 `limited_recovery=true`。本轮仍判失败。安装冲突、身份不明、曾写入但未核准的凭证或后续身份变化均不自动卸载。失败目录交调度人私下查证，禁止凭包名盲目清理。

- `start.json` 保存封包摘要、采集源码摘要、私有序列号摘要、凭证摘要和九个启动随机串。
- `calls.jsonl` 逐条记录脱敏参数、标准输入摘要、单调时钟戳、退出码与输出。写入命令另记 `payload` 原文摘要，`stdin` 对应编码后传输摘要。标准输入内容不写入日志。
- `trace.json` 保存顺序回执与实测中断窗口。`cleanup.json` 单列安装身份和回收状态。
- `summary.json` 关联以上四份摘要，记录成功或失败、阶段、错误、SDK 和计数。采集者另行留存首次打印的 `summaryPin`。

## 离线复核

复核人先独立核对 `start.json` 的 `serialSha256` 与预约方的仓外记录，再使用交接的 `$summaryPin` 和原构建摘要。以下入口不读取在线预约、不触达设备，也不执行日志中的命令。

```powershell
python -B "$dir/phone.py" verify --run $run --pin $pin --out $out --summary-pin $summaryPin
```

复核会重建期望的命令、输入摘要、时序、身份与回收过程，核对全部回执和已封存制品。结果 `MATCHED_OFFLINE_ONLY` 只说明证据内部一致。设备身份和独立实测须由预约及现场记录另行确认。
