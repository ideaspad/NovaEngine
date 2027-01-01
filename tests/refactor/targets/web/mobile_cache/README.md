# RFPORT-04 移动站点缓存恢复的桌面预演

本项用 Windows 无头 Chrome 运行[手机同批的签发站点](../chrome/README.md)。[原缓存检查](../CACHE.md)的 19 次读取各自配一个独立文档。每个文档先尝试实际启动 WebProbe，提交回执后再读取指定路径。启动后的第一次缓存摘要在读取前采集，可以发现启动失败、补件延迟及错误内容被写回。

## 输入与离线复核

在项目根使用 Python 3.11+ 和 Node.js 22+。原件来自独立交接，目录变量按实际位置填写。离线命令只读本地文件，使用仓内的[交付复核](../chrome/shipment.py)和签名检查器，既不启动浏览器也不要求签发私钥。

~~~powershell
$tool = 'tests/refactor/targets/web/mobile_cache'
$source = @('--desktop', $first, '--desktop-pin', '87b9ad9da49d1c5f55e590793ff214cf312561806891d7a0d822176cbfae4d84',
            '--archive', $desktopZip, '--android-events', (Join-Path $raphael02 'events.jsonl'))
$review = $source + @('--out', $headless03, '--pin', '9ee06ac290ea96f18381fc17262898075c097e97ac9f6014f2d27670b94e5e07')
python -I -B -S -X utf8 "$tool/evidence.py" @review
python -I -B -S -X utf8 "$tool/test_evidence.py" @review -v
python -I -B -O -S -X utf8 "$tool/test_evidence.py" @review -v
~~~

- `$desktopZip` 为原 `prod01-RFPORT04.zip`，`$first` 为解出后的 `RFPORT04/first`。复核清单、原始绑定、六份签名和首次签发事件。与同包复测及 `$raphael02` 的原事件合计排除 36 个历史实例和尝试标识。
- `$headless03` 为接收的本轮目录。以独立取得的事件摘要为准，复核器从 `events.jsonl` 重算结论。原始文件须逐字节保留。另一个全新签发批使用该批的首次桌面双窗口原件和独立事件摘要，去掉 `--archive` 和 `--android-events`。新批只能与其自己的交付比较。

## 在已分配的桌面时段采集

先[登记](../../../../../docs/engineering/COLLABORATION.md)仓外新输出目录、`web-headless` 与 `port:<端口号>`，确认无人共用。指定 Chrome 可执行文件和已登记的端口，使用新的仓外子目录。程序仅绑定 `127.0.0.1`，为这个进程创建临时配置。完成或异常退出后复核进程、配置和监听均已释放，保留失败原件并交还资源。

~~~powershell
python -I -B -S -X utf8 "$tool/capture.py" @source --chrome $chrome --port $port --out $newRun
~~~

[控制页](control.js)由 `/control/cache` 提供，属于[原 Worker](../../../../../probes/refactor/targets/web/worker.js)明确排除的测试通道。首次 A 真实帧核对完成后，才发送原批 B2 四件。首个独立页面选中第 2 代 B2，由该实例在首帧后确认到第 3 代。后续启动直接读已确认版本。这里没有标准流程的 B 混装步骤，代数不能与双窗口流程互换。

先做命中、删除补齐、再次命中，再分别删除和损坏 Cache Storage 中的 `scores.json` 与 `files.json`。每组依次返回错误字节的 200、受控 503、原版字节和再次 503。受控响应只用于指定路径，签发文件不变。最后跳转到原 `index.html`，停监听但保留端口，验证原 `boot.js` 离线阶段的双侧失败探测、全新实例、零资源传输和 B2 首帧。原脚本在恢复连接后破坏业务依赖供下一阶段使用，本项只验收到离线回执。

## 本轮记录与限制

2027-01-01 UTC，Windows x64，Chrome 159.0.8154.113，站点摘要为 `4f8ae27fa631bc3584edd9bc60cac7ae875f0057ce8156fe3d0cd4d3fc2caf83`，原始 `store.js` 摘要前缀为 `b7d3e0f4`。

| 记录 | 观察结果 |
| --- | --- |
| headless01，事件 `e0a92a37d1b71f36` | 退出浏览器时出现额外连接错误，拒收。保留原件，改为排空恢复连接后退出 |
| headless02，事件 `b139cf3dc010a069` | Chrome 三次额外检查相同 Worker，初版按补件请求核对时拒收。恢复阶段另有五次探测。后续分开核对 Worker 路径及字节，对最后响应正常关闭连接 |
| headless03，事件 `9ee06ac290ea96f1` | 预载 191 项。19 次独立启动及读取中有 8 次拒绝、5 次修复、6 次命中。8 次拒绝各有两次源请求，5 次补齐各有一次，共 21 次定向请求。另有 1 次相同 Worker 检查 |

四次分数文件故障中，已加载的宿主调用 `Frame` 得到 `not_started`。四次清单故障在导入 `store.js` 时被拒，尚无托管运行时。共核验 13 个不同的有效首帧实例和 1 次业务更新尝试。停止监听 20.1004149 秒，B2 离线复启传输为零。普通及优化模式各 40 项通过。

本次只覆盖原批站点的桌面预演。手机 Chrome、[iOS Safari](../safari/README.md) 的定向破坏与恢复、真实容量耗尽、整站清空、新批站点及发行资格仍应分别取证。
