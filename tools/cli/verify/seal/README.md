# 已安装的随包 A 是否可以留作复验基线

[双游戏入口](../../../../specs/012-game/contracts/application.md) · [验收次序](../../../../specs/012-game/contracts/recovery.md) · [操作卡](../../../../tests/play/flow/oracle/README.md)

PLROUND-01 的本地工具对同一 SDK 导出的两个项目分别核对开发和玩家两档。所有输入只读。它在 Windows x64 上调用系统验签接口，不启动客户端，不加载项目代码，不生成签发材料。原安装、构建器和玩家包无需改动。

将两款项目各自的两份 ZIP 解压到四个独立目录，移走源工程和 SDK 后冷启。每档按预先取得的操作卡采集本机实玩。保留有效动作前后两张真实窗口画面、进程模块、首个有效帧的健康回执和独立验证报告。原包、提取目录与捕获目录都要保留。对含临时改值、不同构建或冷启失败的安装，请另存诊断证据，修复后从干净目录重跑。

## 交接输入

在仓外编写一份只交给复核人的 JSON。下例展示一条记录的结构，实际须列齐两个项目各两档。私有索引可以用绝对路径，或相对于索引目录的路径。所有摘要均为小写 SHA-256。

~~~json
{
  "sdkPin": "<收到的 application-sdk.json 摘要>",
  "trustPin": "<签发方公开 SPKI 的 DER 字节摘要>",
  "oracle": "预期/expected.json",
  "oraclePin": "<预先留存的判据摘要>",
  "actions": "预期/actions.json",
  "actionsPin": "<预先留存的操作卡摘要>",
  "entries": [
    {
      "build": "交付/build.json",
      "buildPin": "<构建方记下的 build.json 摘要>",
      "install": "独立安装/游戏名",
      "report": "验证/report.json",
      "capture": "验证/场次/capture.json",
      "valid": "<已观察到业务结果的画面名称>"
    }
  ]
}
~~~

`build.json` 同级保留原 ZIP。安装目录直接包含 EXE。验收汇总须确认通过，引用同版操作卡、判据和所选捕获原件的摘要。还可以在每个输入条目中加入外部留存的 `reportPin` 和 `capturePin`。两个驱动都将健康回执副本和客户区 P6 放在捕获目录下。可选 `first` 与 `valid` 指定首次画面和实玩后画面，在采集原件中按名称或文件名唯一定位。缺省取首张以及窗口操作后内容不同的末张。请优先指明能够复核业务结果的画面。

| 实玩档位 | 相对于所在报告目录的 capture | 建议 valid |
| --- | --- | --- |
| 星潮开发档 | `six/capture.json` | `burst-125` |
| 星潮玩家档 | `6/capture.json` | `owned` |
| 星港开发档 | `1080x1800-late-switch/capture.json` | `rise-5` |
| 星港玩家档 | `route/capture.json` | `air-1` |

开发档以独立客户区采样逐像素对照同帧 RGBA。玩家档按已安装程序零参数启动，核对外部取到的画面和进程模块。业务程序集从已验字节创建，按首帧健康回执关联同一进程、清单与模块，不以系统原生 DLL 列表猜测。玩家档不需要为此提供观测入口。

将索引摘要与预期、操作卡、SDK、构建和公开信任根摘要分别留存。它们来自已核对的交接，不能靠待验 ZIP 自行授信。工具会按清单签名、成员摘要、解压目录以及健康回执中的实际入口复验。

## 创建与复核

以下命令在仓库根执行。用 Python 3.11 或更高版本，`$out` 必须是仓外新目录。首条命令成功时输出 `pin`，请把它作为 `$receiptPin` 单独交接。

~~~powershell
$tool = 'tools/cli/verify/seal/seal.py'
python -I -B -S -X utf8 $tool create --index $index --pin $inputPin --out $out
python -I -B -S -X utf8 $tool verify --index $index --pin $inputPin --receipt $out --receipt-pin $receiptPin
python -I -B -S -X utf8 $tool check --archives $copies --receipt $out --receipt-pin $receiptPin
~~~

`verify` 重新读取全部原件。接收方可以只拿公开收据目录和移到同一目录 `$copies` 下的四个原 ZIP，执行 `check` 复核包、签章与留存画面。该命令不重新访问本机的安装和进程录制。任一步失败都保留旧收据，须从原始输入定位分歧。不可改写失败记录再报通过。

收据绑定本机一次安装和操作的证据，使用本地 UTC 和独立保存的摘要记录先后。判据、操作卡和构建收据使用原件的文件写入时间，完整复核需保留原始时间。实际启动与确认读取进程记录，封存时间在核对四份材料之后取值。它不提供受信时间戳，也不代签玩法、后制更新、异机复验或发行批准。原始操作与业务结果仍由独立验收者复核。

[离线工具测试](../../../../tests/play/desktop/seal/test_seal.py)仅在本地创建不可执行的合成输入。测试使用 PowerShell 7 生成进程内临时密钥，真实签发与游戏安装不受影响。生产工具本身只用 Python 标准库和 Windows 系统验签接口。

~~~powershell
python -I -B -S -X utf8 -m unittest discover -s tests/play/desktop/seal -p 'test_*.py'
~~~
