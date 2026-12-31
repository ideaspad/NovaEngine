# 移动浏览器同包验收工具（LBSHIP-05）

适用范围为 SPEC-010 的 `TASK-010-13`、`LBSHIP-05`、`FR-010-13` 和 `TEST-010-13`。验收口径见[平台矩阵](../../../../docs/architecture/target/platforms.md)与[桌面 Web 验收](../web/README.md)。

本目录只验证与 `LBSHIP-03` **完全同一套冻结 Web 制品**（`matrix.json` 及其 4 个标准 Web 包：`development/native`、`development/managed`、`shipping/native`、`shipping/managed`），不重新编译站点，不接受桌面仿真、无头浏览器、软件 WebGL 或缺任一真机的部分通过。

## 离线自检与矩阵绑定

在项目根使用 Python 3.11+ 运行：

```powershell
python -B tests/library/platform/mobile_web/test_mobile_web.py -v
python -B tests/library/platform/mobile_web/verify_mobile.py check-matrix `
  --matrix F:/NovaRuns/SHIP27/desktop-w2-b3/matrix.json `
  --matrix-pin 7d3c6ee8517a18310e8a46843c12a6c97a6f18ee3d431930c8c1130b2f632ec1
```

## 在 Android Chrome 采集正式游戏会话

先独占预约真机，确认 ADB 授权、屏幕解锁、Chrome 可启动，核对本批 ADB 服务、端口及序列号。下列示例用设备回环服务，适用于共用 ADB 的 Windows 主机。测试不重启 ADB 服务，不覆盖已有端口映射。不要在测试中切换页面或改变旋转设置。

用 NDK r28c 编译[测试服务](device_http.cpp)。在仓外空目录中执行下面的命令，`$source` 指向仓内的源文件，`$ndk` 指向 NDK 的 `toolchains/llvm/prebuilt/windows-x86_64/bin`。此程序单独核验，不打进游戏发行包。

```powershell
Copy-Item -LiteralPath $source -Destination ./device_http.cpp
& "$ndk/clang++.exe" --target=aarch64-linux-android29 -std=c++20 -O2 -Wall -Wextra -Werror -pedantic -fno-exceptions -fno-rtti -nostdlib++ '-Wl,--build-id=sha1' '-Wl,-z,relro,-z,now' '-Wl,-Map,device_http.map' -o device_http device_http.cpp
Get-FileHash -LiteralPath ./device_http -Algorithm SHA256
```

回到仓库根。示例中的 `$helper` 是已审核的 Android ARM64 程序路径，`$helperPin` 取同批独立复编核对的 SHA-256 小写值。`$adb`、`$port`、`$serial` 分别取已验证的客户端、服务端口和预约设备。`$run` 和 `$review` 使用不同且尚未创建的仓外目录。四个组合逐个运行，分别保存首次取得的摘要。

| 目录 | 包身份 | 游戏启动记录 |
| --- | --- | --- |
| dn | web/development/native | dev、native |
| dm | web/development/managed | dev、managed |
| sn | web/shipping/native | ship、native |
| sm | web/shipping/managed | ship、managed |

```powershell
$matrix = 'F:/NovaRuns/SHIP27/desktop-w2-b3/matrix.json'
$pin = '7d3c6ee8517a18310e8a46843c12a6c97a6f18ee3d431930c8c1130b2f632ec1'
python -B tests/library/platform/mobile_web/run_chrome_session.py capture `
  --matrix $matrix --matrix-pin $pin --package-key web/development/native `
  --package-dir F:/NovaRuns/SHIP27/b/b3/dn --adb $adb --adb-port $port --serial $serial `
  --device-http $helper --device-http-pin $helperPin --launch intent --out $run
