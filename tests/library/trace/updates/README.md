# 从修改追到原局首次使用

[TEST-010-12 与 V07](../../../../specs/010-library/contracts/README.md) · [验收与实测](../../../../specs/010-library/evidence/TASK-010-12.md) · [同帧查询](../README.md)

这个外部游戏在同一实例里演示两种修改。A → B 替换共享图片，主场景和预览沿用原来的字段。P → Q 只改布局节点 20 的实例赋值，预览变绿，另一个同模板实例和主场景仍用红图。项目按需显示两个 World。被隐藏时能完成准备和切换，首次使用须等该对象真正参与提交。

## 从已安装的包运行

在仓库根使用[上一级工具环境](../README.md#从安装包复跑)。`$Zip` 是 09 的完整工具 ZIP，`$WinCPU` 和 `$WebCPU` 是 10 同版的 CPU 安装根。`$Dxc`、`$Node`、`$Em`、`$Cache`、`$Chrome`、`$Nm` 的意义与上一级一致。`$Dumpbin` 指向 MSVC x64 工具目录下的 dumpbin.exe。`$Out` 指向新的仓外工作路径，允许已有空的父目录。每一步的输出目录都必须是新路径，失败后保留日志。确认每条命令退出码为零再执行下一步。

```powershell
$T = 'tests/library/trace'
$U = "$T/updates"
$Wasm = @('--node', $Node, '--emscripten', $Em, '--cache', $Cache)
python -I -B -S "$U/fixtures.py" --sdk $Zip --out "$Out/data"
$env:NOVA_UPDATE_DATA = "$Out/data"
python -B -m unittest discover -s $U -p "test_*.py"

python -B "$T/windows_sdk.py" --sdk $WinCPU --dxc $Dxc --jobs 4 --out "$Out/w1"
python -B "$T/web_sdk.py" --sdk $WebCPU @Wasm --jobs 6 --out "$Out/b1"
python -B "$U/windows_sdk.py" --sdk "$Out/w1/sdk" --jobs 4 --out "$Out/wp"
python -B "$U/web_sdk.py" --sdk "$Out/b1/sdk" @Wasm --jobs 6 --out "$Out/bp"
python -B "$U/windows_sdk.py" --from-sdk "$Out/wp/sdk" --apps --jobs 4 --out "$Out/wa"
python -B "$U/web_sdk.py" --from-sdk "$Out/bp/sdk" --apps @Wasm --jobs 6 --out "$Out/ba"

python -B "$U/header_check.py" --baseline --sdk "$Out/w1/sdk" --out "$Out/wh1"
python -B "$U/header_check.py" --baseline --sdk "$Out/b1/sdk" @Wasm --out "$Out/bh1"
python -B "$U/header_check.py" --sdk "$Out/wp/sdk" --out "$Out/wh"
python -B "$U/header_check.py" --sdk "$Out/bp/sdk" @Wasm --out "$Out/bh"
python -B "$U/shipping.py" --target windows --sdk "$Out/wp" --apps "$Out/wa" --fixtures "$Out/data" --tool $Dumpbin --out "$Out/ws"
python -B "$U/shipping.py" --target web --sdk "$Out/bp" --apps "$Out/ba" --fixtures "$Out/data" --tool $Nm --out "$Out/bs"
```

`--sdk` 在生产和头文件检查中指向安装目录，`--from-sdk` 也指向安装目录。保留 01 的 `sdk` 及其同级 `sdk.json`、`inputs.json`，供 02 校验安装和纹理接口。`shipping.py` 读取生产及应用输出根，检查清单、公开头、实际库、链接图和发行入口。制作发行包的进程不依赖开发会话。

### 在真实硬件上采集

先预约独占显卡、Chrome 测试配置和空闲回环端口。使用启用验证层的 D3D12 硬件和支持硬件 WebGL2 的桌面 Chrome。分开启动两个平台，确认上一进程已退出。故障档只在本应用的测试设备中使最后一张图上传失败。

```powershell
python -B "$U/session.py" --target windows --build "$Out/wa" --data "$Out/data" --out "$Out/win"
python -B "$U/session.py" --target web --build "$Out/ba" --data "$Out/data" --chrome $Chrome --port 49303 --out "$Out/web"
python -B "$U/verify.py" --windows "$Out/win" --web "$Out/web" --windows-build "$Out/wa" --web-build "$Out/ba" --data "$Out/data" --out "$Out/check"
```

`win` 和 `web` 各有六个子目录。开发和故障各跑 AB、PQ，另跑只读控制拒绝和只提供 `--play` 的发行档。`events.jsonl` 保留请求、原文与响应。`check/summary.json` 关联采集脚本、输入制品、应用和每组报告。脚本有变更时需要按新版本重新采集，旧档可在原始环境重放。区域、截图、来源、进程与消息顺序分别核验。只比较相同动作下的记录，轮询次数允许不同。

### 单独运行 CPU 回归

从有 x64 MSVC 开发工具的 PowerShell 新开构建目录。`NOVA_UPDATE_DATA` 指向本次 ABPQ 的输出，`NOVA_TRACE_DATA` 指向上一级 A/M 的输出。两套数据各有自己的交付清单。用独立的新目录保存它们。

```powershell
$S = "$Out/wp/sdk"
python -I -B -S "$T/fixtures.py" --sdk $Zip --out "$Out/trace-data"
$Prefixes = "$S/runtime;$S/updates/world;$S/updates/resources;$S/graphics/fault;$S/trace/fault"
cmake -S $T -B "$Out/cpu" -G Ninja -DCMAKE_BUILD_TYPE=Release "-DCMAKE_PREFIX_PATH=$Prefixes" -DNOVA_SHIPPING=OFF -DNOVA_WORLD_UPDATES=ON -DNOVA_TRACE_UPDATES=ON -DNOVA_GRAPHICS_TRACE=ON -DNOVA_GRAPHICS_TESTS=ON -DNOVA_TRACE_CHECKS=ON "-DNOVA_UPDATE_DATA=$Out/data" "-DNOVA_TRACE_DATA=$Out/trace-data"
cmake --build "$Out/cpu" --parallel 4
ctest --test-dir "$Out/cpu" -N
ctest --test-dir "$Out/cpu" --output-on-failure
```

完整发现清单为十项。四项同帧检查与 `update_channel` 无需工程。A/M 解锁 `scene_test`，ABPQ 解锁 `update_transaction`、`update_retire`、`update_stages` 和 `update_return`。只给更新数据会发现九项。Node/Wasm 复测还须设置 Emscripten 工具链、Node 模拟器和五个绝对包目录（分别为 bp/sdk 下的 runtime、updates/world、updates/resources、graphics/fault、trace/fault 中的 lib/cmake/Nova包名）。用实际交付文件访问测试时只给相应 Node 目标启用 NODERAWFS。

`update_return` 在 Q → P 回切时让旧代占用 80 B、Q 占用 264 B、总预算只有 528 B，验证候选恰好占用 184 B。降至 527 B 时应报告差 1 B，保留 Q 与旧红图读者，释放该读者后在同一实例以 448 B 重试成功。没有读者、驻留优先级或依赖指向绿图时不读其分包。场景或批次仍使用它、优先级仍保留它时必须继续预检，缺包要拒绝，恢复后再试。

[重复查找用例](../packages/CMakeLists.txt)另取两个各自完整的 Runtime、Modules（带 Services）和 Metadata 的移位安装根 `$A` 与 `$B`。分别包含三个包的 `lib/cmake` 子目录。未知必选组件、依赖缺失、跨根重查应被拒绝。同一根重复查找或按需增加组件必须可用，最后运行原生消费者。

```powershell
cmake -S "$T/packages" -B "$Out/imports" -G Ninja -DCMAKE_BUILD_TYPE=Release "-DA=$A" "-DB=$B"
cmake --build "$Out/imports"
ctest --test-dir "$Out/imports" --output-on-failure
```

另用独立安装根 `$Mixed` 复测时，保留其头和库，仅将 lib/cmake 联接到 A 的 lib/cmake，在全新构建目录追加 `"-DMIXED=$Mixed"`。三包均应拒绝混用，随后可恢复 A。整个安装根的等价别名仍可用。

[Trace 依赖检查](../packages/chain/CMakeLists.txt)直接使用 02 的完整 SDK。准备两棵独立的同平台安装树，以下以 Windows 为例。先拒绝未知必选组件，随后从已找到的 Trace 向下切换 Graphics、Resources、World 或 Runtime 的安装目录，或禁用其中一包。缺少可选 WorldResources 时基础资源包仍可用。每次失败后须在同次配置中恢复。Web 按前述 Node/Wasm 的工具链配置执行，并将两棵树换成 Web 版。

```powershell
Copy-Item -LiteralPath "$Out/wp/sdk" -Destination "$Out/other-win" -Recurse -ErrorAction Stop
cmake -S "$T/packages/chain" -B "$Out/chain-win" -G Ninja -DCMAKE_BUILD_TYPE=Release "-DFIRST=$Out/wp/sdk" "-DOTHER=$Out/other-win"
```

## 如何读一次换图

1. [建议生成器](../../../../tools/qa_cli/trace_suggestions.py)对照两个项目、制品及来源清单，只给出有条件的方案。[项目控制者](exercise.py)核回双方摘要和活动状态，取得暂停控制权后发送 `project` 命令。给 `detach` 预留最后一个可用序号。撤销控制、旧挂载、对象换代、改写同值、待提交编辑都要重新判断。
2. [应用](game.cpp)决定词表和授权。`publish` 携带目标及原目录的交付和来源摘要，再带设备、授权代次、写入序号与生效层。PQ 还携带 `IDENTITY` 定义的 22 项完整身份。控制者不能指定任意路径、脚本或内存地址。普通版本不注册该项目入口。
3. 受理、准备、下一次成功开帧发布、首次实际使用和原生呈现分开记录。`show main` 时预览不可见，接着两步 `show none`，再 `show both`。旧图按旧票取回。Web 原生呈现字段为零，无提交步骤可能没有可测耗时。故障档最后一张图上传失败，原局继续读旧图，消除故障后才可换版。
4. 查询原帧的有效赋值使用 [trace_assignments.resolve](../../../../tools/qa_cli/trace_assignments.py)，传原帧、绘制记录、同回执的历史项目状态和**原目录**。静态映射只能定位声明。同值运行覆盖无法单看颜色判断生效层。缺少证据时报告原因，避免套用当前模板。
5. 在同一进程保留无遮挡对照，另用直提批次和裁剪的半透明 UI 遮挡 A/B 主场景的 (8,8) 或 P/Q 预览的 (24,8)。查整区时有四条记录，单点有场景、直提 101、UI 102 三个候选。两次附加绘制都读主场景的图，所以 Q 的绿色预览上仍叠有红色批次。核对全图、批次身份和每层来源。故障后旧帧仍可读，恢复后再取旧票，不能套用新挂载的来源映射。
6. Web 的 `requests.json` 用 `at` 记录服务端备齐内容及摘要、将记录写入公共日志的时刻。并发图标和脚本的开始次序可以不同。复核时直接使用原记录顺序，时间倒退、跨越页面生命周期或有请求未配对应拒绝。

## 分发文件预检

[分发检查](distribution.py)用 `shipping.py` 生成时记录的两份 isolation.json 摘要（`$WinPin`、`$WebPin`）核对构建时源码、实际 SDK、编译单元、链接命令、最终交付目录和配对的开发映射。只在新的 Windows 夹具目录生成最小运行选集，真实交付目录须直接检查完整目录。Web 取已经执行过的测试站点。两者都只覆盖 V07 的 A 样本，正式平台包按 TEST-010-14 另验。

```powershell
$Win = "$Out/selection-win"
New-Item -ItemType Directory -Path "$Win/s/windows/A" -ErrorAction Stop | Out-Null
Copy-Item -LiteralPath "$Out/wa/build-ship/nova_trace_app.exe" -Destination $Win -ErrorAction Stop
foreach ($Name in 'catalog.json','delivery.json','onDemand.pack','startup.pack') {
    Copy-Item -LiteralPath "$Out/data/out/s/windows/A/$Name" -Destination "$Win/s/windows/A" -ErrorAction Stop
}
python -I -B -S "$U/distribution.py" --apps "$Out/wa" --stage $Win --isolation "$Out/ws/isolation.json" --sha256 $WinPin --dev-map "$Out/data/out/d/windows/A/sources.json"
python -I -B -S "$U/distribution.py" --apps "$Out/ba" --stage "$Out/web/ship/site" --isolation "$Out/bs/isolation.json" --sha256 $WebPin --dev-map "$Out/data/out/d/web/A/sources.json" --runner "$T/browser.py"
```

同设备改尺寸并回查原帧的步骤见[显示表面复跑](../surface/README.md)。使用该节指定的基础安装档和 A/M 夹具。
