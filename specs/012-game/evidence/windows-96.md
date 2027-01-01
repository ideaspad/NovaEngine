# Windows 双游戏第 96 轮实测

FR-012-12、TEST-012-12，涉及 PLROUND-02、PLROUND-03 和 PLPORT-01。日期、时刻均为 UTC。除另有说明，实测目录在 `E:/Nova96`，发行目录在 `E:/Nova96-build`。摘要均为 SHA-256。原件和各进程独立账户保存在验收机。仓库记录实现、判据、复跑入口和关键结果。

## 提早准备，不提前发奖

[上一轮](windows-95.md)星潮恢复包的 6 颗路线，首次看到已领取用了 1,238.30 ms，未通过 750 ms 要求。即使已在第八波后开始预刷，也可能来不及。游戏时钟 25 秒，每波有一颗，穿越时刻从第 2 秒起每 3 秒一次。最终为 6、7、8 颗时，分别至迟在第六波获得第 4、5、6 颗。

- 生产提交 `b905eea5929d0dfe524be8cd68b9011f0ca91408` 让 [飞行入口](../../../games/Starfall/Application/Game/StarfallGame.cs)只在实际游玩中调用[面板](../../../games/Starfall/Application/Badge/BadgePanel.cs)的分批预写。第七次穿越之前，每获得 4、5、6 颗中的一个计数，就为多两颗的结算准备一次。三个槽位使用独立临时文件。每局最多预写 15 份，增加了候选文件和刷盘次数，提前关闭时须回收它们。
- 真正的领取只在松开按钮时发起。仅等待最终计数的批次。写锁内重读历史、复算、比对，按原顺序发布并回读，过期、损坏或不匹配时重新写入。尚未确认时保持按下态，不能展示星光。离场、失败或关闭回收未用批次。A 的门槛 6、B 的门槛 8、存档格式和账户语义均未变。游戏逻辑秒不代表桌面墙钟能提供同样长的可用时间。
- 最初在模拟层增加剩余波数属性，复核发现与 PLCASE-02 冻结源码不符。撤回该处修改，直接使用原有时钟。以第 95 轮同版 SDK 用 [PLCASE-02](../../../tests/play/acceptance/starfall/README.md) 的 `run.py` 执行并用 `--check` 重算 `baseline01/observed.jsonl`。256 条中 37 胜、56 未达目标、163 死亡，中线与暂停均通过，共 8,106 个观测。冻结的 [Simulation](../../../games/Starfall/Scripts/Simulation.cs) 及其标准摘要未改。

## 领取与退出专项

[飞行预写回归](../../../tests/play/desktop/badge_early/README.md)随 `37ff58c` 提交。首个测试构建漏掉独立进程的依赖，保留 `E:/Nova96-early/trial01`。测试程序集补足依赖后，使用第 95 轮场景和库重新编译当前 A、B。CPU 独立复算 `E:/Nova96-early/trial02/summary.json`，摘要 `43d2fdb14bcc93a59911a8c56131e8e0102de41b3f0064d16cfed1bdd0a9b2ed`。共 41 组、4 个单测。该组使用测试副本，未签发 B。

- 37 条可胜路线的对应预写时机均不晚于游戏第 17 秒。19.99 秒仍能排队，20 和 20.01 秒不再排队。25 次点击有 15 次到账、10 次拒绝，最慢 21.798 ms。未点击、失利、提前关闭、返回机库共 16 组无正式变更，临时件清理完毕。
- B 玩家档在 8 颗批次的真实强刷前人为阻塞 3,803.830 ms。其间推进 379 帧，松开至第一次已领取绘制命令 19.211 ms。异档受阻时 6 颗仍能完成。此处为 CPU 绘制命令，实窗判据另验。
- [单批预写与冷写对照](../../../tests/play/desktop/badge_async/README.md)保留两次失败。`badge-async01` 的玩家 A 和 `badge-async02` 的玩家 B 均在不使用预写的 7 颗对照中超时。受控等待 150 ms，末次刷盘分别到 1,276.228 与 766.197 ms，首次终态绘制分别到 1,287.749 与 768.032 ms。最慢帧内更新仅 0.037、0.045 ms。不能据此承诺草稿失效时的同步落盘总能满足时限。
- 最终源码 `badge-async03/summary.json` 为 `b9509933a3fc4d4e46f9ebde528dfc130bd52dac33c8c3bd0d8cd6a6f4227df0`，9,465 项检查、2,544 帧。四档有效单批预写从松开到绘制为 10.88 至 21.75 ms，故意超时的四项仍被识别。[中断与恢复](../../../tests/play/desktop/badge_prepared/README.md) 50 例、32 次强停，`badge-prepared01/summary.json` 为 `6a81c2a35dd77b25e4d5d3a36873ce3b52db03384dc2d31a1e0ba6bf7c3f0c13`。

## 首次 A 之前的输入