```

1. 先用冻结矩阵核对回执和应用目录。设备上的测试程序在独立临时目录中运行，站点文件放在内存里。用 `NOVAHTTP2` 分行传输十六进制数据，再按原始字节逐件读回，避免 Windows 文本管道截断 WASM。浏览器取得的 HTTP 内容仍是冻结文件的原字节。
2. `intent` 打开带随机标记的启动页。`cdp` 需要 Chrome 已运行并能创建独立目标。两种方式都核对新页面 ID 与完整 URL。遇到身份冲突时保留现场，不关闭未知页面。只有显式省略设备程序和对应摘要时才会改用主机 HTTP 加 ADB 反向映射。
3. 驱动通过 Chrome 调试协议派发触摸和取消，读取真实视口、画布、目标代次与呈现记录。它会转动系统显示方向，用第二个测试页触发后台切换，触发 WebGL 上下文丢失和恢复，验证恢复后触摸，最后通过应用退出按钮收尾。输入来源为浏览器自动化，不作人工手指操作记录。
4. 核对原始旋转设置、两个临时标签、转发和服务的收尾状态。中断时保留失败记录及设备回执。先查对应序列号、地址、目录和文件身份，再处理本次遗留项。禁止按空白页、公共前缀或所有映射做批量清理。

### 独立重放

把采集端首次输出的 `capture` 摘要交给复核人保存为 `$capturePin`。重放只读原件，无需接入设备。在全新的复核目录生成会话、截图核对记录与结论。

```powershell
python -B tests/library/platform/mobile_web/run_chrome_session.py replay `
  --matrix $matrix --matrix-pin $pin --capture "$run/capture.json" `
  --capture-pin $capturePin --out $review
```

检查 `http.phone.json` 的逐件回读、发送顺序、退出码及清理记录，对照 `http.json` 和 `http.lifecycle.json`。比对原始命令、事件与七个阶段的画面。独立复核使用 `session.json` 及其首次摘要，单包成功仅表示这一份 Android Chrome 记录通过。

## 仅投放站点

先将冻结桌面包解包到独立仓外目录，在已获 USB 调试授权并独占预约的物理 Android 设备上，通过内存核验后的本地回环 HTTP + `adb reverse` 投放站点：

```powershell
python -B tests/library/platform/mobile_web/run_android_chrome.py `
  --matrix F:/NovaRuns/SHIP27/desktop-w2-b3/matrix.json `
  --matrix-pin 7d3c6ee8517a18310e8a46843c12a6c97a6f18ee3d431930c8c1130b2f632ec1 `
  --package-key web/shipping/managed `
  --package-dir <仓外解包目录> `
  --adb <adb.exe 路径> `
  --serial <独占设备序列号> `
  --out <仓外输出目录>/http.json
```

程序在退出时自动移除该端口的 `adb reverse` 并关闭本地 HTTP 服务。

## 在 iOS Safari 采集并离线组装

在已配对的 Mac 上使用 Python 3.11+ 和 Xcode 的 `xcrun`。每次只服务一个包，四个包使用四个新目录。先核对实机预约、UDID、包和矩阵摘要，记录系统与 Safari 版本。以下示例从仓库根运行。`matrix` 指向原 b3 的 `matrix.json`，在其同级的 `packages/` 目录保留原始 Web ZIP。`package` 指向包含 `receipt.json` 和 `app/` 的原包解压目录，`run` 指向仓外新目录。`host_ip` 使用仅供本次验收的局域网地址。

```sh
tool=tests/library/platform/mobile_web/run_ios_safari.py
matrix_pin=7d3c6ee8517a18310e8a46843c12a6c97a6f18ee3d431930c8c1130b2f632ec1
key=web/shipping/managed
python3 -B "$tool" --matrix "$matrix" --matrix-pin "$matrix_pin" \
  --package-key "$key" --package-dir "$package" --udid "$udid" --xcrun /usr/bin/xcrun \
  --bind-host "$host_ip" --advertise-host "$host_ip" --port 0 \
  --out "$run/http.json" --session-template "$run/template.json"
```

1. 在这台设备的 Safari 打开服务打印的地址，保持同一次加载。用 Web 检查器保存完整 UTF-8 控制台导出到 `console.log`，每条 `NOVA_WEB` 事件占一行。记录真实触摸、取消、旋转、隐藏恢复、WebGL2 丢失与重建、恢复后触摸和退出。保留原始环境读数、触摸及截图记录。
2. 在另一终端运行下面的命令，取得读取当前页面的 JavaScript 表达式。在旋转前后各等到对应画面已呈现，再在同一页面的检查器中各执行一次打印出的表达式，按时间顺序保留两次 JSON 结果。使用设备实测的视口、屏幕方向、时间及画布像素尺寸。固定 16∶9 画布旋转后仍可保持宽大于高。若浏览器缺少方向读数，或读数与实际视口、重建和呈现不相符，保留原始材料和缺项。

