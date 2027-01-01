# RFPORT-04 · Android Chrome 同批业务更新

对应 [TASK-011-13](../../../../../specs/011-refactor/tasks.md) 和[冷启动契约](../../../../../specs/011-refactor/contracts/updates.md)。在受控手机上运行[桌面手势版](../ACTIVATION.md)首次签发的原站点。独立保留[旧 WebView](../MOBILE.md)的入口和结果。

## 原始记录复核

需要 Python 3.11+、PATH 中的 Node.js，以及从交接人独立取得的原件。以下命令在项目根执行，只读本地文件，不启动浏览器或 ADB。将 `$handoff` 指向仓外的交接目录。其中保留桌面 ZIP、解压所得 `RFPORT04/first`，以及手机原件 `raphael02/` 下的 events.jsonl、warmup.jsonl、result.json 和完整 tools/。也可用桌面产出目录中的 first 替代解压的 first。

~~~powershell
$web = 'tests/refactor/targets/web/chrome'
$archive = Join-Path $handoff 'prod01-RFPORT04.zip'
$desktop = Join-Path $handoff 'RFPORT04/first'
$phoneRun = Join-Path $handoff 'raphael02'
$desktopPin = '87b9ad9da49d1c5f55e590793ff214cf312561806891d7a0d822176cbfae4d84'
$phonePin = '62e7e64cb476d929d71c175832a2b884b0206d3335c74af60020306edd68660c'
if ((Get-FileHash -LiteralPath $archive).Hash -ne 'b10cb207952dfee689f03010b37af441e6f09db6d88f3ffa4191a3b8d271ba2f') { throw '桌面 ZIP 已变更' }
$check = @('--desktop', $desktop, '--desktop-pin', $desktopPin, '--archive', $archive,
           '--out', $phoneRun, '--pin', $phonePin, '--device-tag', 'raphael',
           '--model', 'Redmi K20 Pro Premium Edition', '--chrome-version', '151.0.7922.71')
python -I -B -S -X utf8 "$web/evidence.py" @check
python -I -B -S -X utf8 "$web/test_chrome.py" @check -v
python -I -B -O -S -X utf8 "$web/test_chrome.py" @check -v
~~~

[原件读取](shipment.py)按手机事件首读摘要识别历史记录。对照当时的 11 份工具原文及其二进制摘要，不执行交接目录里的脚本。原始 warmup.jsonl 为 `98dc7dfbbfdc9309aa2830211a43bcff3a77d4a23a1d28c3a3ca4c4df9794f25`，result.json 为 `2fde2144ab5e995c7b4d63e970d33285b05fc16954a5eb9cde9e92515457ac78`。改行尾、重新保存 JSON 或以当前驱动替换 tools/ 都会破坏校验。首次签发档和同版复跑的 24 个实例、尝试标识均排除复用。对该批站点再测也须携带原 ZIP。

原站点清单为 `4f8ae27fa631bc3584edd9bc60cac7ae875f0057ce8156fe3d0cd4d3fc2caf83`。客户端 SPKI 公钥摘要为 `7e02c989aceb1554b94a338cdbf2d4cf1a30c7227b7d417038f271ed181ae894`。[签名复核](signatures.cjs)逐份检查 A、B、B2、B3、B4、Wrong。Wrong 本身签名有效，业务绑定不匹配。测试不需要私钥，也不会重新签发。

## 本轮实测与限制

- 首轮 raphael01 请求临时浏览器上下文失败，未加载业务包。保留失败事件摘要 `3148025abc25ea7fd9770efc5e6e685dbfa670431dfe502d51accfb7ef8dab9f`。第二轮通过已授权的随机新页运行，确认该源存储使用量为零。
- Android 11、arm64-v8a、Chrome 151.0.7922.71。页面 UA 自报 Android 10 和 Chrome 151.0.0.0，另行核对设备属性、已装浏览器包和控制通道的完整版本。九个独立托管实例依次选择 A、A、B2、B2、A、B3、A、A、B4，共十帧，三次尝试。第二页回到 A，迟到确认被拒为 `stale_health`，最终确认代数 12。
- 主机回环服务停站 20.1001384 秒。两端时钟校准后，B2 导航和业务首帧均落在停站区间，传输为零。未关闭整机网络，未强停浏览器。业务测试的依赖丢失和[桌面宿主缓存专项](../CACHE.md)分别计证。
- 一次浏览器自动触摸触发双页流程，`human=false`。测试页已关闭，映射和监听已移除，返回原启动器。普通配置可能保留本次回环历史、最近关闭记录和缓存，Chrome 可能继续在后台运行。未清理既有浏览数据。没有真人手势、iOS Safari、发布许可和持续帧率结论。
- 现场使用当时的仓外工具。本目录移植版复算原件并验证异常分支，未重新连接设备运行移植后的采集器。

