# RFPORT-04-REDMI · Android System WebView

本项复用 [桌面 run07](README.md) 的签发清单、站点与业务包。它只验证 Redmi 22041216C（xaga，Android 14，arm64-v8a）上[临时外壳](WEBVIEW.md)的系统 WebView。按[更新契约](../../../../specs/011-refactor/contracts/updates.md)，Android Chrome 与 iOS Safari 仍需各自的同包实测。本项不评估发行资格、WebGL2、整机断网、进程重启或持续帧率。

## 执行前提

仅由集成调度人按[执行表](../../../../specs/011-refactor/work.md)在 RFPORT-02 交回手机、独立复核通过后执行。确认 RFPORT-REDMI-SLOT 和 RFPORT-REDMI-PORTS 仍属同一负责人，手机已解锁、停在授权桌面，无其他占用。主机固定使用 `E:/NovaRecheck30/HostTools/sdk/platform-tools/adb.EXE`，连接已运行的本机 5037 服务，显式指定唯一设备。序列号只作调度人的私有参数。

沿用独立随机包名和一次性签名，不重装旧包。核对新包名空闲、UID 和 APK 摘要，清理时核对同一安装身份。不会枚举 Chrome 页面、改浏览器设置、切换手机网络或合成用户手势。两个可见的 WebView 使用同一临时应用的独立存储，子窗口由站点原有的 `window.open` 创建。外壳只接受本轮回环源，详见 [WEBVIEW.md](WEBVIEW.md)。

在项目根用 Python 3.11+ 的 PowerShell 会话设置只读基线。下例中 `$build` 是新外壳构建目录，`$buildPin` 是构建完成时记录的 build.json SHA-256。将 `$out` 指向本次登记下尚不存在的仓外绝对路径。

~~~powershell
$test = 'tests/refactor/targets/web'
$desktop = 'C:/NovaRFPortWeb/run07'
$desktopPin = 'a9bc12d38c105f4ff194f8565462b46b1c14acc6b8aaec882dea8f633be319f3'
~~~

## 手机执行和收尾

以下命令使用调度人显式传入的 `$serial`。首次执行前记录外壳构建摘要，禁止借助扫描选择设备。

~~~powershell
python -B "$test/mobile.py" --desktop $desktop --desktop-pin $desktopPin --build $build --build-pin $buildPin --out $out --serial $serial
if ($LASTEXITCODE -ne 0) { throw '保留失败目录，先核回收记录' }
~~~

1. 重新核对 run07 事件、宿主、绑定、站点清单与全部包文件。按摘要将站点和交付包读入内存。仅在主机 `127.0.0.1:48627` 独占监听，由手机 `127.0.0.1:48628` 经 `reverse --no-rebind` 定向访问。路径必须精确匹配，控制回执带一次性路径且来源同源。不会写入桌面基线。
2. A 首帧后交付已封存的 B。复核签名错误、依赖缺失、绑定不符、旧依赖混装及原实例的 A 第二帧。B2 通过首帧确认后，排空预连接、关闭监听并立即独占绑定同一主机端口。确认占位套接字未监听，至少 20 秒后才在它上面恢复站点。停站前后各采 3 次定向手机时钟与主机往返区间，保守包住手机时钟偏差。要求离线导航、两次网络失败、零资源传输及新的 B2 帧均位于关闭区间。
3. 服务恢复后才接收离线回执。已确认依赖丢失后回 A。B3 等待确认，第二个真实窗口重选 A，原窗口迟到确认必须失败。再开新实例恢复 A，最后重签 B4 的首次有效帧通过确认。九次应用实例、十个业务帧应与 run07 的固定字段逐项一致。
4. 先核实并卸载本轮外壳，再检查手机映射仍指向本轮主机端口，精确撤销后确认消失，最后关闭主机站点。外壳与服务的事件用同机单调时钟交叉核对。若申请映射时回执丢失，即使当前目标相同也只读记录残留，不会自动接管。

如有失败，保留 `events.jsonl`、`shell/session.jsonl`（如已创建）和构建目录。先核查临时包及端口各自的回收记录。原记录不足以认定所有权时停止，交调度人核实。不可用全量清端口、卸载其他包或重置浏览器恢复测试环境。重新测量须使用新的随机包和新目录。

## 离线复核

把运行结束打印的 summary.json 首读 SHA-256 另存为 `$pin`。以下命令不调用 ADB，也不启动 HTTP 服务。复核需要同批实现、外壳归档和封存桌面基线。

~~~powershell
python -B "$test/verify_mobile.py" --out $out --pin $pin --desktop $desktop --desktop-pin $desktopPin
if ($LASTEXITCODE -ne 0) { throw '手机执行或回收证据不匹配' }
python -B "$test/test_mobile.py" --desktop $desktop --desktop-pin $desktopPin -v
if ($LASTEXITCODE -ne 0) { throw '移动端负测未通过' }
~~~

独立入口为 `verify_mobile.verify(out, pin, desktop, desktop_pin)`。它重新载入封存站点和交付包，复核两条事件流、回收、运行时间窗及外壳身份。负测只在内存构造校验输入，覆盖旧映射、并发改向、错误清单、桌面回执冒用、业务状态变更与校时越界，不能充当手机实测。

确认允许本机短测后，可在上述 test_mobile.py 命令追加 `--loopback`。此附加项只绑定操作系统分配的回环端口，用固定短响应核实保活连接排空、两秒内独占占位、非监听状态、同一套接字恢复和跨源拒绝。不使用真机或预留端口。