```sh
python3 -B -c "import sys; sys.path.insert(0,'tests/library/platform/mobile_web'); import cdp_capture; print('JSON.stringify(' + cdp_capture.ROTATION_EXPRESSION + ')')"
```

3. 收集开发档 `novaInspect` 是否存在及停止后的实际返回值，同时核对发行档未暴露该入口。退出后在服务终端按回车，待服务关闭并写出原始 HTTP 记录和模板。保留首读摘要。将模板复制为 `observations.json`，仅补入 `environment` 下实测的 `maxTouchPoints`、`webglVendor`、`webglRenderer` 和 `observation` 下的 `novaInspectPresent`、`novaInspectAfterStop`、`rotation`。后者为两个对象组成的数组。保留 `events` 为空数组，组装时只从控制台导出取事件。
4. 分别独立记录原始 HTTP 文件、完成的观察记录和原始日志的 SHA-256，按顺序使用 `http_pin`、`observations_pin` 和 `console_pin`。下面的离线命令不启动服务。仅使用新输出路径，保存标准输出中的输入摘要与 `sessionPin`，另行核对设备采集过程。

```sh
python3 -B "$tool" assemble --matrix "$matrix" --matrix-pin "$matrix_pin" \
  --package-key "$key" --capture "$run/http.json" --capture-pin "$http_pin" \
  --observations "$run/observations.json" --observations-pin "$observations_pin" \
  --console "$run/console.log" --console-pin "$console_pin" --out "$run/session.json"
```

离线命令与直接提交会话都会核对设备身份、本次送达的启动脚本、WASM 和两套内容。本服务使用 `no-store` 并只返回成功状态 200，不能用只收到 304 的请求补证。矩阵声明的 Web ZIP 必须可读。程序按矩阵逐包核对 ZIP 和回执，并将每条响应的摘要、长度与其中的应用文件比对。无归档信息的离线夹具无法独立核对实际文件长度。

每包还需同一次会话的原始 PNG 和[截图清单](check_screenshots.py)。Safari 使用未缩放、未裁剪的页面视口 PNG。截图时独立保留完整读数，`shots[].geometry` 仅选用同次测得的 `nowMs`、`innerWidth`、`innerHeight`、`screenWidth`、`screenHeight`、`type`、`angle`、`dpr`、`x`、`y`、`cssWidth`、`cssHeight`、`width` 和 `height`。含 `visualViewport` 的整份读数用于上述旋转记录，直接放进截图几何会进入 Chrome 表面截图校验并要求 CDP 原件。不要从另一时刻的旋转记录复制值。

按完整事件数组从 0 起记录每次截图的 `presentIndex`，并保留对应呈现的帧、版本、设备与目标代次、画布尺寸、捕获几何和结束时间。新清单应带上该会话的 `sessionPin`，提供时由矩阵核对。旧清单可省略此字段，若两批画面和时序完全相同，仍须依靠独立保存的原始材料区分来源。组装成功后继续在下面的矩阵中复核，合成测试不能签收真机。

### 从原始记录复核 Safari 会话和截图

可在无设备的电脑上使用以下命令。将 `session_pin` 和 `shots_pin` 设为独立保存的会话和截图清单 SHA-256。每包追加一组 `--session`、`--screenshots` 和 `--safari-replay`。最后一项依次指定 HTTP 记录、补齐的观察表和控制台导出。保留同版桌面 ZIP，截图清单须写入对应的 `sessionPin`。

```sh
python3 -B tests/library/platform/mobile_web/check_mobile_matrix.py \
  --matrix "$matrix" --matrix-pin "$matrix_pin" \
  --session "$run/session.json=$session_pin" --screenshots "$run/screenshots.json=$shots_pin" \
  --safari-replay "$run/http.json=$http_pin" "$run/observations.json=$observations_pin" \
    "$run/console.log=$console_pin"
```

程序按包重新执行 `assemble` 的校验，并在内存中逐字节复原会话，核对会话摘要、截图清单、PNG 和呈现时序。复核成功的单元格在 `safariReplay` 列出五份文件的摘要及 `deviceExecution=not_run`。离线复核不会启动服务，仍需独立的真机采集和复核。指定复核但缺少对应原件或校验失败时退出 1。仅提交一包时，即使该包通过，矩阵仍因其余项缺证退出 2。省略 `--safari-replay` 时沿用原有会话和截图检查。

