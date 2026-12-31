# RFPORT-04-GESTURE 桌面 Chrome 的第二个窗口

本项在 [Web 状态机](README.md) 的 B3 首帧与迟到确认之间加入一次按钮输入。带窗口的 Chrome 使用新配置和默认弹窗策略。输入由浏览器自动化产生，记录为 `browser-automation`、`human=false`。浏览器将这次输入标为可信，只能证明页面当时有瞬时激活。没有真人操作、移动 Chrome、Safari 或分发许可结论。

## 复核已封存的结果

在仓库根执行。三条命令均只读，使用独立保留的 `events.jsonl` 首读摘要，不启动浏览器。

~~~powershell
$web = 'tests/refactor/targets/web'
$source = 'C:/NovaRFPortGesture/run01'
$pin = '28ce24bac630d9ae9b03d171c647294741b99700ed39453d9991bb106b37a56f'
python -B "$web/run.py" --replay activation --out $source --pin $pin
python -B "$web/test_activation.py" --out $source --pin $pin
python -B -O "$web/test_web.py" --out $source --pin $pin
~~~

`run.verify_run(out, pin)` 先调用保留原文的 [verify.py](verify.py)，再按启动方式复核窗口证据。上面的命令行还要求结果为 `RFPORT-04-GESTURE`。旧桌面 run07 和 [Android WebView](MOBILE.md) web01 仍按各自原入口回放。新站点的启动脚本会改变封存摘要，不能替换旧档中的任何字节。

## 同一批包重新执行

先登记 `web-desktop`、`loopback:rfport04-desktop` 和新的仓外输出。使用 Windows 桌面 Chrome、Python 3.11+ 和 PATH 中的 Node.js。沿用上面的变量，将 `$out` 换成已登记但尚不存在的目录。

~~~powershell
$chrome = 'C:/Program Files/Google/Chrome/Application/chrome.exe'
$out = 'C:/NovaRFPortGesture/repeat01'
python -B "$web/run.py" --gesture --from-run $source --pin $pin --out $out --chrome $chrome
~~~

此入口核对原始签发档，复制 `install/`。本次 A 首帧执行后才提供原来的 `packages/`。原始六份签发、封存及交付记录保留首次时间，`source.jsonl` 的摘要等于本次环境的 `replayOf`。复核要求原包逐件相同，两次执行的托管实例互不重用。每次执行使用自己的全新 `profile/`。只用原始签发档发起复测。

若要从源码另签一批，按 [工具包要求](README.md) 准备独立的 .NET 10 WASM 工具副本。以 `--kit $kit` 代替 `--from-run $source --pin $pin`，保留 `--gesture` 并另选新的输出。成功后在外部保存本次摘要。失败时保留日志和已有回执，另开新目录复跑。省略 `--gesture` 的既有桌面路径自动开窗，启动参数会放行弹窗，不能用于本项验收。

## 证据和拒绝条件

- [启动脚本](../../../../probes/refactor/targets/web/boot.js) 显示 B3 第八代的真实 C# 第一帧，留出两次动画帧回调，安装单次监听并启用按钮后上报 `ready`。它与 `late` 中的 B3 回执须逐字段相同。这里记录渲染机会，没有测量物理屏幕显示时刻。
- [运行器](run.py) 用专用子进程管道核对本次 Chrome 参数和唯一的测试页。查找已启用按钮的边界，只向该页发送一次左键按下和抬起。页面检查可信、激活、可见后在同一个监听回调里同步调用 `window.open`。超时、拒开、缺少激活、错页和额外子窗口均不能通过。失败不重试输入或放宽浏览器策略。
- 验证同源消息、窗口引用、子页完整地址和 opener。新窗口选 A，父页收到回执后关闭子页，B3 的迟到确认被拒为 `stale_health`。重载仍选 A，最后由 B4 确认。复核将首帧、输入、窗口存续和恢复按时间排序，不同时钟的毫秒取整允许 1 毫秒误差。
- `events.jsonl` 的启动和迟到记录分别固定 `driver.cjs` 与 `activation.jsonl` 摘要。后者依次记录 `ready`、`click`、`closed`。离线复核同时检查脚本字节、启动参数、窗口标识和业务回执。负例覆盖伪造激活、提前点击、重复输入、错误窗口、放宽参数和错误恢复。

首次执行使用 Windows 10、Chrome 159、Node.js 26.15.1、Python 3.15.3、.NET SDK 10.0.405。站点摘要为 `a63c7cfc0b60780015f8f4d05dc8f25ea86461e4a5faf10cf173fc0331687da5`。在测试站点停服 20 秒的区间内完成 B2 离线重载。全程九个托管实例、十帧、两个窗口和一次按钮输入。