- 2027 年 1 月 1 日，Windows x64、硬件 D3D12。星潮 960×540，星港 1080×1800 输出到 540×900。独占试验前台和 GPU，后台进程及系统缓存不人为清理。预登记 `prereg.txt` 为 `c98876792112bbf04e4c1ec5958f86ba66a092d26756e26ca0212c877f37a292`，[环境快照](../../../tests/play/targets/windows/environment/README.md) `env01/report.json` 为 `a2912b06c5ff4c8ae3327417eb57f92bf7308ea2fae3b9973d60eb94f602fba6`。
- 冻结源 `E:/Nova96-cpu/frozen.json` 为 `d0400ff941e2d749b0809a80bffca9d1c5985d613e19e5e67906bc5c29f6d142`。试验身份独立重建，交叉互换第 95、96 轮信任的 8 例全部拒绝，原信任 8 例通过。双制 SDK、4 档共 888 件及独立签发工具核对 75.506 秒。应用 SDK 为 `ac88936886b100e64b17ce924cbe128e48787cda78a5ca88ada7d93844ee4a0f`，`build01/matrix.json` 为 `182be3472bc4d9860f0bd4e90f6aca68fbda179f94ef1113941d6b50c9ab34eb`，`handoff.json` 为 `8847e6c9a85eb89d1b138f62ebccb4b4d0de262ade357857b08a17cf10982502`。
- [窗口离线核验](../../../tests/play/flow/window/README.md) 4 档各 2,990,061 点、2,000 次恢复和 7 类中断，`E:/Nova96-window/summary.json` 为 `79d2c3fbecef6acda2fa85fc4eebcbb94207abc99dd662a9c3105819ea46c105`。另复核 44 份渲染夹具和 178 份内容，`E:/Nova96-cpu/fixture96.json` 为 `5383bf81a0f4c1b7f499dfea4299f216feb4342b5a404ac95b06bdcbd4b0caee`。
- [首帧确认和健康记录](../../../tests/play/desktop/health_async/README.md)的 8 个进程与双重复算通过。原件一份、改动副本 12 份均按预期识别，`health01/summary.json` 为 `d1bb6ae3d350b7f68b5402f5d06bced8e11227d1532e84dbe79b543f5e45c3dd`，`health-negative01/results.json` 为 `0090b17ac21876c6e7c60a51510000c774a7d1e85a11815e4a6f06cc349e0c53`。

## 首轮实窗与交付

沿用 [Windows 双游戏交付](TASK-012-12.md)的操作卡，逐档执行 `E:/Nova96-build/field/play.py live E:/Nova96/first01 <档位>`。四档全通过后执行 `finish.py E:/Nova96/seal01 E:/Nova96/first01`。计时取 `wall.jsonl`，含建档、操作和验图。

| 档位 | 墙钟秒 | 构建摘要 | first01 下的 report.json |
| --- | ---: | --- | --- |
| Starport-pack | 34.261 | `80a61c0adb4348314fe9981bd7870b18ae76e6d4f9278c751feef0db2872d5e0` | `489a6ad2821008b3ca05cca6b56e2589dc01a4a49f4e0da8defa3cfbe426e41e` |
| Starfall-pack | 199.752 | `dad9c9bd7f552d2fc779311995799ddc11ba8faae85a381e0ea5a5006fce315c` | `a5afcae682e5baf1f46841e3178ee8cfc6ddfa1956b288f87a5d5603bfbd3205` |
| Starport-preview | 67.978 | `b6effe25dbed7a3536e2a279adeaf59e74818b97e04d3e031157f15430ca620d` | `6b12af2ae179d05ae3bde608c2e65dffc08a4f0639548fbb3e5434f4740ac019` |
| Starfall-preview | 64.483 | `8d6cafaadcfe3b2ba24df3d4bb5dc5fb979a6323461ed70aa47ea05a6fb7672f` | `cd5789d7d25707838b2c2ab6de5094e5168caa12d084b967985f7f07f054e511` |

19 时 37 分 31 秒 UTC 核完四件八图，封存步骤 7.435 秒。`seal01/receipt/receipt.json` 为 `496adbe1a9a720109fe631929b6a8ff8d970031261fcd14300e0d89844ba383e`，`seal01/result.json` 为 `75805a6411bd748e5ac01c01fadb80d07c2c87958c0d7fd1f3dc05e87c1dd6c7`。封存后独立制作四份 B 和两份故障候选 C，21.573 秒。各诊断组使用独立的本机试验身份。

