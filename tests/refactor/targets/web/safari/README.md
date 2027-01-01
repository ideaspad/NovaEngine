# RFPORT-04 · Safari 同批现场交接

对应 TASK-011-13 和冷启动更新契约。当前交接状态为 **iOS Safari 未测**。本包携带 Windows 首次签发站点、业务包、原始绑定和 Android Chrome 同批回执。一次真实会话对应一台设备、一份新输出目录。另一台设备需另测。保留人工核对、发布渠道、独立缓存破坏修复专项和过程性能分析的缺口。

## 发送端在原工程核对

在项目根准备 Python 3.11+、Node.js 22+、原始桌面 ZIP、解压所得 RFPORT04/first 和带完整 tools/ 快照的 raphael02 目录。将下面变量指向已交接的资料和未使用的仓外 ZIP 绝对路径。打包命令只读取原件，不打开手机、浏览器或监听端口。

~~~powershell
$tool = 'tests/refactor/targets/web/safari'
python -I -B -S -X utf8 "$tool/bundle.py" --archive $desktopZip --desktop $first --android $android --output $outputZip
~~~

发送端重新验证原始 11 份工具快照、Android 三份记录和桌面交付 ZIP。接收包只复制站点 191 项、更新目录 21 项和绑定文件的原始字节。Android 的 events.jsonl、result.json、warmup.jsonl 原样保留。工具原文、桌面命令日志、个人路径、浏览器配置、签名私钥和设备编号不随包传递。原始签发档和手机事件摘要分别为以下两项。

- 桌面事件为 `87b9ad9da49d1c5f55e590793ff214cf312561806891d7a0d822176cbfae4d84`。
- Android 事件为 `62e7e64cb476d929d71c175832a2b884b0206d3335c74af60020306edd68660c`。

另行交给接收方本次命令打印的 zip 和 inventory 两个 SHA-256。不要从待验压缩包重新计算期望值。受控场地只分发本包，没有公网部署授权。

## 接收端离线验收

Mac 需自备 Python 3.11+ 和 Node.js 22+。先将交接人独立提供的压缩包路径、压缩包摘要、清单摘要、全新解压路径分别代入 `archive`、`zip_pin`、`inventory_pin`、`dest`。解压到独立目录，不在工具包中写入日志或系统附加文件。

~~~sh
test "$(shasum -a 256 "$archive" | cut -d ' ' -f 1)" = "$zip_pin" || exit 1
test ! -e "$dest" || exit 1
python3 -I -B -S -m zipfile -e "$archive" "$dest" || exit 1
cd "$dest/RFPORT04-Safari" || exit 1
python3 -I -B -S -X utf8 handoff.py --inventory-pin "$inventory_pin" || exit 1
python3 -I -B -S -X utf8 test_handoff.py --inventory-pin "$inventory_pin" -v || exit 1
python3 -I -B -O -S -X utf8 test_handoff.py --inventory-pin "$inventory_pin" -v || exit 1
~~~

应看到同一站点清单 `4f8ae27fa631bc3584edd9bc60cac7ae875f0057ce8156fe3d0cd4d3fc2caf83`、六份签名清单、9 个 Android 业务回执和 Safari 未测。离线演练通过只代表工具与输入可复核。每次采集和复验都会重新检查清单、整站、程序集、ECDSA 签名以及 Android 实际收到的 212 项文件。

## 现场前提

HTTPS 源使用浏览器显示的规范地址。默认端口 443 必须省略。主机回环监听端口单独登记和传入。

