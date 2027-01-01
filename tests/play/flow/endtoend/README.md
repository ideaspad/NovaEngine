# 从单个完整源包到四档随包 A

[正式玩法与工具](../../../../docs/engineering/PLAY_APPLICATION.md) · [独立判据](../oracle/README.md) · [签发与声明](../../../../sdk/packaging/application/build/README.md) · [业务追踪](../../session/results/README.md) · [封存](../../../../tools/cli/verify/seal/README.md)

以下流程分开验证 SDK、源工程、安装、实玩、独立结果和离线交付。Windows x64 下使用 Python 3.11+ 及匹配的 .NET 10.0.405。命令从引擎仓库根执行。所有输出使用新的仓外目录，先按项目协作规程约定设备。实机录制串行，不与其他图形测试并发。

## 输入冻结和构建

先独立留存 expected.json、actions.json 及各自摘要。按 [SDK 接收步骤](../kit/README.md)取得 SDK、清单摘要及本批次受信的本地试验签发身份。变量 `$sdk`、`$sdkPin`、`$signer`、`$dotnet` 分别表示安装根、清单摘要、签发文件及 .NET 主程序。将 `$out` 设为新建的仓外根。可以只交一款游戏给接收方。

~~~powershell
foreach ($game in 'Starfall','Starport') {
    $source = "$out/sources/$game"
    python -I -B -S -X utf8 tests/play/flow/endtoend/sources.py --sdk $sdk --sdk-pin $sdkPin --project "games/$game" --out $source
    if ($LASTEXITCODE) { throw "source $game" }
    foreach ($profile in 'preview','pack') {
        $dest = "$out/builds/$game-$profile"
        python -I -B -S -X utf8 "$sdk/build/application.py" --sdk-pin $sdkPin --project "$source/project/$game" --profile $profile --dotnet $dotnet --signer $signer --out $dest
        if ($LASTEXITCODE) { throw "build $game $profile" }
    }
}
~~~

[sources.py](sources.py)只导出通过工程核验的输入与已知附带文件，保留两个 README 和星潮素材工具。逐路径比较原件、ZIP 和解压副本。source.json 记录整个工程文件表与构建输入摘要，两者范围不同。保留首次输出的 build.json、ZIP、清单与公钥摘要。运行[编译和归档检查](../build/README.md)、[源与交付内容检查](../content/README.md)。不同试验身份引起宿主公钥和业务模块内的宿主标识变化。相同公开标识应能复建同一宿主和业务字节。

## 从收到的档案实玩

分别按独立交接的 ZIP 摘要核对四包，再解压到不同空目录。下面的 `$fallDev`、`$portDev`、`$fallPack`、`$portPack` 均指实际含 EXE 的解压目录，`$cards` 指向判据目录。保留原始安装，资产试改仅用副本。源版本和 Agent 取证使用支持逐文件 USN 的本地卷。请给玩家窗口连续的前台时间，工作目录、用户数据和测试日志都保存在各自隔离范围内。实测驱动只向本次启动的游戏窗口发送消息，其他输入、窗口遮挡或焦点丢失会中断该场。

~~~powershell
python -I -B -S -X utf8 tests/play/flow/flights/run.py --app $fallDev --out "$out/fall" --oracle $cards
if ($LASTEXITCODE) { throw 'Starfall preview' }
python -I -B -S -X utf8 tests/play/flow/flights_port/run.py --app $portDev --out "$out/port" --oracle $cards
if ($LASTEXITCODE) { throw 'Starport preview' }
python -I -B -S -X utf8 tests/play/flow/player_fall/run.py --app $fallPack --out "$out/fall-player" --oracle $cards
if ($LASTEXITCODE) { throw 'Starfall player' }
python -I -B -S -X utf8 tests/play/flow/player_port/run.py --app $portPack --out "$out/port-player" --oracle $cards
if ($LASTEXITCODE) { throw 'Starport player' }
~~~

- [开发窗口](../driver/README.md)遇到已有悬浮窗时可仅在测试进程设置 `NOVA_CAPTURE_FLOATING=1`。保留客户区遮挡和每像素比较。按[星潮](../flights/README.md)和[星港](../flights_port/README.md)窗口表重读全部录制。
- [玩家窗口](../player/README.md)在首次前台激活受阻时可为此次驱动设置 `NOVA_TEST_PLAYER_FOCUS=restore`，只对被测子进程最小化和恢复。玩家 EXE 不接收参数。[星潮](../player_fall/README.md)须覆盖冷开和领取反馈。[星港](../player_port/README.md)的另外四个逻辑尺寸只在独立源副本改应用声明的 width 和 height，另建签发档。对比宿主、业务、场景和资源，逐套运行同一玩家测试。不能把这些副本混入四套主档。
- 星潮开发档用 `--verify <原报告摘要> --out <原输出目录>`。另外三档用 `--verify <原输出目录> --pin <原报告摘要>`。用[隔离验收](../isolation/README.md)沿实际路径复算安装和实载，用[安装反例](../../desktop/rejection/README.md)验证错误组合。复原副本必须重新启动并实玩。局部重试不会代替原档的完整用例。
- 核对[资源改动、授权及撤销](../reload/README.md)和[原命令到独立结果](../../session/results/README.md)。外部见证由独立验证方从原录制和账本或轨迹计算。重查使用同一操作号，不补发操作。留存完整原件与供接收者复算的[精简记录](../../session/application/ARCHIVE.md)。
- 最后按[四包封存步骤](../../../../tools/cli/verify/seal/README.md)建立索引，带上原始构建、四个完整报告、同次窗口捕获的独立摘要和实际安装位置。先执行 create，再从原始证据 verify，最后从另行搬迁的四份 ZIP 与收据执行 check。四套原包保持不变。异机运行、后制业务和全端发行继续独立排期。

## 解压后直接打开开发档

[零参数开发窗口](realtime.py)补验平时双击运行的路径。使用已核对的四份原 ZIP 和公开收据，分别放在 `$delivery/packages` 和 `$delivery/receipt`。从独立交接取得 `$receiptPin`。输出目录 `$work` 为仓外全新路径，不得放入交付目录。仍须独占 Windows 图形桌面，星潮需要 960×540 客户区，星港需要能以 1 或 2 的整倍数显示 1080×1800 画布。

~~~powershell
$test = 'tests/play/flow/endtoend/realtime.py'
$reportPin = python -I -B -S -X utf8 $test --delivery $delivery --receipt-pin $receiptPin --out $work
if ($LASTEXITCODE) { throw 'real-time preview' }
python -I -B -S -X utf8 $test --delivery $delivery --receipt-pin $receiptPin --out $work --verify $reportPin
if ($LASTEXITCODE) { throw 'real-time review' }
~~~

先检查四份原包与收据，只在工作目录解出两份开发档。游戏各自零参数启动，不接入开发会话。仅向本进程已确认获得焦点的窗口发送输入。记录首尾模块和端点、原窗口、每张图与每次 F5 前的源文件摘要。第二条命令从记录复算，不开窗口。

- 星潮验证 18 号飞船的速度从 40 改为 −1 被拒，改为 0 后，半秒展示完成时第三行比原来少走 20 像素。恢复继承后由机库出发，检查战斗画面。
- 星港验证中文地面按钮从 378 改为 541 被拒，420 生效后 x=1020 仍在边界外，x=1010 可以起飞。降落后恢复原资产，x=1010 再次无效。地面火箭仍上下浮动，故按机身、舷窗和尾焰单独判断，其他静态像素继续逐字节核对。
- 最后复核所有安装文件与交付 ZIP 相同。原安装、封存收据、玩家档身份保持独立。
