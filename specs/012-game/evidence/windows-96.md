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

## 编译、包体和中断成本

在冻结的 E 盘副本上用 .NET 10.0.405 低优先级串行复编。2027 年 1 月 1 日 UTC 19 时 41 分 03 秒至 19 时 44 分 57 秒共执行 80 次，DLL 均复现对应 A、B 的字节摘要。CPU 为共享资源，没有清空系统缓存。表内各单元为 5 次构建墙钟的中位数，单位 ms，不作跨批次回退判断。

| 档位 | A 首编 | A 无改动 | 增量改 B | 干净 B |
| --- | ---: | ---: | ---: | ---: |
| 星潮开发 | 2770.34 | 1007.54 | 2545.47 | 2822.62 |
| 星潮玩家 | 2691.29 | 1005.30 | 2561.53 | 2810.08 |
| 星港开发 | 2724.16 | 1004.08 | 2710.12 | 2961.38 |
| 星港玩家 | 2725.56 | 998.62 | 2505.01 | 2702.26 |

最慢为星港开发档增量改 B 的 3,711.96 ms。五件 ZIP 共 67,795,667 字节，展开 152,995,777 字节、442 项。星潮 A/B 分别 33,878,526 和 95,465 字节，星港分别 33,580,208 和 56,041 字节，共用工具 185,427 字节，只计一次。183 个运行时文件相同。用 `python -I -B -S -X utf8 E:/Nova96-buildcost/summary.py` 复查 646 件。`summary.json` 为 `3e0a5b152989d3a9efa4ab1055cd0ae1137aefbaae17e96c672ac9d19552ea0c`，`sizes01/sizes.json` 为 `54d8cb9b69acf475e1b100a6706a7eaa077744f262eff8c8be8ad7ffd5d6e604`。

### 启动确认与账本

正式件同批的四套 CPU 夹具共 136 案、464 个测试进程。强制结束仅用于夹具子进程，不能证明物理断电恢复。复验前后核对过四个 A 压缩包、888 个文件、五处宿主源和 B 业务文件。命令留在 `E:/Nova96-confirm` 与 `E:/Nova96-cuts` 的 `*-commands.txt`，交叉审计 `E:/Nova96-cuts/audit.json` 为 `74d91ab9b891b48fd67930d9a6512aa7260e26a9c752d6220cbabf1db75b7d52`。

| 项目 | 结果 | 原件摘要 |
| --- | --- | --- |
| 确认预写 formal01 | 56 案、112 次冷读、8 次强停。与上一轮 56 组转移均相同 | `2c72d0e80626bb6ebf43b12535e244d29cb994f9174d91c7a02f1722cee4f466` |
| 选择器 store01 | 24 次强停、48 次冷读 | `b1d8646e335721c0cb0845d0725272e771f54a4c63da54037a37680204bc9c6d` |
| 提交故障 outcome01 | 32 案、64 次冷读 | `185a50ac855954f93436512e2c810e8d066b32ff0eba28459312e7c892d59d07` |
| 星潮 late-preview01 | 12 次强停、30 个反例 | `763c0caf3454eed7dad214129aed4dff076e763c08744f8b747cfae2460ca2fc` |
| 星潮 late-pack01 | 12 次强停、30 个反例 | `70ecc59c6898af0b489f58c2f673deb5346d1dbc002095494a86c46abd243e9b` |

两档[迟到确认](../../../tests/play/desktop/late_confirm/README.md)逐项检查 56 份未发布文件、130 组绘制命令和 24 个最终账本。每份最终余额均为一枚。第 96 轮分目录运行普通与优化模式，每种 1,038 项常规测试、58 项 USN 相关测试和 8 项安装测试，合计各 1,104 项通过。另存 `all96-regular/tests.json`、`all96-usn/tests.json` 和 `install96-*.err`。

## 实窗更新、失败恢复和迭代

