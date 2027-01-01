# PLROUND-03 玩家档拒绝开发会话

对应[开发会话契约](../../../../specs/012-game/contracts/session.md)。在一台 Windows 机器上，分别测 Starfall 与 Starport 的随包 A 和后制 B。脚本只启动自己的两种安装副本。交互仅使用公开的 `--session` 参数、标准输入输出和[玩家窗口夹具](../../flow/player/player_window.py)。

每款每版使用同一份 `session.json`、空输出目录及相同的 step、stop 输入。先测 pack，必须在 arguments 阶段明确返回 invalid_arguments、退出码 2、没有输出帧且隔离的本地数据目录保持不变。随后测 preview，需要显示、读回并保存一帧，确认允许控制、版本匹配且会话正常结束。崩溃、安装报错及开发档无法使用同一输入均判失败。

用被拒绝的同一玩家安装和同一本地目录，零参数正常重启。核对实际业务回执、窗口与本进程的模块和端点抽样，外部点击并检查《星潮》从机库进入战斗、《星港》从地面升空。B 另按[更新夹具](../../flow/driver/update.py)核对暂存和首次健康确认。玩家拒绝发生在业务选择前，B 在随后的正常启动才执行。

## 在仓库根运行

Python 3.11 以上。CPU 回归不打开游戏窗口。

```powershell
python -I -B -S -X utf8 -m unittest discover -s tests/play/desktop/control_boundary -v
python -I -B -S -O -X utf8 -m unittest discover -s tests/play/desktop/control_boundary
```

每款各执行一遍，`$Game` 取 `Starfall` 或 `Starport`。给出封存 A 的 ZIP 目录、receipt.json 与独立记录的 SHA-256，以及签发 B 的根目录和该款两个 update.json 的独立 SHA-256。B 的目录结构为 `<游戏名>-<档名>/update.json` 与同级 `candidate/`。只需核验工具和公开制品。输出目录选仓外尚不存在的新路径，父目录应已建好。

```powershell
$tool = "tests/play/desktop/control_boundary/run.py"
$inputs = @(
    "--game", $Game, "--archives", $Archives, "--receipt", $Receipt,
    "--receipt-pin", $ReceiptPin, "--issued", $Issued,
    "--pack-pin", $PackPin, "--preview-pin", $PreviewPin,
    "--dotnet", $DotnetExe, "--issuer", $IssuerDll
)
python -I -B -S -X utf8 $tool prepare @inputs --out $Preparation
```

`prepare` 核验 ZIP、宿主、应用、基线、原版与候选文件绑定，不占用桌面。实测会重新解压并核对。在登记独占 GPU 与前台后运行，期间不要操作桌面。保留失败目录，重试另选新目录。

```powershell
python -I -B -S -X utf8 $tool live @inputs --out $Run --exclusive-desktop
python -I -B -S -O -X utf8 $tool verify --out $Run --pin $ReportPin
```

`live` 在实测完成后重读证据，输出 report.json 及其 SHA-256。将控制台中的值单独保存为 `$ReportPin` 供 `verify` 使用。复验不启动游戏。端点抽样只覆盖本次游戏进程的观察时点。包内容与符号检查、性能对照、物理断网和异机验收需另行记录。
