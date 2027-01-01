# 星潮开发档的领取、更新与回退

[PLROUND-02](../../../../specs/012-game/work.md) · [封存 A](../../../../specs/012-game/evidence/TASK-012-12.md) · [业务验收](../../../../specs/012-game/contracts/recovery.md) · [独立输入与八波判据](../../flow/oracle/README.md)

使用 Windows x64、D3D12 及与封存时相同的星潮开发档。先独立复核 A 的安装和有效业务帧，再取得同一基线后制、签发的 B。运行前预约 Windows-GPU，确保 960×540 客户区可见。输入只发往驱动此次启动的窗口，鼠标移动、遮挡或可见画面与设备回读不符会中止。输出须用仓外新目录。保留首次失败，修正后另开目录。

以下变量依次指已装开发版目录、包含三个签发文件的 B 目录、预编译的 Nova.Issuer.dll、匹配的 dotnet.exe、外部核对的 Base64 SPKI 公钥、SDK 清单的 SHA-256 和输出目录。驱动只调用签发工具的 verify 和 stage，无需私钥。

~~~powershell
$test = 'tests/play/desktop/fall_play/run.py'
python -I -B -S -X utf8 $test --app $app --candidate $candidate --issuer $issuer --dotnet $dotnet --trust $trust --sdk-pin $sdkPin --out $out
if ($LASTEXITCODE) { throw 'Starfall transition' }
~~~

报告末行的 pin 要独立保存。复核时传入保留证据的目录和该摘要。程序重读命令、应答、账目原件、版本日志、候选签名、客户区图像与 GPU 回读，不启动游戏。两条命令均可加 --oracle 指定事先冻结的 expected.json 与 actions.json 所在目录，默认从独立输入表重建并核对摘要。

~~~powershell
python -I -B -S -X utf8 $test --out $out --verify $pin
if ($LASTEXITCODE) { throw 'Starfall replay' }
python -I -B -S -X utf8 -m unittest discover -s tests/play/desktop/fall_play -p "test_*.py"
~~~

| 独立档 | 实际操作和判定 |
| --- | --- |
| lost | A 首帧后暂存 B，A 与重启后的 B 各走 5 颗，均失败、无领取 |
| owned | 暂存后在原 A 实点 6 颗领取。冷启 B 走 6 颗，再开 B 走 8 颗，原凭据和余额不变 |
| seven-a、eight-a | 单独在 A 各取得 7、8 颗并领取 |
| retry | 在无战果的 A 机库暂存。冷启 B 后 6 颗获胜仍须实点，核对可见拒绝、请求和零余额。再次冷启以 8 颗发新请求并领一次，重开 B 已领。只移开当前试验用户档的已确认模块，复核 A 以 6 颗仍显示已领，随后原样补回模块。保留隔离记录 |
| seven-b、eight-b | 在各自的空档冷启 B，核验 7 颗拒绝与 8 颗首次领取 |

版本证据含同进程暂存的前后展示、不同冷启的会话与入口摘要、就绪、尝试和确认记录、首个有效帧的健康回执，以及移走暂存来源后的重开。每次实玩都核对三份本地文件，分别是业务账本、请求凭据与游戏进度。宿主、内容及已装 A 的字节必须不变。首尾两次网络端点采样不证明整段物理断网。玩家档、异机、真断网、断电和其他故障另行验收。