1. 调度人另行授权并登记独占 Mac、单台已配对 USB 测试机、独立 Safari 测试环境、测试域、主机回环端口及本次仓外输出。仅连接该台 iPhone 或 iPad。现场核实物理设备和 Safari 身份。程序用指定的 ideviceinfo 查询 DeviceClass、ProductType、ProductVersion 三项，前后各一次，未验证本机工具版本。没有自动配对、枚举、UDID 采集和证书操作。多台设备、资料不匹配或不明确时停止。
2. 由场地负责人预先建立并确认仅本轮设备可达的私有直通路径。Mac 仅监听 127.0.0.1。Safari 使用已信任的独立 HTTPS 测试源，主机名限 .test、.local 或 .internal 后缀。若场地已有获准的手机本机回环透传，也可用带端口的 http://127.0.0.1。手机回环默认不会连接到 Mac。不得为测试更改信任、安全设置或一般网络配置。
3. 通道必须保留 Host、Origin、查询串、路径、内容、返回状态和时序。禁用该测试通道的缓存、重写、重试、状态替代与访问日志。禁止转发 Cookie、用户授权头或第三方流量。停站时须体现为网络失败或超时。网关返回 502、503、占位页、重定向或缓存成功页都会使本次离源验证无效。受控通道未经批准或没有这些能力时，保留未测并报缺项。
4. 新测试源和专用 Safari 环境必须没有既有站点数据。开始页核实安全上下文、Web Locks、Web Crypto、IndexedDB、Cache Storage 与 Service Worker。无法检查现有数据库或登记状态时拒绝。Safari 必须提供可区分的 iPhone 或 iPad 身份。桌面模式 UA、内嵌 WebView、模拟器、其他浏览器及拒绝弹窗时保留失败，不放宽条件。不要访问一般浏览页面或清除原有数据。

## 实测步骤

只有上述条件满足后才可运行。将 `ideviceinfo` 指向获准工具的绝对路径，`origin` 为 HTTPS 测试源或已批准的手机回环源，末尾不得有斜杠。`port` 为已预约 Mac 本机监听端口，`out` 为全新的包外绝对路径。不要将手机标识或个人姓名写入变量和记录。下面的两个确认参数记录现场授权，工具不会为操作者取得授权。

~~~sh
python3 -I -B -S -X utf8 receive.py --inventory-pin "$inventory_pin" --ideviceinfo "$ideviceinfo" \
  --origin "$origin" --port "$port" --out "$out" --paired-single-device --approved-private-route
~~~

- 只在本轮专用 Safari 新页输入终端显示的临时开始地址。临时地址含一次性控制路径，禁止公开或放入普通聊天。三次往返校时后自动进入原版 index.html?gesture。仅在核实 A 首帧且落盘后才交付已签发 B。无新签、无改包、无脚本注入。
- 观察 A 保持运行、旧依赖混装后退回 A、正确 B2 通过。主机停止监听并占位至少 20 秒。保持测试页前台，等待 B2 离线重载与依赖丢失后的回退。若网络状态不满足，不将连网结果视为离线成功。
- B3 待确认且终端给出提示时，在 ready 后 60 秒内只点一次页面的开窗按钮。第二页选择 A。站点校验同源、窗口关系和迟到确认拒绝，随后恢复 A 并确认 B4。弹窗或激活失败时不重试输入。
- 出现终端结束地址后，用同一测试页访问该地址完成后三次校时。保留原始 events.jsonl、result.json 和终端首次打印的事件 SHA-256。现场人员另行核对设备对应关系、输入来源、回环监听与通道回收，只关闭本轮测试页。不得清理普通浏览数据或擅自接管其他映射。

## 回收与复验

将首次单独记录的事件摘要传给 `events_pin`，使用同一接收包。成功目录只允许 events.jsonl 和 result.json 两份原件。带有 failure.json、其他文件、链接或缺少任一原件时拒绝。单独存放人工交接记录。

~~~sh
python3 -I -B -S -X utf8 replay.py --inventory-pin "$inventory_pin" --out "$out" --pin "$events_pin"
~~~

成功结果应有 9 个全新实例和十帧，按 A、A、B2、B2、A、B3、A、A、B4 选择，迟到确认为 stale_health，最后确认代数 12。重放检查停站区间、零资源传输、前后探测失败、设备时钟边界、签发身份、浏览器和会话。受信任的点击回执不能单独证明真人身份。单机配对见证仍需现场人员确认。记录中的首次执行时间、帧耗和 WebAssembly 堆仅描述本轮。

若中途失败，保留已有原件和 failure.json。缺少原始日志、独立摘要、清理确认、配对实体、可用专属通道或真实业务链中任一项都不能完成验收。先检查已登记的 Mac 服务、通道和测试页，再另选新目录复测。
