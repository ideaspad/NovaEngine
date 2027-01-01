# PLRISK-02　Web 启动事务与站点缓存

[验收子项](../../../../specs/012-game/work.md) · [恢复契约](../../../../specs/012-game/contracts/recovery.md) · [原始 E7 反例](../../../../reports/architecture-639675f/evidence.md#e7) · [RFPORT-04 宿主](../../../../probes/refactor/targets/web/boot.js)

先在旧输入上复现 [E7](../../../../reports/architecture-639675f/probes/web_signed.py)，保留失败与原断言。再在修复候选上独立运行下面的测试。每轮使用单一签发进程、同一站点、独立的 Chrome 配置和真实 IndexedDB。每个新窗口重新建立 .NET 运行时。站点的 `boot.js`、`store.js`、`worker.js` 和业务程序集均按构建原件交付。故障注入脚本只在测试页面执行，位于固定宿主缓存以外。

## 运行一次

按 [RFPORT-04 说明](../../../refactor/targets/web/README.md) 准备 Windows x64、桌面 Chrome、Python 3.11+ 和独占的 .NET 10 browser-wasm 工具副本。工具副本含 `dotnet/dotnet.exe` 和 `feed/`。在仓库根执行，下列变量指向自己的仓外目录和已预约的本机端口。`$out` 必须尚不存在。使用完整 Chrome 时保留独立前台时段，参数 `--headless` 只供诊断。

~~~powershell
$test = 'tests/play/risks/web'
$kit = 'E:/NovaWebRun/kit'
$out = 'E:/NovaWebRun/round01'
$chrome = 'C:/Program Files/Google/Chrome/Application/chrome.exe'
python -I -B -S -X utf8 "$test/capture.py" --kit $kit --chrome $chrome --out $out --port 46471
if ($LASTEXITCODE) { throw '保留输出和首次失败日志' }
~~~

单独保存成功时输出的 `events` 摘要。离线复核时从首读记录提供 `$pin`，归档目录保留 `events.jsonl`、`install/`、`packages/` 和三份日志。以下命令不启动游戏或浏览器，诊断档需追加 `--headless`。第一条逐件比对签发清单、站点、模块及执行记录。第二条在内存副本上改动记录并拒绝错误输入，最后回读原件。三个驱动源文件校验时只将 CRLF 规范为 LF，站点、制品和事件表使用原字节。

~~~powershell
python -I -B -S -X utf8 "$test/evidence.py" --out $out --pin $pin
if ($LASTEXITCODE) { throw '复核失败' }
python -I -B -S -X utf8 "$test/reject.py" --out $out --pin $pin
if ($LASTEXITCODE) { throw '反例复核失败' }
~~~

另测实体制品时，给 `reject.py` 追加 `--copies E:/NovaWebRun/copies01`。指定仓库和原归档以外的新目录。只在此副本内逐一改变积分输入、启动器、存储代码、签名、业务和依赖文件。每例均应拒绝，恢复原文件后重新通过。该步骤测离线归档检查。浏览器执行时的拒绝由下列现场故障另证。

运行 `python -B -m unittest discover -s tests/play/risks/web -p "test_*.py"` 可单独核对临时浏览器目录回收。主进程结束后，Windows 子进程可能短暂占用缓存文件。只对本轮临时目录的特定锁冲突限时重试，持续占用或其他文件错误仍判失败。

## 每次故障看什么

1. [签发与启动](capture.py)先核对 A 的有效业务帧，随后生成 B。B2 到 B5 复用 B 的业务与依赖字节，分别带重新签发的版本身份。所有试验共用安装、站点清单和源站。
2. [故障控制](challenge.js)只在一个子页隐藏 Web Locks 的 `query`。此页必须保留待选 B 和原代次，给出 `lock_query_required`，仅执行重验过的 A。后续各页使用真实、完整的锁接口。这是单页能力缺失注入，没有评测实际缺少该接口的浏览器。
3. 写入 B 的尝试号时等到 `put` 成功才调用 `abort()`。第一轮再中止同锁的新读事务，预期报告 `commit_unknown` 并从托管入口得到 `not_started`。下一次冷启单独中止写入，核实错误值为空、阶段、待写代次、候选标识和中止事件，同次复核 A。再次重启验证隔离保留。
4. B2 所在窗口已执行首帧，暂缓确认。另一窗口启用时中止隔离写入，核对授权已撤销。父页的代确认与原窗口的迟到确认都必须失败。下次启动重新隔离并返回 A。B3 由选中并执行首帧的同一实例确认。
5. B4 在同次启动中连续中止尝试写入与首次撤销授权，核对它没有执行，已确认的 B3 继续运行。B5 则先执行有效首帧，另一窗口撤销授权时遇到事务中止。核对该次启动在进入业务之前停止、旧页迟到确认无效，下一次冷启动恢复 B3。
6. 删除固定宿主的 `scores.json`。源站先答 503，再返回内容不同的 200，两次均核对未启动业务且缓存未接纳错误内容。补发原摘要字节后，已确认 B3 再次成功执行。随后关闭回环监听并清空预连接 20 秒，浏览器完整导航到原版 `index.html`。核对新实例、离线帧前后探测失败、资源传输量为零、帧时刻在停站区间内。重开监听后才接收原宿主回执。

[复核器](evidence.py)使用绑定、模块、依赖摘要和 9、10、11、12 分执行结果确认选择。A 应拒绝 9 分，B 应只允许 12 分。窗口自动化禁用 GPU 和弹窗拦截，不签收真实手势、图形性能、物理断网、配额耗尽、Android Chrome、iOS Safari、正式双游戏或渠道资格。重做真实签发、验签和执行使用新的目录。
