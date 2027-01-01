# Windows 首次确认的私有预写

[恢复契约](../../../../specs/012-game/contracts/recovery.md)要求初始化及首个有效业务帧完成后才允许确认。本专项单独测试[存储器](../../../../hosts/windows/application/boot/BusinessStore.cs)的准备、提交、中止与重读，使用人工调用模拟上层选择的确认时机。预写不改变正式选择记录和许可。确认仍在当前写锁内重读，正式换名成功才发布第 3 代。

## 输入和隔离

在 Windows x64、Python 3.11+、.NET SDK 10.0.405、CoreCLR 10.0.16 下，从项目根运行。独立保管同一批次交接文件、其摘要、四档构建根和该批封存的 `BusinessStore.cs` 摘要。先预约新的仓外目录。示例使用第 94 批现有签发件，允许在下一批签发前验证新版存储器。

- [驱动](run.py)复用[六个强停点](../store_cut/README.md)的输入检查。四个旧构建中的存储器互相逐字节一致并匹配独立摘要，格式源码匹配当前版本。另存当前存储器原件、插桩副本、夹具源码及程序集摘要。输入应用和 B 候选只读。不得用这组结果代验新版正式宿主。
- [夹具](Probe.cs)只编译仓外的当前存储器、格式代码和测试入口。按真实安装检查 A，调用存储器在自己的空用户目录暂存 B，故障仅针对新建文件。每案一个写入进程，随后两个独立冷读进程只接收 A 和信任公钥。三者均使用本次编译的存储器。没有签发、游戏实例、健康诊断、窗口或 GPU。
- 只在夹具副本的预写及回退强刷前后、唯一一次换名前后插入记录或注错。强停前必须收到对应子进程的进程号和切点，父进程通过创建时保留的句柄停止它，并对照暂停时与退出后的原始字节。每次准备强刷前也检查另一个独占读句柄可打开写者许可文件。
- [复核](prepared_proof.py)独立推导第 2 代尝试、第 3 代确认或隔离的完整字节、许可、草稿路径及哈希、两个冷读结果和剩余存档清单。原件复验绑定同一版源码。实窗反馈、首次输入、掉电和异机另验。

## 每档十四案

| 场景 | 提交结果与冷读 |
| --- | --- |
| reuse | 完整草稿先刷盘，复用相同路径，不再次刷写确认文件。两次读 B |
| corrupt、missing | 把草稿改成同长度第 4 代或移除。新路径重写并强刷后发布，读 B |
| write-failure、denied | 首次强刷前注入 IO 或权限错误。自有半成品清理，回退同步写入，读 B |
| occupied | 创建前由夹具占用同名文件，验证旧字节全程没有变化。改用新路径读 B |
| discard | 另一实例清理无法删除原草稿。原实例未确认即退出，清理两次。冷读隔离 B 并选 A |
| stale、revoked | 同一夹具中的第二个存储器先隔离，或撤销写者许可。旧尝试均报告 stale_health，读 A |
| changed | 在夹具的候选槽加入额外文件，拒绝确认并报告 candidate_changed。移除故障后读 A |
| error-before、error-after | 在换名前或后注入 IO 错误，不重试。前者保留完整草稿并读 A，后者读 B |
| confirm-before、confirm-after | 持锁时分别在换名前后强停。换名前第 2 代及草稿同时存在，读 A。换名后读 B |

## 复跑与独立复核

~~~powershell
$suite = 'tests/play/desktop/confirm_prepared'
$inputs = @('--public','E:/Nova94-build/public.json',
    '--pin','97e9b8e288c0ced1cd90517e9403aeec50faa696f7ccd2c13ac3bf22aa720845',
    '--build-root','E:/Nova94-build/build01',
    '--reference-store-pin','e291ebc4ccb7454261c02757199bc71714d037432a632e1c247cafb7dbd85a14')
$out = 'E:/Nova95-confirm/fresh'
$net = 'C:/NovaRFFlowRun/private/dotnet.exe'
$run = python -I -B -S -X utf8 "$suite/run.py" @inputs --dotnet $net --out $out
if ($LASTEXITCODE) { throw 'Confirmation probe failed' }
$pin = ($run | ConvertFrom-Json).pin
python -I -B -S -X utf8 "$suite/run.py" @inputs --check $out --result-pin $pin
if ($LASTEXITCODE) { throw 'Confirmation evidence changed' }
~~~

只读复核用交接方独立保管的 `result.json` 摘要与原输出目录，从 `--check` 命令开始，不启动 .NET。下面首条单测不依赖实测结果。再设置两个环境变量可复核全部原件并验证篡改反例，变动仅落在临时副本。

~~~powershell
python -I -B -S -X utf8 -m unittest discover -s $suite -p "test_*.py" -v
$env:NOVA_CONFIRM_PREPARED_RESULT = $out
$env:NOVA_CONFIRM_PREPARED_PIN = $pin
python -I -B -S -X utf8 -m unittest discover -s $suite -p "test_*.py" -v
~~~
