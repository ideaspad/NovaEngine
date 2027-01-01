# PLROUND-02 Windows 单作验收包

[双游戏更新契约](../../../../specs/012-game/contracts/recovery.md)要求先封存 A。分发工具只读取本批新封存的原包、后制 B 的公开矩阵和同一轮编译的 issuer 公开文件。无需提供签发私件，也不会重新签发。默认交接顺序与[玩家操作卡](../../../../tools/cli/verify/round/delivery/GUIDE.md)一致。

## 制作两份可复核的交接物

在仓根使用 Windows x64、Python 3.11+ 和含 Microsoft.NETCore.App 10.0.16 的 x64 dotnet。以下变量由集成者按本批实际路径和独立交接的摘要填写。

| 变量 | 来源 |
| --- | --- |
| `$sealed`、`$receiptPin` | 已复核封存目录及 `receipt/receipt.json` 的 SHA-256 |
| `$matrix`、`$matrixPin` | 同轮 B 的 `matrix.json` 路径及 SHA-256，矩阵中两款 pack 的 A 摘要必须对应上述封存 |
| `$issuer`、`$issuerPin` | 有且仅有四件公开编译产物的目录及其规范文件表摘要 |
| `$out`、`$dotnet` | 仓外新建的空父目录、可信 x64 dotnet.exe 路径 |

公开编译产物为 Nova.Issuer.dll、同名 deps.json 与 runtimeconfig.json、System.Security.Cryptography.ProtectedData.dll。构建者在已核对的原始输出上计算以下摘要，独立交给制作者。不要根据待分发目录自行决定信任。

~~~powershell
python -I -B -S -X utf8 -c "import sys; from pathlib import Path; sys.path.insert(0,'tools/cli/verify/seal'); from seal_archive import canonical,inventory,sha; print(sha(canonical(inventory(Path(sys.argv[1]).resolve()))))" $issuer
~~~

[制作工具](../../../../tools/cli/verify/round/delivery/prepare.py)逐份核对签名、安装清单和完整内容后输出五个 ZIP。原始 A 压缩包逐字节保留，工具和 B 包均按固定文件名顺序与时间戳写入。

~~~powershell
$inputs = @('--sealed', $sealed, '--receipt-pin', $receiptPin, '--matrix', $matrix, '--matrix-pin', $matrixPin,
            '--issuer', $issuer, '--issuer-pin', $issuerPin)
foreach ($run in 'one','two') {
    $pins = python -I -B -S -X utf8 tools/cli/verify/round/delivery/prepare.py @inputs --out "$out/$run"
    if ($LASTEXITCODE) { throw '打包未通过，保留现场' }
    $pins | Set-Content -Encoding ascii -LiteralPath "$out/$run.json"
}
(Get-FileHash -Algorithm SHA256 -LiteralPath "$out/one.json").Hash.ToLowerInvariant()
~~~

将 `one.json` 的摘要独立交给复核人。玩家只需所选 A 和独立工具 ZIP、两份 ZIP 摘要与收据摘要。该机 A 已展示后，再交所选 B ZIP、ZIP 摘要与对应 `manifestPins`。不要向玩家打包整个输出树或矩阵。

## 不开窗复核

[复核入口](recheck.py)只依赖 Python 标准库，可单独复制到仓外。传入独立取得的 `$pinsPin`。首次核对两次制作的内容及工具和 B 的成员表，接着在新工作目录调用实际分发的工具和 issuer。每款游戏分别核对正确安装和候选，错误收据、重复安装、未暂存便要求 B、跨项目交换、错误 B 摘要和无首帧暂存均应被拒绝。最后逐字节复核安装未变且没有用户数据写入。

~~~powershell
python -I -B -S -X utf8 -m unittest discover -s tests/play/desktop/delivery -v
python -I -B -S -X utf8 tests/play/desktop/delivery/recheck.py --release "$out/one" --second "$out/two" --pins "$out/one.json" --pins-pin $pinsPin --out "$out/check" --dotnet $dotnet
~~~

预期五份压缩包完全相同，18 项检查有 6 次成功、12 次预期拒绝。详细记录在 `check/checks.json`。这一轮不启动玩家窗口，不评判玩法或物理断网。另由实际操作人按操作卡执行 A 实玩、运行中暂存 B 和两次冷启，保留各自的现场记录。