## 门禁复核

提供视口转屏记录的会话也会单独复核指针配对、取消后输入清零、坐标换算、隐藏时挂起和恢复后呈现。新批次请保留完整的坐标、宿主输入、回执和退出计数。Chrome 与 Safari 的原始采集重放都检查触摸坐标，标记为 `syntheticControlOnly` 的采集不能用于验收。带宿主记录时，恢复后的首个触摸按下和抬起都须有同帧匹配的输入与下一帧的游戏回执。点按退出按钮后应在同一帧依次记录 `quit`、`release`、`stopped` 并结束事件流。

Chrome 的完整采集复核要求 `capture.json`、`rotation.json` 与 HTTP 记录的设备串号一致，且 HTTP 设备记录包含 ARM64 ABI。允许 Chrome 简化系统版本与机型。调试协议和页面的用户代理、已安装 Chrome 的主版本须一致。首帧呈现后采集环境，取消触摸后执行两次转屏测量，停止后确认 `novaInspect` 已撤销。驱动七张截图的预期颜色依次为红、绿、红、红、红、红、绿。复核保留退出计数和原始命令及响应。旧的精简会话可用于已有字段的回归，不能替代新采集缺失的原始材料。

分别收集 Android Chrome 和 iOS Safari 四档同版制品的独立会话和首读摘要。下面用红米四档归档演示。第一个命令校验会话，第二个命令同时校验截图、交互命令和响应。两者都应报告 Android Chrome 四档通过、iOS Safari 四档未执行，整体退出码为 2。

```powershell
$batch = 'F:/NovaRuns/MOB28'
$index = "$batch/lead/web6-pin.json"
$expected = 'd046b05998915737678e34fda3ed6a0a289e4b468a545a06bd783c658657d243'
if ((Get-FileHash -LiteralPath $index -Algorithm SHA256).Hash -ne $expected) { throw '首读清单与归档不符' }
$inputs = Get-Content -LiteralPath $index -Raw -Encoding UTF8 | ConvertFrom-Json
$common = @('--matrix', $inputs.matrix, '--matrix-pin', $inputs.pin)
$sessions = @()
$pictures = @()
foreach ($tag in @('dn', 'dm', 'sn', 'sm')) {
    $run = "$batch/web13/run-6/$tag/live"
    $capturePin, $sessionPin = $inputs.captures.$tag
    $capture = "$run/capture.json"
    if ((Get-FileHash -LiteralPath $capture -Algorithm SHA256).Hash -ne $capturePin) { throw "采集记录已变化 $tag" }
    $files = (Get-Content -LiteralPath $capture -Raw -Encoding UTF8 | ConvertFrom-Json).files
    $shotsPin = $files.'drive/screenshots.json'
    $sessions += @('--session', "$run/review/session.json=$sessionPin")
    $pictures += @('--screenshots', "$run/drive/screenshots.json=$shotsPin", '--capture', "$capture=$capturePin")
}
python -B tests/library/platform/mobile_web/verify_mobile.py verify-gate @common @sessions --require-android-rotation
python -B tests/library/platform/mobile_web/check_mobile_matrix.py @common @sessions @pictures
```

验收新批次时，替换路径和独立保存的摘要，逐档追加对应输入。带 Chrome 浏览器表面截图的记录需要同一次采集的 `--session`、`--screenshots` 和 `--capture`，三者采用 `路径=SHA256`。核验 iOS Safari 时附上该机采集的会话和截图。每项验收只采用所属平台的原始证据。

- 仅当 **Android Chrome** 与 **iOS Safari** 均在真实硬件设备上通过全部 4 组冻结包（逐件 HTTP 摘要一致、真实触摸与取消、横竖屏旋转重建、页面隐藏恢复、`webglcontextlost`/`webglcontextrestored` 后设备代次递增及恢复后有效触摸换色、发行档无 `novaInspect`/`sources.json`、干净退出）时，返回 `verdict: "PASSED"`（退出码 `0`）。
- 缺任一端或任一包时返回 `verdict: "BLOCKED"`（退出码 `2`）；伪造、篡改或桌面仿真返回退出码 `1`。
