# 开发档多图预览复验

[PLRACE](../../../../specs/012-game/contracts/install.md) · [公开开发库](../../../../engine/library/direct_preview/README.md) · [原三槽用例](../../../refactor/consumer/preview/probe.cpp)

在 Windows x64 的 MSVC 开发者 PowerShell 中从仓库根执行。准备 CMake、Ninja、DXC、Python 3.11+ 和 [PLAY Windows SDK](../../../../docs/engineering/PLAY_SDK.md)。开发库使用该安装物的 `native-sdk/runtime` 和 `native-sdk/resources`。构建输出另放到空目录。安装摘要从可信交付记录取得。先按随包说明用 `doctor` 核对文件。

## 构建与无窗口检查

~~~powershell
$ErrorActionPreference = 'Stop'
$sdk = 'E:/NovaPlaySdk1dc/验收 01/NovaSDK'
$basePin = '7e0dc8d9edd668ffe87c2da726cee5b5b077640faa290cfc813f750155cb9f83'
if ((Get-FileHash -Algorithm SHA256 "$sdk/sdk.json").Hash -ne $basePin) { throw 'SDK pin' }
$native = "$sdk/native-sdk"
$root = "E:/NovaCap-$([guid]::NewGuid().ToString('N'))"
New-Item -ItemType Directory -Path "$root/tmp" | Out-Null
$env:TMP = $env:TEMP = "$root/tmp"
$p = 'tests/play/flow/capacity'
$flags = @('-G', 'Ninja', '-DCMAKE_BUILD_TYPE=Release', '-DCMAKE_EXPORT_COMPILE_COMMANDS=ON')
cmake -S engine/library/direct_preview -B "$root/build" @flags -DNOVA_SHIPPING=ON "-DCMAKE_PREFIX_PATH=$native/runtime;$native/resources" "-DCMAKE_INSTALL_PREFIX=$root/sdk" "-DCMAKE_SHARED_LINKER_FLAGS=/MAP:$root/preview.map"
if ($LASTEXITCODE) { throw 'configure producer' }
cmake --build "$root/build" --parallel 4 --target install
if ($LASTEXITCODE) { throw 'install preview' }
dumpbin /exports "$root/sdk/bin/NovaDirectPreview.dll" | Set-Content -Encoding utf8 "$root/exports.log"
if ($LASTEXITCODE) { throw 'exports' }
$dllPin = (Get-FileHash -Algorithm SHA256 "$root/sdk/bin/NovaDirectPreview.dll").Hash.ToLowerInvariant()
$flags += "-DNovaDirectPreview_DIR=$root/sdk/lib/cmake/NovaDirectPreview"
cmake -S $p -B "$root/check" @flags
if ($LASTEXITCODE) { throw 'configure consumer' }
cmake --build "$root/check"
if ($LASTEXITCODE) { throw 'build consumer' }
ctest --test-dir "$root/check" -V
if ($LASTEXITCODE) { throw 'contract' }
cmake -S tests/refactor/consumer/preview -B "$root/old" @flags "-DCMAKE_INSTALL_PREFIX=$root/old-ready"
if ($LASTEXITCODE) { throw 'configure original' }
cmake --build "$root/old" --target install
if ($LASTEXITCODE) { throw 'install original' }
python -I -B -S -X utf8 "$p/test_capacity.py"
if ($LASTEXITCODE) { throw 'receipt tests' }
~~~

两个消费者单独链接安装后的 `Nova::DirectPreview`。旧探针原样编译并单独编译公开头。无窗口检查仅核对调用约定、拒绝空窗口、无效句柄、导出及回执判据。新版保留六个原导出，增加 `OpenWithCapacity`。缺任意一个或混入额外导出均须拒绝。

## 独占设备后实测

按[协作规程](../../../../docs/engineering/COLLABORATION.md)取得 `Windows-GPU` 后执行。工具只启动自行编译的两份测试程序，各自在独立目录创建隐藏的 Win32 窗口，串行使用硬件 D3D12。读取结果后交回设备。

~~~powershell
$check = @('-I','-B','-S','-X','utf8',"$p/check.py",'--work',$root,'--dll-pin',$dllPin)
$result = python @check --device "$root/device01" | ConvertFrom-Json
if ($LASTEXITCODE) { throw 'device' }
$result
python @check --verify "$root/device01" --pin $result.pin
if ($LASTEXITCODE) { throw 'offline review' }
~~~

先确认容量 0、33 和无符号 32 位最大值在启动前拒绝。默认三槽、显式 1、16、32 槽及再次默认三槽各提交两帧。第一帧满载并绘制独立白刷。第二帧替换最后一槽，旧句柄必须失效，拒绝后同一序号仍能用新句柄提交。每帧逐像素核对 132 × 8 个 RGBA8 值，确认回收完毕再关窗。原三槽程序另验六帧和四份读回图，其余两帧分别禁用读回与提供过小的缓冲区。

## 重查本批原件

本机使用 MSVC 14.52、Windows SDK 10.0.26100、CMake 4.5 和 RTX 3060 Ti。两份程序使用同一安装 DLL。首次记录位于 `E:/NovaS4-Cap/device01`。以下命令只核对已有二进制、导出票据和原始记录，不需要设备。重建时 PE 时间戳可能变化，使用新批次的摘要。

~~~powershell
python -I -B -S -X utf8 tests/play/flow/capacity/check.py --work E:/NovaS4-Cap --dll-pin 63c66fbeed151de06929ad9b471a657eb6f7a810eac505c0c1e5ee287ac472bd --verify E:/NovaS4-Cap/device01 --pin e034b091ca69c3028f509a8579db139b0a65dd89f09f0df36cca9829aea852b5
~~~

本批测试验证原生预览库的设备提交和读回。游戏的可见客户区、来源 PNG、玩家资源包、输入和业务结果在各自工程中另验。
