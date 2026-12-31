# RFPORT-04-DESKTOP 桌面浏览器业务更新

对应 [TASK-011-13](../../../../specs/011-refactor/tasks.md)、FR-011-13、TEST-011-13 和[冷启动契约](../../../../specs/011-refactor/contracts/updates.md)。本项只覆盖隔离的桌面 Chrome 与 .NET 10 browser-wasm 解释执行。Android Chrome、iOS Safari 仍须同包另测。未接正式 Web 模板，未启用发布渠道。

## 复现

Windows x64、Python 3.11+、桌面 Chrome、独立的 .NET 10 WebAssembly 工具目录。该目录包含 `dotnet/dotnet.exe`、匹配 SDK 的 wasm-tools、Mono browser-wasm 运行包与离线源 `feed/`。本轮用 10.0.405、10.0.16。给每个写者独立复制工具包，避免 SDK 首次启动修改共享安装记录。构建临时目录、NuGet 缓存和全新浏览器配置均在本次输出目录下。

在仓库根执行。将 `$kit` 指向自己的工具副本，`$out` 指向尚不存在的仓外目录。

~~~powershell
$test = 'tests/refactor/targets/web'
$kit = 'C:/NovaRFPortWeb/toolkit'
$out = 'C:/NovaRFPortWeb/new-run'
$chrome = 'C:/Program Files/Google/Chrome/Application/chrome.exe'
python -B "$test/run.py" --kit $kit --out $out --chrome $chrome
if ($LASTEXITCODE -ne 0) { throw '保留调查目录和日志' }
~~~

单独保存成功后输出的 `events.jsonl` SHA-256。复核时从首读记录取得 `$pin`。以下两步只读归档，不启动浏览器。

~~~powershell
python -B "$test/verify.py" --out $out --pin $pin
if ($LASTEXITCODE -ne 0) { throw '回执或制品不匹配' }
python -B "$test/test_web.py" --out $out --pin $pin -v
~~~

## 验证边界

1. 复用 [RFBOOT](../../startup/run.py) 的签发进程、固定 `Binding.dll`、SDK、积分输入和规则夹具。先发布未裁剪的宿主，核对 WASM 字节与 SDK 预编译运行包、绑定与安装包逐字一致。冻结 `install/site/`，通过仅监听 `127.0.0.1` 随机端口的站点启动带窗口的独立 Chrome。测试关闭 GPU 加速，不作 WebGL2 性能验收。
2. [宿主](../../../../probes/refactor/targets/web/Program.cs) 执行 A 的第一帧后，才从既有源码夹具单独编译、签发 B 和专用依赖。密钥只在当次发布进程内生成和使用。WebCrypto 验证签名与摘要，宿主按声明核对程序集，再从刚核对的字节加载。对 9、10、11、12 分逐项判断，A 为拒、允、允、允，B 为拒、拒、拒、允。暂存 B 后同一实例再跑一帧仍执行 A。
3. Service Worker 按摘要缓存固定宿主、内容和基线 A。Web Locks 串行化选择，IndexedDB 原子保存模块、代次、尝试与确认。先测签名、依赖、绑定错误。就绪后混入同名但阈值为 10 的旧依赖夹具，重载回 A。A 本身没有私有依赖。已拒版本不得重新暂存。B2、B3、B4 用不同签名清单重新投递相同的 B 和依赖字节。
4. B2 有效帧确认后关闭站点并清空预连接 20 秒。在新页面和新托管实例中从持久缓存运行 B2。检查导航、前后两次不经过缓存的网络失败和实际帧时间均在无监听区间内，页面资源传输为零。站点恢复后才上传离线记录。仅断开测试源，未切换系统网络或重启整台机器。
5. 删除已确认依赖后重载回 A。B3 进入首帧但暂缓确认，第二个真实窗口启动后选 A，旧窗口迟到健康回执遭拒。再次重载仍是 A，随后 B4 重试成功。共九个托管实例、十帧。保存 `events.jsonl`、`build.log`、`stderr.log`、`browser.log`、`install/`、`packages/` 和 `result.json`。

体积按实际未压缩站点和单次 B 投递计。启动从创建运行时前至首帧回执，帧耗含规则、SDK 和回执序列化，WASM 堆仅记录线性内存容量。无整局、持续帧率、进程驻留或发布许可结论。复核使用首读摘要、归档逐件摘要及浏览器执行回执，重新验证签发和装载需在新目录重跑。