[更新验收](../../../tests/play/desktop/updated_routes/README.md)先核对同批回执与档位，按冻结动作分别实玩并独立回放。实测目录对应的启动与返回码见 `update-batch01.jsonl`、`unclaimed-batch01.jsonl` 与 `repair-batch01.jsonl`。

| 目录 | 覆盖 | report.json |
| --- | --- | --- |
| update-fall_pack | 星潮玩家包 12 局、8 个账户、462 帧、260 个输入边沿 | `04da19ef4ca59bb88add3e3fbecb1fd88aea2daff8e0702e08ea736cda8e35f9` |
| update-port_pack | 星港玩家包 6 例 | `3b2f0029597a9ae87eeb65d32e6307b8852de2792bb0691fca3b2048ad6f6ffe` |
| update-fall_play | 星潮开发档 16 例 | `773de7a3c893128a0c2e6d2adc0f1750e76d836c326087c7b23078d2909c731e` |
| update-port_play | 星港开发档 5 窗、46 个动作、174 帧 | `d53fae178ae8a09d60ac186f7a6d757f7da3755b53970d4e53a3c18908fcceb0` |
| fault-Starfall | 星潮 28 窗、59 项记录 | `239311319e4f7f3585706cdf1a7e7a67881e1282b4b16a616dffb1e75cb7649b` |
| fault-Starport | 星港 28 窗、59 项记录 | `bcbc915b3a517049ccd898e4511a18e960748dd3245f705615e1d0f8befa3671` |
| unclaimed01 | 星潮未领取 3 窗、6 项记录 | `2e70d7623a5710eade625d550a4dbc5065d35e730d51bdeea0b40a73a2d3132a` |
| repair-Starfall | 星潮 D 恢复 7 窗、未领取 2 窗 | `8d51786e6b1a665d316f5668125f78768d78abab44fed2eb2e9921c61d5ee7e6` |
| repair-Starport | 星港 D 恢复 7 窗 | `a2893a4954d1e79a164dc15ece303adcca9dd97a360584deabfecb0b5444f895` |

- 星潮开发档共 2,635 帧、229 次采样和 5 次暂存。玩家包 A 的 6、7、8 颗分别在松开后 85.2、85.1、91.9 ms 观察到已领取。B 的 6、7 颗分别在 98.2、87.1 ms 被拒，8 颗在 80.2 ms 到账。同一账户 6 颗被拒后再获 8 颗，87.9 ms 显示已领取。A 已领转 B、B 重开及退回 A，历史均未增发。
- 星港玩家包复验 baseline、staged、cold、interrupted、reopen 和 reverse。开发档实测 5 窗。两款均保留暂存时仍执行 A、重启后才执行 B 的边界。
- 两作故障及星潮未领合计 59 窗。签发 D 前独立重读，`E:/Nova96-cpu/d-proof.json` 为 `1991e8623ab306639f940217cbbbabf946622fbc0b2192da761af04311e528ca`。两款 D 只用于开发档修复，各自沿用 B 规则，未替换交付包中的 B。`repaired.json` 为 `e1d2367b88ccb8fbd86b8a4368848057a1f2afaa729fd7ce6a7c3cdfa96df2e6`。含前置复验共 19.973 秒。含 D 后各阶段计时合计 164.930 秒，从 A 准备到 D 签发墙钟 1,705.395 秒。最终核验 `E:/Nova96-cpu/rechecked96.json` 为 `fdf22ce4baa5ab7f1a4f07528b3ea9edef4673852677687a9af26b74c73e803b`。
- 控制边界两款各测 2 帧开发档，玩家档各两次拒绝控制且可操作。星潮 `18b820d5c677cca3518ff0c2d68a257b99cd7f1114df9f5689af9425b982ccf3`，星港 `459b6d30a659e740bf2fcaa1dffce02da9223e54e0b9c1ecad0ad08188ca7df1`。跨作隔离 `isolation01` 共 8 窗、912 帧、117 次采样，`440fba09ccd5777e4994dbb24abd9968e806d69ab9a55715682b3c3fb138f452`。
- 解压配对包 `paired01`，以同批交付的验收工具分别运行 A、首启 B、重开 B。6 个进程均经回放。复核 `3bb9cbfde07ded6204bb0b627b33c2140807f5358abca967d2b754d8bc61b73b`，独立计数器 `b164fc4cc62141939c208535f431f5d6bdd9001584bba3ca4691fd6c96a37b7a`。

