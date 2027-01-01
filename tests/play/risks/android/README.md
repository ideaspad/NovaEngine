# Android 在安装 A 后制作并接收业务更新

[PLRISK-04](../../../../specs/012-game/work.md) · [逐端要求](../../../../specs/012-game/contracts/targets.md) · [原真机执行与回收](../../../refactor/targets/android/PHONE.md) · [宿主](../../../../probes/refactor/targets/android/Entry.cs)

本项使用 RFPORT-02 的裁剪宿主、签发器、设备身份检查、生命周期和选择日志校验。原批先封 APK，再编译候选，随后才上机。新批要先安装原版、取得 A 的首个业务结果并核查六份固定文件，再写、编译和签发新的规则。正式双游戏、物理断网、图形和发行渠道另验。只允许已预约的 Redmi 22041216C，Android 14、ARM64、用户 0。

## 先离线复核

Windows x64、PowerShell 7、Python 3.11+，用实际核实的 Android SDK Build Tools 36.0.0 和 JDK 21。将 `$root` 指向本批外部证据目录，`$seal`、`$installed`、`$accept` 和 `$summary` 分别来自首读 sealed.json、installed.json、accept.json 和 session.json 的独立 SHA-256。复核不调用 ADB、不执行采集日志命令，也不加载游戏程序集。

~~~powershell
$dir = 'tests/play/risks/android'
$tools = @('--sdk', $sdk, '--java', $java)
$proof = @('--root', $root, '--seal-pin', $seal, '--summary-pin', $summary, '--accept-pin', $accept)
python -I -B -S -X utf8 "$dir/audit.py" @tools @proof
if ($LASTEXITCODE) { throw 'Android evidence mismatch' }
python -I -B -S -X utf8 "$dir/reject.py" @tools @proof --out $newDirectory
if ($LASTEXITCODE) { throw 'Android recovery check failed' }
python -I -B -S -X utf8 -m unittest discover -s $dir -p 'test_*.py'
~~~

[复核程序](audit.py)核对 APK 的 v3 签名、16 KiB 对齐、清单与架构，检查裁剪依赖和固定资产，复算[四组业务签名](verify_signatures.ps1)，用本地改动过的内存副本逐份确认拒绝。重建每次命令、传输摘要、回收和实际业务判据，再核对 A 与回退记录的原始前缀。第 5 代尝试中断前后应相同，尚未替换的第 6 代文件也应相同。最后两份第 9 代记录须一致。结论 `MATCHED_OFFLINE_ONLY` 仅表示所收录制通过检查。

[错误副本测试](reject.py)将复核必需的 37 件材料复制到新的仓外位置，依次更改各件最后一字节、要求拒绝、恢复原字节，最后完整回放副本和原件。只在受控本机进行。应用路径、设备号摘要及会话均属内部证据，不能把整个输出目录交付玩家或提交到仓库。

原 RFPORT-02 只作对照。将 `$oldBuild` 和 `$oldDevice` 分别指向 arm02 与 android06，独立取得旧 summary.json 的摘要。

~~~powershell
python -I -B -S -X utf8 "$dir/audit.py" @tools --root $oldBuild --historical $oldDevice --summary-pin $oldSummary
~~~

预期旧批 `issuedAfterFirstReceipt=false`，本批为 true。两批安装、摘要和证据不可混用。时间来自同一台主机的本地记录。

## 实机采集

沿用[构建要求](../../../refactor/targets/android/README.md)准备 .NET SDK 10.0.405、运行时 10.0.16、Android 工作负载 36.1.2、NDK r28c 和离线 NuGet 源。CoreCLR 保留 XA1040 实验性提示。首次只想检查编译时，省略下方的 `--slot-owner` 参数及值，脚本会在签发 A 后退出，不能再用该次签发身份续做 B。

实机须另有授权。领用 RFPORT-REDMI-SLOT，实名对应 `android-devices`、型号和明确的设备资源。按项目[协作规程](../../../../docs/engineering/COLLABORATION.md)另登记仓外目录。两个 PowerShell 窗口均应从私有交接参数设置 `NOVA_TEST_SERIAL`，不得在命令行或交付物中写入实际标识。保持本地 5037 上的现用 ADB，切勿启停服务。仅在手机解锁、已确认系统桌面和目标包名空闲时操作。先记录方向，实测不会调整系统设置。

1. 第一个窗口为本轮独立签发和采集。将 `$root` 指向尚不存在的仓外目录。只有本轮临时进程持有业务签发身份。先保留 sealed.json 首读摘要，并将 APK 摘要独立交给复核人。目录内的临时调试签发材料不得归档或分发。

~~~powershell
python -I -B -S -X utf8 "$dir/capture.py" @tools --dotnet $dotnet --ndk $ndk --feed $feed --out $root --slot-owner $owner
~~~

2. 第二个窗口先复核 sealed.json 和 APK。确认本轮授权、身份及 APK 摘要后才运行 permit。20 分钟内没有准入会停止。沿用原采集器逐次核对设备、应用留存与用户，只做一次禁止替换的临时安装。

~~~powershell
python -I -B -S -X utf8 "$dir/audit.py" @tools --root $root --seal-pin $seal
if ($LASTEXITCODE) { throw 'Android baseline rejected' }
python -I -B -S -X utf8 "$dir/handoff.py" permit @tools --root $root --seal-pin $seal --apk-pin $apk --slot-owner $owner
~~~

3. 等第一个窗口给出 installed.json 摘要，复核首次 A 的业务结果和固定文件。对 9、10、11、12 分分别应为拒、允、允、允。此时才在 `$root/late` 新建两份独立源码。B.cs 以 `Business.Reward` 实现随包 `Startup.IRule`，Score.cs 单独作为 Eligibility 程序集实现至少 12 分才允许的判据，B 必须实际调用该依赖。为生成缺入口的对照件，B.cs 中须有一处 `class Reward `（名称后留一个空格）。两个文件分别最多 8192 字节，使用 UTF-8。禁止夹入其他文件或从既有候选复制。完成核对后在第二个窗口提交。180 秒内未收到文件会进入回收。

~~~powershell
python -I -B -S -X utf8 "$dir/handoff.py" submit --root $root --installed-pin $installed
~~~

4. 记录 accept.json 的摘要。第一窗口继续原有九次冷启动、五组暂停恢复、十九条业务回执。缺少 Eligibility 时拒用该组合。缺入口的 Missing 启动失败后回 A。完整 B 在确认替换前被定向停止，下一次回 A，原 B 再投被拒。收到回退与隔离的实机结果后才以相同规则和依赖另签 B2。两次 B2 均应得到拒、拒、拒、允，最后一次启动没有收件目录。
5. 保存 recovered.json、build.json 和 session.json 的首读摘要。核对临时包回收结果为 `verified`、无保留安装、方向和系统桌面恢复，释放实机后再做离线复核。失败原样保留，未确认归属时禁止盲目卸载。APK 没有 INTERNET 权限，未切换手机网络。测试只核对隔离的业务回执，没有真实发奖。
