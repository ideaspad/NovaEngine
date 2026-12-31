# RFPORT-04-CACHE-TEST 固定宿主文件的缺失与恢复

[验收计划](../../../../specs/011-refactor/evidence/TASK-011-13.md)要求 Service Worker 在部分缓存丢失后只能补回启动时指定的版本。这里单独检查[固定宿主缓存](../../../../probes/refactor/targets/web/worker.js)。业务包选择、首帧、窗口、停站与恢复见 [Web 状态机](README.md)和[桌面双窗口](ACTIVATION.md)。

## 结果

Windows 桌面 Chrome 159 与 Python 3.15.3。两批均在全新配置与独立的 `127.0.0.1` 随机端口运行，安装结束各有 191 个缓存键。下表的源请求只统计预载后为读取宿主文件发出的 GET。

| 站点 | 页面读取 | 源请求 | 页面拒绝 | 恢复成功 | 未请求源且读取成功 |
| --- | ---: | ---: | ---: | ---: | ---: |
| 旧版 old02 | 3 | 0 | 2 | 0 | 1 |
| 新版 new01 | 19 | 13 | 8 | 5 | 6 |

两版先读取 `scores.json`，仅从测试源的 Cache Storage 删除该项，再连读两次。源始终提供原文件。旧版连续得到 `TypeError`，两次均未请求源。新版仅第一次补取，存回与返回的字节都匹配原摘要。首次复现的独立草稿日志保留在 `C:/NovaCacheProbe04/old01/events.jsonl`，SHA-256 为 `3eace87d6649cc933ab8aefd3857e68fb947e3586f8c0c3fa5c5939cfc91e94a`。下文使用同一正式探针采集的 old02 与 new01。

新版接着对 `scores.json` 和原清单 `files.json` 分别执行删除和写入损坏字节。每组有四次读取。

1. 读取 `scores.json`。源对待修复路径返回 HTTP 200 和内容不同的有效 JSON。替代清单指向错误分数文件的摘要。四次均被拒绝，清单失效时也不能直接返回原缓存的分数。
2. 直接读取待修复路径，源返回 HTTP 503。四次均被拒绝。两种失败后，缺项仍缺失，损坏项保留原损坏字节。
3. 同一源、同一路径恢复原内容。四次均通过，实际返回及写回内容与签发版一致。
4. 将源再次设为 503，复读该路径。四次均返回原内容，源没有收到相应 GET。

这里用受控 503 模拟源暂不可用。未在本探针中实测网络中断、远端永久下架、整站数据清除、存储写入失败或移动设备。另可运行 `node tests/refactor/targets/web/test_cache_faults.cjs` 检查合成故障与路由，其结果仅限 Node.js 虚拟机。

## 离线复核

在仓库根执行。下列源与探针日志的 SHA-256 各自独立保存。复核只读，不需要启动浏览器或重新签发。

~~~powershell
$dir = "tests/refactor/targets/web"
$oldSource = @("--source", "C:/NovaRFPortGesture/run01", "--pin", "28ce24bac630d9ae9b03d171c647294741b99700ed39453d9991bb106b37a56f", "--expect", "baseline")
$newSource = @("--source", "C:/NovaRFPortCache/run01", "--pin", "5844c3737e5aa42902662c8a8acd45a3ce03b38027d72d1c8d53d37d99a4a82a", "--expect", "repair")
$oldRead = @("--out", "C:/NovaCacheProbe04/old02", "--replay", "01a0f6b423411f615207d8b40050b16b60495cf5c5bc84d28cd433a1b0242653")
$newRead = @("--out", "C:/NovaCacheProbe04/new01", "--replay", "a13689b1ba7dc7d410c0a75d5436066f8440e6419c9e4f4dac0574bb2a8a3240")
python -B -X utf8 "$dir/cache_probe.py" @oldSource @oldRead
python -B -X utf8 "$dir/cache_probe.py" @newSource @newRead
python -B -X utf8 "$dir/test_cache_probe.py" @oldSource @oldRead -v
python -B -X utf8 "$dir/test_cache_probe.py" @newSource @newRead -v
python -O -B -X utf8 "$dir/test_cache_probe.py" @oldSource @oldRead -v
python -O -B -X utf8 "$dir/test_cache_probe.py" @newSource @newRead -v
~~~

[运行器](cache_probe.py)先调用 `run.verify_run` 复核签发档，再按清单逐件核对 `install/site`。它只将原站点读入内存，独立提供[测试页](cache_probe.js)。测试页注册签发版 worker，确认已接管页面，直接读写当前测试源的指定缓存项。只在受控阶段改变指定路径的 HTTP 响应。探针脚本另记在各自 `events.jsonl` 中，未加入这两批签发档。

回放核对脚本和站点摘要、预载请求、控制器、缓存键、时序、每次读取前后摘要、源端路径与响应摘要以及 `result.json`。[负测](test_cache_probe.py)只改内存副本，覆盖错误摘要、丢失或额外的源请求、误报成功和缓存状态不符等情形。

## 在隔离配置重新执行

先登记 `web-desktop`、`loopback:rfport04-desktop` 和专属仓外目录。沿用上文变量，把 `$out` 换成已登记目录。两个子目录必须全新，各自独占浏览器配置。运行结束后保留日志和首读摘要，释放桌面与回环。

~~~powershell
$chrome = "C:/Program Files/Google/Chrome/Application/chrome.exe"
$out = "C:/NovaCacheProbeRepeat"
python -B -X utf8 "$dir/cache_probe.py" @oldSource --out "$out/old" --chrome $chrome
python -B -X utf8 "$dir/cache_probe.py" @newSource --out "$out/new" --chrome $chrome
~~~

回放新采集时，把 `--out` 和 `--replay` 分别改为新目录及该轮输出的 `events` 摘要，保留原 `--source` 和 `--pin`。失败时保留该轮目录中的 `events.jsonl` 和 `browser.log`，另选空路径重试。