### 开发档改值到正确画面

[重载与撤销](../../../tests/play/flow/reload/README.md)各一次，单位 ms。直接写与 Agent 提交分列，Agent 使用 C 盘带 USN 的独立项目副本。F5 区间已包含在总耗时中，不能累加。计到对应画面的首次客户区采样，未计人工等待或屏幕出光。

| 游戏、方式 | 编辑总时 | 编辑 F5 至回复 | 撤销总时 | 撤销 F5 至回复 | 报告摘要 |
| --- | ---: | ---: | ---: | ---: | --- |
| 星潮直接写 | 177.37 | 39.81 | 176.56 | 38.43 | `28b292b1c846870811df0483c598fae018763b9034b3851e664cc3f65bc02bf7` |
| 星港直接写 | 75.68 | 53.53 | 76.10 | 45.08 | `7c7c9e3a1097670c628741e9735cf2ed5c289d9a4a4afe4a43348400dcc002f1` |
| 星潮 Agent | 1183.76 | 51.21 | 1071.40 | 45.86 | `70ff6af79b2b1384957f1329fdc75ec39377956a96ba38a7425eab9d2b76d08a` |
| 星港 Agent | 873.96 | 61.42 | 894.39 | 58.72 | `2b1256498ea918756cfb01eac477b9070b9f5c9826f67c69c49c77004c5fa1ef` |

## 工作线程延迟强刷时的真实窗口

[实窗诊断工具](../../../tests/play/desktop/badge_slow_window/README.md)随 `8ab72a8` 提交。A、B 均从同批输入重新构建，只向测试副本的 8 颗草稿第一份待定凭据加入等待和计时。保持真实强刷、锁内比对、发布和复读。按常规流程另建本地诊断身份。计量源与普通 v2 相同，诊断用户目录、报告与正式包分开。

- `E:/Nova96-slow/probe01/diagnostic.json` 为 `726e2c134a50db22427020627cffaf720e26ee9510968e23054e2ea492db86a5`。首次无窗小试缺少独立运行所需的库，`cpu01` 留样。补齐依赖后 `cpu02` 两作业均通过。命令与交接索引 `E:/Nova96-slow/index.json` 为 `318923bc0680320680565e0707f4f2cbce592307b256f6cff8b86cca764547ef`。
- 实窗调用原 [pair.py](../../../tests/play/desktop/performance/pair.py) 的 live 与 replay，另以 `summarize.py --observe-actions` 及 [check.py](../../../tests/play/desktop/badge_slow_window/check.py)复核进程、时钟、请求、原始像素、临时文件复用和五次发布顺序。实测 `slow01/pair.json` 为 `d7175b9be97943017a3b2173e356e63f1530e8cc9341cda81b554064951e774a`，`slow01-summary.json` 为 `8172e5cca5e79b2b72eb59f78ea773179733f246519c18ed333e60146c84e15a`。

单位 ms。第四列按人工等待的四等分计完整帧。起点间隔只计这些帧内相邻的帧起点。准备提前量以原驱动松开操作开始为准，发布和已领取自松开返回算起。最慢工作帧取与松开后 300 ms 相交的帧。

| 8 颗路线 | 人为等待 | 随后真实强刷 | 各段完整帧 | 起点 P99 | 起点最大 | 准备提前量 | 发布 | 最慢工作帧 | 可见已领取 |
| --- | ---: | ---: | --- | ---: | ---: | ---: | ---: | ---: | ---: |
| a8 | 3811.719 | 47.431 | 61、62、62、61 | 16.221 | 22.538 | 4689.794 | 13.709 | 6.562 | 71.5 |
| b8 | 3800.437 | 401.646 | 61、62、61、60 | 16.582 | 16.648 | 4353.058 | 2.510 | 6.459 | 85.2 |

