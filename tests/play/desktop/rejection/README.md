# 四套 Windows 安装的错误输入和恢复

[双档封存约定](../../../../specs/012-game/contracts/application.md) · [原生图形与读取档位](../../../../specs/012-game/contracts/install.md) · [宿主校验](../../../../hosts/windows/application/boot/README.md)

PLRACE 和 PLROUND-01 使用同一 SDK、同一试验签发者交付的星潮与星港。每个游戏各收一套未改动的开发档和玩家档。传入解压后含游戏 `.exe` 的目录。每个 `manifestPin` 单独取自对应的构建收据，值为该档 `business/manifest.json` 的 SHA-256。在已预约的 Windows x64 测试机运行，工作目录必须是能创建目录符号链接的新仓外目录。运行器不会从安装物中读取命令或启动第三方程序，只使用两款固定名称的游戏。

~~~powershell
$runner = 'tests/play/desktop/rejection/run.py'
python -I -B -S -X utf8 $runner --out $newOutput `
  --fall-preview $fallDev $fallDevPin --fall-pack $fallPlayer $fallPlayerPin `
  --port-preview $portDev $portDevPin --port-pack $portPlayer $portPlayerPin
python -I -B -S -X utf8 $runner --out $newOutput --verify $reportPin
~~~

第二条命令的 `$reportPin` 是第一次成功输出的 `pin`。复核只读取保存的输入、现场日志、复原副本和摘要，不启动程序。

| 测试范围 | 每作每档启动次数 | 故障输入和预期 |
| --- | ---: | --- |
| 两档通用 | 11 | 换对方声明，缺业务，只换模块，换另一游戏或另一档完整已签三件套，改签名，缺工厂，混入另一档的读取器、场景适配器或绘图库，最后把同字节资源目录换成向外的符号链接。分别检查确切失败原因 |
| 开发档追加 | 2 | 改类型目录、改创作收据，均须在创建业务实例前失败。允许直接编辑的源图和普通字段由创作用例另测 |
| 玩家档追加 | 4 | 改纹理包、改场景目录、加入开发绘图库、交给程序一份格式正确的开发控制请求。最后一项应在参数解析时拒绝 |

合计 56 次子进程启动。每次只动独立副本，使用空的用户目录与临时目录。预期在 `installation` 阶段出现 `InvalidDataException`，或在玩家档的 `arguments` 阶段出现 `ArgumentException`。必须正常返回退出码 2，标准输出只有一条与预期相符的失败记录，没有业务存档、控制会话输出或标准错误。异常退出、超时、只有错误码和晚于入口的报错均算失败。

`logs/<档位>/<用例>/` 保留具体变更、进程记录和两条原始输出流。校验每次复原后的全量文件，另核对四份原输入不变。失败时保存已取得的原件并停止，改正后另用新目录重跑。全部通过后保留 `report.json` 与 `restored/fall-preview`、`restored/fall-pack`、`restored/port-preview`、`restored/port-pack`。集成方从四份复原副本分别启动，实际操作游戏并复核画面和业务结果，完成恢复验证。本项只验证错误组合被拒绝和文件复原，不签收正常游戏或异机实测。

夹具自检使用不含可执行代码的临时文件，在项目根运行 `python -B -m unittest discover -s tests/play/desktop/rejection -p "test_*.py"`。自检结果与实机冷启分开登记。
