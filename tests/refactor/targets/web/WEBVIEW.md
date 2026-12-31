# RFPORT-04-SHELL · Android 系统 WebView 测试壳

本探针使用 Redmi Note 11T Pro 的系统 WebView 提供程序。浏览器业务来自 [RFPORT-04](README.md) 已封存的 run07，文件目录的 SHA-256 固定为 `63bbda474e19fb2228548aa9318af2b87ad3a6edfbcefc7b6582d9eaf686e326`。业务证据由 `mobile.py` 采集、`verify_mobile.py` 核验。WebView 结果单列，Android Chrome、iOS Safari、渠道准入和发行包仍需各自验收。

## 构建和离线验证

在仓根用 Python 3.11+ 和 PowerShell，指定两个尚不存在的仓外目录。下列两个入口不连接设备。测试使用新建 APK 的真实构建记录，用内存中的测试替身演练设备回执与失败分支。

```powershell
$web = 'tests/refactor/targets/web'
$out = 'C:/NovaWebShell04/b01'
$pin = python -B "$web/shell_apk.py" --out $out
python -B "$web/test_shell_apk.py" --build $out --pin $pin --work C:/NovaWebShell04/t01
```

本机工具来自 `C:/NovaRefPort02/jdk` 及 `C:/NovaRefPort02/tools/sdk`，使用 Android 36、Build Tools 36.0.0，最低 API 29。每次生成带 128 位随机后缀的独立包，在新建的仓外目录编译、转 DEX、对齐、签名和验签。签名密钥仅用于本轮测试，签发后移除临时密钥库。需要重试时重新构建，留存原始失败记录。

`$pin` 是 `build.json` 原始字节的 SHA-256，绑定主脚本、Java、清单、工具、APK、验签、权限和构建记录。交接前须独立检查包和摘要。若清单、Java 或脚本发生变化，原记录无法通过新源码复核。

## 真机边界

设备和端口由集成负责人统一调度。实际入口为 `mobile.py`，显式传入已预约单机的私有序列号、已审核的新构建目录和摘要。没有独立的壳安装或卸载命令。仅使用既有的 5037 服务，固定 ADB、端口和单台设备。拒绝后台、锁屏、模拟器、其他用户、未知 HOME、预约不匹配、缺少非替换安装支持或存在同名包及残留数据的目标。

- 主机端口 48627 和设备端口 48628 的映射由运行器独占管理。主窗口只载入 `http://127.0.0.1:48628/index.html` 加本轮令牌和站点摘要组成的片段。页面和 Service Worker 请求限制在这个源，运行器核对路径、请求时序、载荷和摘要。站点及浏览脚本须为审核过的 run07，禁止重定向。本探针只服务这份受控内容，不作为通用浏览器安全沙箱。
- 清单仅申请 INTERNET。显式 Activity 要求调用者具备 DUMP 权限。不开调试、文件或内容访问，不注入 JS、授予页面权限、另启浏览器或改系统设置。亮屏标志只作用于本 Activity。
- 主窗口由页面的 `window.open` 创建一次真实子窗口，保留 opener，目标片段仅多出 `.rival`。两个 WebView 共用应用的持久存储，上下排列。记录启动和结束时的应用身份、系统提供程序、前台与可见性、两窗口同时可见及关闭回执。要求同一进程，无焦点丢失、暂停或拦截。这里验证的是窗口状态和页面协议，未采集屏幕图像或逐帧像素。
- 使用 `install -R -t --user 0`。收到明确成功回执后，核对包名、唯一 UID、用户 0 UID、单一安装路径和设备端 APK SHA-256。身份绑定后即使业务执行或存证失败仍尝试回收。只在本轮 Activity 仍处于前台时显式返回原 HOME，卸载前再次核对身份，只卸载用户 0 的本次新包，随后查询含残留数据的包列表核空。若安装回执含糊、身份无法绑定或复核不符，拒绝自动卸载，保留失败证据交集成负责人检查。设备断连、脚本被强制终止等情况也需先核实回收结果。

## 复核

`<本轮>/shell/build/` 保留封存副本，`session.jsonl` 记录各阶段的主机单调时钟、软件包绑定、应用回执与回收结果。记录只保存启动 URL 摘要，不写序列号、完整令牌、命令或无关应用窗口。成功后生成 `session.json`。离线 `shell_apk.verify_session(shell_dir)` 从构建副本和原始事件重算摘要与结论，`verify_mobile.py` 交叉核对业务回执、断站、映射和壳记录。单独的 APK 构建、替身测试或壳回收记录均不能证明业务更新在真机成立。