等待中 A 共完成 246 帧、B 共完成 244 帧。两次领取均使用原草稿，都在 750 ms 内采到已领取。此处仅模拟单次强刷前工作线程长时间等待，没有制造整盘拥塞、设备故障或断电。

首次从 `8ab72a8` 按 Windows 换行策略导出 4,976 文件，4 个诊断工具被转换成 CRLF，原始构建和回放校验按预期拒绝，`clean00` 保留。提交 `ef455f4` 固定这四个输入的 LF。再次全量导出到 `clean01`，强制开启 `core.autocrlf=true` 时两份摘要均原样复算通过。诊断新增 4 个单测在普通及优化模式下均通过。

## 首帧与健康锁

按[首帧诊断](../../../tests/play/desktop/first_frame/README.md)对普通 v2 诊断件执行 pair 与 `--check`。下表单位 ms。第一列计时从首帧业务 Presented 回调返回到该帧 Render 返回后，后两列分别为前两帧起点间隔与 Surface 成功返回间隔。每格一次进程观测，不能当作启动总时长或显示间隔。第 94、95 轮交替启动的对照见[上一轮](windows-95.md)。

| 窗口 | Presented 至 End | 起点间隔 | Surface 间隔 |
| --- | ---: | ---: | ---: |
| 星潮 a8 | 9.140 | 25.158 | 12.245 |
| 星潮 b8 | 8.532 | 24.317 | 11.580 |
| 星港 baseline | 9.886 | 34.178 | 13.620 |
| 星港 staged | 10.237 | 35.820 | 13.975 |
| 星港 cold | 8.502 | 32.759 | 12.384 |

- 星潮 `diag-pair-Starfall-01` 为 `15907ceb5d68985c207859131521835fb76cf18653b2f91b1f91000d6005fcc2`。首帧复核 `d3e36aa0583512584734a16d728139301af98c523df9a36a76ff004f070ab328`。A、B 在松开后 73.1、85.4 ms 观察到已领取。相交 300 ms 内最慢工作帧为 6.687、9.104 ms。
- 星港 `diag-pair-Starport-01` 为 `0003ca0cefe1cc4eb2516b2f495382d5b1fafbbda3fd130984a6706908556c3d`。首帧复核 `73ed40fb192fcf26ad434e56725fa7b8ddc470226f7cf023f3db6c73d940e559`。首次 B 起飞和降落松开后相交 300 ms 内最慢工作帧为 4.053、4.288 ms。
- 另用 `hold.py --expect progress` 独占 A 的 health.lock，星潮 `hold-fall96-01` 覆盖 521.060 ms，释放前又有 33 次成功返回，`77908ff59789557945a7b75eaa0cb177264ee97070e031e795288b56c0a68d98`。星港 `hold-port96-01` 覆盖 531.007 ms，34 次，`a396d575bcc50516f826e376372e35224a3939182225b4da8508f22dfc9567e2`。均核对真实回执和输入反馈。覆盖时间指锁与首帧后区间的重合时长。

## 玩家包同路线开销

[正式配对](../../../tests/play/desktop/player_cost/README.md)的 live、replay 和 compare 均通过。星潮 `paired-cost-Starfall-01` 为 `37bb5e6ca1ccc2c58e6e8f875e3b3d06cb7ceeb0adbb095ecfc272cb36fdf846`。星港 `paired-cost-Starport-01` 为 `1ad81863c0e1d33e6401e148bf3dde433b04dc0267a17585f4448c36d372fba2`。每条各一次，时间单位 ms。四条路线在采样区间内累计 GC 暂停均为 0。丢弃指调用侧标记，显示间隔仅用有真实系统时间戳的相邻显示。短路线不并入正式预算三轮。