- `public.json` 为 `20f54d37215a243343da848f455608098573588259fb6b33e4d7103a1947c3fe`，`matrix.json` 为 `fcdb2c04c8e4e70e017edadf981fc98fc28b9c4ccb075c63221b9be7178e000b`，`recovery.json` 为 `b8424b2e3e3a988a0d1a6f5b6fb79f6eb7646060a9a3dca67581bdc0637cb76a`。六份更新回执、模块和清单已分别重算，`E:/Nova96-cpu/bc96.json` 为 `43fda3ff5df3b2b1f1e252da9b0c573c7502b3c90ac6a0dfa024d864761fb134`。
- 五件交付索引 `delivery/final01/release.json` 为 `dda461db5214f2023385cc50f9b83326da8bc0fe209a099c005e8979111b2d1f`。交付阶段 30.883 秒。含转运和预检的阶段合计 144.956 秒。A 准备到五件完成墙钟 812.715 秒，含实窗与等待，和前项不能相加。双造、混批拒收、8 项故障恢复和现场包反例均通过。`E:/Nova96-cpu/status96.json` 为 `4414c18a1ae7642210654c8c5751e5144f4f4661e53b1767d8844055d669b83c`。

| 仓外文件 | 字节数 | SHA-256 |
| --- | ---: | --- |
| delivery/Nova-Windows-Paired-AB.zip | 68,131,260 | `17ae8b93ea393ebd2b0a33576dabbce7ddd673415329c4a7c7f7f023830e1231` |
| delivery/Nova-Windows-Field-96.zip | 68,140,788 | `9cd5bd4193abcbd5568f63cefdf5f68751e0a9f144d03e58d82933ca4ec799ff` |
| Business-B-four.zip | 394,747 | `1ff19011090834ccff33aae15db0606694557df94bbae6e320aeb5089aca6d0c` |

## 慢盘失败路线与两作坏包恢复

首轮星潮 A 的 6、7、8 颗及暂停后领取，松开至首张已领取画面分别为 **85.13、73.14、79.31、84.47 ms**。对齐采集起始 UTC 与单调钟后，已发布账本的创建时间约在松开前 14.54、11.57、8.57、8.60 秒。最后元数据变更在松开后约 1.0 至 1.6 ms。1 Hz 系统计数器记录该组 E 盘平均队列长度的样本中位数 0.015、最大值 3.115。不能假定与上一轮负载相同。

[坏包拒收](../../../tests/play/desktop/rejection/README.md) 56 例，54 例在安装阶段，2 例在参数阶段。四档各自恢复。`reject01/report.json` 为 `cfaa86031de048fc6b2b8f74c0cbda92d144dc46d3a3068feae2b271b233c609`。星潮玩家包恢复后 6 颗首领在 **86.28 ms** 看到已领取，复开通过。原采集 `repaired-a01-fall-pack/6/capture.json` 为 `630293d19208474607e1c5aff36112f7d7c3ce19d2069be1b74dfee7a37a9e04`。正式账本文件创建时间约在松开前 14.58 秒，元数据变更约在松开后 1.1 ms。实窗仍按 750 ms 硬判据，未插值。

| 恢复实玩 | report.json |
| --- | --- |
| repaired-a01-fall-pack | `4be2e7c93f700983563843fd3a4f81e4512725e4a324f582fe07cb7bc1c9bbb3` |
| repaired-a01-port-pack | `5572f59828b86ba477ced43a6ce1ddbe43b862f0c1d05afde5e3abba05d2d3ee` |
| repaired-a01-fall-preview | `5a40381b9b9421dd270360fd0b390274abd0039e42c785b0d684f5b870a00e4d` |
| repaired-a01-port-preview | `b7166fffced94eaaec144a3914a3ce91852b664cf3210076fb47278ccc41fead` |

- 独立交叉复验使用四份 A 实玩旧档副本。76 个内存反例、40 个错误候选、28 个错误确认均拒绝，同份目标副本再接受正确 B 共 40 次。两份星潮原档均无临时草稿，余额维持一枚。独立 CPU 汇总 `E:/Nova96-cross/review.json` 为 `3a3421f919754dfc8705ce5f29d266dad06d1b5f92f372e8dbafcf83bbc268ef`。
- [星港可见像素](../../../tests/play/desktop/scaled_player/README.md)玩家与零参数开发档各 3 帧、1,458,000 点，差异均为 0。各拒绝 9 个错误相位。玩家 `pixels01/pixels.json` 为 `3e6e1561e28baf2f1e4c7a05359695bdf93a5b53e512284a2021539b95b7f505`，开发 `preview-pixels01/pixels.json` 为 `ac4c6cdd7ce31f21f5cbacb15ecb7dfded6c2c472be8ba7b86df088ef4c66c61`。A、B 分别绑定同档证据。像素验证不能推断显示间隔。
- 四个渲染窗口 16 帧、6 对、2,359,296 点，`render01/gpu.json` 为 `359173f882c67125b447ab15e0ddc5df0519b6999e3537e910a06e9e5ea91a48`。两作各在同一进程关窗重开，代次均从 1 到 2，`reopen01/summary.json` 为 `b081d3561ce9b5d1775f20c65a3821913b4e244f56306daea90b5133374d638d`。