## 经调度授权的新采集

按[协作规程](../../../../../docs/engineering/COLLABORATION.md)预约同一任务的手机、端口和新仓外目录。使用获准的 Windows ADB 客户端，传入已运行的服务器端口。手机须已解锁、亮屏、停在原启动器，Chrome 已安装且可用。参考 [Chrome 的 Android 远程调试说明](https://developer.chrome.com/docs/devtools/remote-debugging/)。本工具没有设置 USB 调试、接受条款或重启服务的操作。

由调度人私下指定环境变量 `NOVA_TEST_SERIAL`、设备代号、型号、完整 Chrome 版本及启动器包名。在同一条有效登记中使用以下资源。目录资源采用解析后的绝对路径与正斜杠。主机服务、手机回环和调试转发使用三个不同的已核空闲高位端口。

~~~powershell
$destination = [IO.Path]::GetFullPath($out).Replace('\', '/')
$resources = @("device:$env:NOVA_TEST_SERIAL", "android:$env:NOVA_TEST_SERIAL",
               "android:$deviceTag", 'web-devices', $destination,
               "adb:reverse:$phonePort", "adb:forward:$forwardPort",
               "tcp:127.0.0.1:$hostPort", "tcp:127.0.0.1:$forwardPort")
$claim = foreach ($key in $resources) { '--resource'; $key }
python -B scripts/agent_claims.py claim $lease --owner $owner @claim |
    ConvertFrom-Json | Select-Object task,state
if ($LASTEXITCODE) { throw '预约未生效' }
~~~

复用上述首次签发档时沿用 `$desktop`、`$desktopPin` 和 `$archive`。其他批次须从原始桌面 `--gesture --kit` 输出读取独立首读摘要，并去掉 `--archive` 参数，不能传入 `--from-run` 的复跑目录。执行前核对本批宿主和业务包来自同一签发版本。

~~~powershell
$collect = @('--desktop', $desktop, '--desktop-pin', $desktopPin, '--archive', $archive,
             '--out', $out, '--adb', $adb, '--adb-port', $serverPort,
             '--host', $hostPort, '--phone', $phonePort, '--forward', $forwardPort,
             '--model', $model, '--device-tag', $deviceTag, '--launcher', $launcherPackage,
             '--chrome-version', $chromeVersion, '--owner', $owner, '--lease', $lease)
python -I -B -S -X utf8 "$web/capture.py" @collect
~~~

[采集器](capture.py)默认要求临时浏览器上下文。仅当已获准使用普通随机新页且接受本次访问记录可能留存时，执行前在参数数组中追加 `--allow-new-page`。超时和身份不符不会触发降级。[页面驱动](page.py)用一次性地址打开空白新页，只临时比对目标 ID 和完整地址。拒绝复用旧页，拒绝在有既有存储的源继续。控制前复核页面身份，不保存其他页面信息，不调整弹窗或网络策略。

[回环站点](service.py)仅按阶段提供核验后的文件。停站前后各取三次时钟样本。保留完整事件、启动记录、结果和工具快照，在采集后单独记下首读摘要。后续按实际型号和本轮参数调用 [离线复核](evidence.py) 和 [异常用例](test_chrome.py)。新采集使用对应版本的仓库工具及原件 tools/ 逐项核对。

失败时保留新目录，勿覆盖重试。先检查启动器、授权测试页、本轮正反向映射和监听是否已归还。若映射申请回执丢失、目标地址已变或出现首次启动条款，停止并交由调度人复核。确认归还后释放登记。