| 路线 | 动作 | 调用 P99 | 显示间隔数 | 显示 P50 | 显示 P95 | 显示 P99 | 显示最大 | 丢弃 | 托管分配字节 |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 星潮 a8 | 63 | 18.230 | 1653 | 16.680 | 16.789 | 16.801 | 33.459 | 132 | 2706288 |
| 星潮 b8 | 63 | 18.077 | 1659 | 16.680 | 16.779 | 16.789 | 33.465 | 126 | 2712824 |
| 星港 baseline | 21 | 18.7745 | 137 | 16.680 | 16.777 | 16.791 | 16.792 | 10 | 635424 |
| 星港 cold | 21 | 17.735 | 137 | 16.680 | 16.775 | 16.784 | 16.798 | 10 | 626552 |

## 预检与独立输出观测

[长稳驱动](../../../tests/play/desktop/soak/README.md)以 smoke 模式完成四次预检，星港另做四次附加 `--output` 的预检。每次取 15 秒固定窗的前台段，到点另完成末局。下表的局数和恢复数取整轮，时间单位 ms。pack 为玩家档，play 为零参数开发档。显示来自 [PresentMon](../../../tests/play/desktop/display_timing/README.md) 的单进程可见交换链，输出来自 [DXGI 区域观测](../../../tests/play/desktop/output_timing/README.md)。缺口包含前台段边缘和不可连续计量的时段。横线表示该次未启用第二种观测。

| 目录 | 局数 | 恢复 | 显示间隔数 | 显示 P99 | 显示最大 | 显示缺口 | 输出间隔数 | 输出缺口 | report.json 摘要 |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | --- |
| smoke-port_pack-B | 3 | 1 | 797 | 33.363 | 33.471 | 38.894 | — | — | `01ad1f8b9faed81649d464fe14d7d75f8db6a480f4e0fa574d3c40a64f6b1f56` |
| smoke-port_play-A | 3 | 1 | 797 | 33.340 | 33.466 | 50.650 | — | — | `6ff622eddd93163b1470ab627874873929e3c2449356e5352740e0c142f33fcb` |
| smoke-fall_pack-B | 1 | 1 | 854 | 16.797 | 33.462 | 16.471 | — | — | `0fefa1643f012c44ffa5f0877f6387536627e4e4a46d1ed340bf6040c467af33` |
| smoke-fall_play-A | 1 | 1 | 852 | 16.803 | 33.468 | 17.093 | — | — | `3ac902ae2ce8fc9cee554c9e55d8745c620813ac8cdc460cf57db28ed7e0a802` |
| output-port_pack-A | 3 | 1 | 812 | 16.810 | 33.463 | 19.255 | 1 | 13530.108 | `9208db290d458fb87355e889b41e2143cbb123a086b0d06d07f1d190bdde173b` |
| output-port_pack-B | 3 | 1 | 807 | 17.066 | 33.460 | 20.701 | 0 | 13548.477 | `fae5f4faee76922a845cd9264afdae06f35c8d416cc51e158928eed59c23da47` |
| output-port_play-B | 3 | 1 | 802 | 33.358 | 33.479 | 22.403 | 0 | 13550.141 | `e7cfef7fbcc9b7b1b177941af02f9bdef495a52159e5d896c75a936f12813691` |
| output-port_play-A | 3 | 1 | 800 | 33.354 | 33.405 | 55.823 | 0 | 13550.168 | `d02ff39b25b30102fc1765667cadbf58f9dac953138f3470c72932508b5b5f02` |

星港两档分别核对本档缩放链和三帧像素证明。四次附加观测的 DXGI 区域样本依次为 275、278、311、287 个。按完整客户区和连续性条件排除 273、277、310、286 对，只余一对可用，无法据此描述输出间隔分布。保留该缺口。两种系统观测都不能证明显示器实际扫描时间。
