# Windows 双游戏第 93 轮本机实测

[任务与首次封存](TASK-012-12.md) · [子项](../work.md) · [更新与恢复](../contracts/recovery.md) · [分端条件](../contracts/targets.md) · [计时口径](../data-model.md#cost)

对应 FR-012-12、TEST-012-12 的 PLROUND-02、PLROUND-03 和 PLPORT-01。本轮重新构建四份 A，实玩和封存后再制作四份 B。两款玩家档共用同一份交接包。测试用 C、D 和逐帧诊断宿主均单独保管。

## 同批输入与现场

以下时间按 UTC 记录。原始结果在验收机 `E:/Nova93` 下，构建与候选在 `E:/Nova93-build` 下。表内摘要均为 SHA-256。转运复验时须另外提供相应原件，仓库只提供脚本与记录。

- 2027-01-01，Windows 10 专业版 x64 19045，i9-13900K，GeForce RTX 3060 Ti，驱动 32.0.16.1062，接交流电。现场另有虚拟显示适配器，逐进程核对实际 D3D12 设备。主屏 2560×1440，系统缩放 125%，标称刷新 59 Hz。未修改系统显示、缓存或网络配置。
- PowerShell 7.7.1，Python 3.15.3，.NET SDK 10.0.405，运行时 10.0.16。使用同一套冻结操作卡。实窗独占前台和 GPU，每轮使用单独的新目录。测试目标为本机，未在另一台设备上打开安装，也未物理断网。
- 从 `9b48268` 起步。星潮修复见 `95d341a`，星港直显见 `78eff9e`，计时与复核见 `45fecb4`。制品以实物清单为准。沿用第 92 轮预登记，93 轮在封存前记录了新的 A、SDK、现场摘要与 750 ms 领取观察条件。

| 交接件 | SHA-256 |
| --- | --- |
| `prereg.txt` | `a7b2a20f636c64a2a9ea38fd94735220ff0e582b3960d47d4acfa6a4ed19e50e` |
| `env01/report.json` | `40a4b59516ee44df1d10eeb9171fa91f49d83e8c5977bc4ab4b6190960494860` |
| `Nova93-build/handoff.json` | `518cd64f52f23964269f5934d703457e5c3f71abba60f05f96b98fe29b8975c4` |
| `seal01/receipt/receipt.json` | `2eac8caeab61880d931a51120d9c3c98ba0173afa8241955ecc7f147d203cd52` |
| `Nova93-build/public.json` | `fc1c298f6f9ed019a8431db3a5f13587472027d142cac1100dc62aeb06884461` |
| `Nova93-build/delivery/Nova-Windows-Paired-AB.zip` | `43319cd5264b4cc53ef32435d6771930f9b2a4778448631c1a41832c2fc2b92f` |

[双游戏交付包](../../../tests/play/desktop/paired_delivery/README.md)为 68,128,037 字节。解压后按独立交接摘要核对两作 A、更新候选及工具，实跑 6 个独立进程。现场复核与进程计量摘要分别为 `446446abfea28257fbe58163a11eafc4eb4cbb61092448f4d08ea0caaea0f482`、`288c340cb8c83bf053e4c98425f410870eb192ca19f699582daa650054a4756b`。

## 星潮慢盘与首次入战

第 92 轮 `first01` 玩家档 8 颗胜利后，松开约 1,223 ms 的末次连续采图仍处于按下状态，账本随后读到 1。`first02` 暂停重开路线在约 1,032 ms 才观察到已领取。两次都超出本轮要求。另在 `E:/Nova92-prep/index.json` 的 29 次真实写入中，单次同步刷新耗时曾达 1,702 ms。该试验说明慢盘能产生长尾，不能推定上述每个长帧都有同一原因。

第 93 轮在最后一次穿越完成、结算条件稳定后，后台提前将五份私有临时文件写入持久存储。准备阶段不发布。实际松开领取时重新取得写者锁，核对账户、宝石数、当前记录与草稿字节，再按既有次序发布和复读。若草稿不适用，仍走完整的原流程。重开和退出负责收尾。不能据此保证任意磁盘故障下都能在 750 ms 内完成。

- [准备和中断](../../../tests/play/desktop/badge_prepared/README.md)的 50 项通过，含 32 次受控中止。`E:/Nova93-draft/cpu01/summary.json` 为 `35a50d30aa5c2d2ea7d025f5ab737dc7bd03daeea50dedbe95b37045377d7383`。
- [刷新与帧推进](../../../tests/play/desktop/badge_async/README.md)的四种组合共 9,725 项检查、2,632 个面板帧。12 次有效复用中，松开后新增刷盘次数均为 0，得到结算绘制命令用时 10.64–21.50 ms。`E:/Nova93-async/trial03/summary.json` 为 `05661d1c4795a326c61516ec46d6ad334dab1cd6d713b1025eeebb7c014d28f1`。未预刷对照曾出现 1,140.21 和 895.31 ms，保留在 trial01 和 trial02。此组只测 CPU。
- `first01/Starfall-pack` 在 6、7、8 颗与暂停重开的实窗路线，松开至首次采到已领取分别为 83.76、84.52、80.43、83.87 ms。按[玩家档更新](../../../tests/play/desktop/fall_pack/README.md)再跑 12 局、462 张画面、260 个输入边。A 从 6 颗起发奖，B 对 6、7 颗拒绝，对 8 颗发奖。已领、重开、退回 A 均按原账户记录判定。上述时间是可见反馈的观测上界。
- [首次入战诊断](../../../tests/play/desktop/first_phases/README.md)使用 S1 独立诊断件，`E:/Nova92/s1diag01` 交替跑 10 对。首次起飞帧中位数从 4.4247 变为 3.0503 ms，最大值为 4.7676 和 4.6915 ms，首次呈现中位数为 321.03 和 323.12 ms。历史 355.2958 ms 入战长帧未在此组复现，起因仍未确认。本轮正式制品启动测量另列。

## 封存、更新与隔离

[更新夹具](../../../tests/play/desktop/updated_routes/README.md)以 `public.json` 和独立摘要运行。每条路线用新目录，现场结束后回读原件。表中 A 首轮摘要对应 `first01`，更新摘要对应 `update-路线/report.json`。四份 A 于 17:23:03 封存。

| 路线 | A 首轮 | 更新后的窗口数 | 更新报告 |
| --- | --- | ---: | --- |
| 星潮玩家 fall_pack | `3dc21adad6bb1f22842951dfcf3fb75c7e13ad62cf42e88e921b1c7f028167d8` | 12 | `624cc400f9071e2affeee9f7c4dd5428b79766d074bd4ac07984ef14e29817f2` |
| 星潮开发 fall_play | `70e6b8db5fea2ac66ff66616a82d4d86defee76106209d0e8646061e5583e715` | 16 | `4486391dcb9b596b736ad30c497d3a6b43f23ad909fece369b73368369bb8c8e` |
| 星港玩家 port_pack | `ea90afe64c185567e2aaac73456fc4c26b9f8d29a1c1cac4ece20b932692dbf1` | 6 | `a38c2df74ac06265974354de82689a503545d463643976a3429e7c54ebf544e0` |
| 星港开发 port_play | `64d7dfa25daa718d9ddce815e6c5c2a9f176c5cbe0b5b97433803ff6ddc5f69b` | 5 | `f95b7ca92b62b1d0a7209e23303d1c196d302567132f4efd6d5476d3a440d433` |

- 星潮开发档核对 2,635 帧、229 次采样。星港玩家档核对 107 张图，开发档核对 174 帧、81 次采样、46 个动作。星港 A 首降后允许直接再飞，B 首降后拒绝直接再飞，换语后须再次起飞。
- [共用用户目录](../../../tests/play/desktop/isolation/README.md)分别只更新一作。首轮 `isolation01` 在第 3 帧检测到桌面输入改变，中止保留。另起 `isolation02` 核对 8 个窗口、912 帧、10 个存档检查点。另一作保持 A，原账本保留。报告 `9d9769af7603d794bb39b38706a2e106dde37ca95c377b06144aedb343f0f44f`。
- [控制入口](../../../tests/play/desktop/control_boundary/README.md)对两作 A、B 逐一使用同一会话输入。四次玩家档拒绝，四次开发档接受，四次玩家档零参启动并成功操作。两份报告分别为 `25446dd94cb3f3d27e6c39ff0899c753a9eaf984f32a08d4b1bc00350ffd0622`、`051d92dc08ba20cf6084a1b8a32725b67f933d2fd49e4c2521de9fe3ae653e69`。进程端点采样只覆盖观察时点。
- [坏包拒绝](../../../tests/play/desktop/rejection/README.md)的 56 项均通过，修复后四档均能实玩。`reject01` 摘要 `2b103125d8eb9fb197a26c2de77affb8e78c0649f10702f98464f14e3962517f`。另用[静态隔离](../../../tests/play/flow/isolation/README.md)和[交叉复核](../../../tests/play/desktop/cross/README.md)核对 888 件安装文件和四份 B。40 次拒绝后 40 次正确暂存，12 次异档确认、12 次错误映像确认和 4 次迟到确认都被拒绝。额外 76 项内存负例均检出。`E:/Nova93-cross/review.json` 为 `3097a2eb99fd63d5d8ff12d1c26f383ce573986e54880751ee0cf3b454e991b9`。

## 故障、恢复与重建

[故障实窗](../../../tests/play/desktop/recovery/README.md)按每款开发档 28 个窗口执行。独立回读后，星潮追加 3 个未领奖窗口。再由原测试签发身份从 B 的源代码增加独立试验版本标识，分别重编并核对模块。D 的行为仍按 B 验收。沿用出错的用户档实跑[修复验收](../../../tests/play/desktop/repaired/README.md)。成功确认、保留旧档和首次实领分别核对。

| 原件 | 窗口数 | SHA-256 |
| --- | ---: | --- |
| `fault-Starfall` | 28 | `f535ecf9569ab854b5f4c40222349c333b638936ff3a338b6d56df97e44ab632` |
| `fault-Starport` | 28 | `5d2bfa42440165e3f0b02a882ae6027e8990efb3e2dbd1faad1699d9d4fecaea` |
| `unclaimed01` | 3 | `21d0e3b87074bba42ae491dcb93157b6e8fe4558faa1607426a8623cf17d3da1` |
| `repair-Starfall` | 9 | `cbc905fc93b1fef9a27da4a8a0c7fbad8ce4b1e8f26eb41d2f6bf99638ad0238` |
| `repair-Starport` | 7 | `d114fbfe138a08f13a4e717372e391a6b62f0cdc1393705c247d0151fde2b62c` |

另跑四档[强停](../../../tests/play/desktop/store_cut/README.md) 24 组、[提交故障](../../../tests/play/desktop/commit_outcome/README.md) 32 组，以及星潮两档[延迟确认](../../../tests/play/desktop/late_confirm/README.md)各 12 组。用独立进程核查冷读和去重，受控中止只作用于测试子进程。独立汇总 `E:/Nova93-cuts/audit.json` 为 `ed0cf62aeb7832f5e21ad1db1fadef4c604b9a2295ba65b3a4a818cc59d7f1c0`。正式宿主在首帧确认，延迟到领取后的切点只在夹具中构造。

[窗口与设备主动重建](../../../tests/play/targets/windows/reopen/README.md)使用单独测试宿主，装入相同的玩家业务与窗口实现。首轮 `reopen01` 因遮挡终止。改为每代首次采图前选择无遮挡位置后，`reopen02` 两款均在同进程、同一游戏对象上完成设备代次 1 到 2 的切换。旧按下已取消，迟到松开无效，新点击只产生一对边，逐帧复核屏幕和读回。实窗报告 `fbc1f98f6247c1f18711335d3136f31cd731db66f3b48e866a07d34c4e71b766`。本项未触发真实设备移除，未验证启动器遇到设备丢失时自动恢复。

## 开发修改、构建与星港直显

每项[改值与撤销](../../../tests/play/flow/reload/README.md)各一次。计时从修改调用返回到采到首张经判据确认的正确画面，单位 ms。括号中为发出 F5 至同一采图的时间。受限修改另含命令回执复核、过期拒绝与旧帧检查。下列是样本，不能作为分位数。星潮按逻辑半秒位移复核，星港核对地面按钮与命中边界。

| 游戏 | 直接改值 | 直接撤销 | 受限修改 | 受限撤销 |
| --- | ---: | ---: | ---: | ---: |
| 星潮 | 208.50 (208.38) | 207.50 (207.35) | 634.73 (176.02) | 718.74 (207.93) |
| 星港 | 92.58 (92.46) | 77.02 (76.91) | 554.63 (93.43) | 548.27 (76.76) |

业务模块使用同批源码、语言库及引用，四档各 4 个工况、每个工况 5 次。80 次 DLL 与正式件一致。下表为 `dotnet build` 含还原的墙钟中位数，单位 ms。CPU 未独占，未清缓存，第四轮与只读验包重叠约 1.5 秒。宿主、签发和打包的端到端耗时未在第 93 轮统一计量。`E:/Nova93-buildcost/summary.json` 为 `a33c3025185a62767efdf98943cc5c1c7cd9c03b5ff095b40cbfd4e81f438e8a`。

| 游戏与档位 | 首编 A | 无改动 A | A 改 B | 干净 B |
| --- | ---: | ---: | ---: | ---: |
| 星潮玩家 | 1711.83 | 550.65 | 1444.17 | 1675.98 |
| 星潮开发 | 1683.65 | 566.07 | 1502.32 | 1605.13 |
| 星港玩家 | 1526.70 | 552.41 | 1468.84 | 1526.65 |
| 星港开发 | 1573.38 | 552.40 | 1531.71 | 1660.06 |

星港零参开发窗口与玩家窗口均在可见交换链上直接呈现缩放结果。1080×1800 画布映射至 540×900 客户区，受控会话的采样方式保留。[逐像素比对](../../../tests/play/desktop/scaled_player/README.md)按档各核对三帧，分别为 1,458,000 像素零差异，各拒绝 9 项错相位。玩家 `pixels01` 与开发 `preview-pixels01` 摘要分别为 `ad6037ab54f2961aa04e0f0c838ce674b750834e7ef9809352c5afb49cd84eb0`、`84f154219aff030ee803ef2038957835aefac5c00b29ae8cf287112268e432c5`。此结果仅支撑后续按档判定图像来源，间隔由 [PresentMon 可见链复核](../../../tests/play/desktop/display_timing/README.md)另算。

## 首帧后停顿的复现

[独立冷启](../../../tests/play/desktop/boot_times/README.md)以启动到第一次输入产生正确可见反馈计时。每格 20 次，B 先独立启动确认一次，未清理系统缓存。采图就绪要等当前进程的健康回执可读，再核对位置、窗口及模块。按最近秩计，P99 等于最大值。单位 ms，四舍五入至整数。

| 游戏与档位 | 版本 | P50 | P95 | 最大 | 最慢轮次 | 输入到反馈最大 |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| 星潮玩家 | A | 1050 | 2506 | 2585 | 11 | 94 |
| 星潮玩家 | B | 1084 | 1673 | 2156 | 16 | 109 |
| 星潮开发 | A | 2840 | 4833 | 7416 | 16 | 107 |
| 星潮开发 | B | 1278 | 3414 | 3535 | 20 | 101 |
| 星港玩家 | A | 889 | 1174 | 1661 | 8 | 102 |
| 星港玩家 | B | 894 | 1658 | 1876 | 14 | 86 |
| 星港开发 | A | 1110 | 1510 | 1774 | 6 | 85 |
| 星港开发 | B | 1123 | 2003 | 2098 | 5 | 86 |

[分轮对照](../../../tests/play/targets/windows/comparison/README.md)使用 `index-boot93.json`，摘要 `66629ace1ef9c3684ffeb33f0cf867357822bf07961fb532a1b372497c99d7c8`。仅 8 份冷启，`aggregate-boot93/comparison.json` 为 `345e00dc4a5ffe1a4b4bbca3a307af67d0b2fff9fc7c19556d5f7b9e9887147f`。原件逐份回放通过。实测中有其他仓外编译和 E 盘排队，未把不同时间段的长尾差值归因于版本。

- [首两帧](../../../tests/play/desktop/first_frame/README.md)复核发现，`diag-pair-Starfall-01` 的 A 在首帧业务回调后等待 1254.827 ms 才结束这一帧，首两次 Surface 返回相隔 1261.907 ms，下一帧推进量触及 500 ms 上限。该进程无待确认候选，选槽确认直接返回。8 颗 A、B 的首次已领反馈为 85.1、133.2 ms。领取后 300 ms 内的最长帧工作耗时分别为 7.23、11.19 ms。诊断汇总 `06f2a2bfb38c0775acebd74dbc1abc8995371880be599c3efc1083924dfbd9e4`。
- `diag-pair-Starport-01/cold` 在首帧前等不到回执。安装校验 15882 ms，建窗阶段 10243 ms，未取得首帧。失败复核 `starport-failure01.json` 为 `e980fe0a3c6e3b3c9e60591a5d36dacc87b9259de85410b149726c7f18879521`。重跑 `diag-pair-Starport-02` 同段 570、267 ms，汇总 `ae3c75186cff2fe169a66146a99e2b31d3ba6714a665df09277dc43cc1c068a7`。
- 同期 `paired-cost-Starfall-01` 建窗超时，`paired-cost-Starport-01` 可回放但客户区变化不足。保存原件，另用新目录做[玩家档配对](../../../tests/play/desktop/player_cost/README.md)。星潮 02 正式 A、B 动作区间系统显示间隔 P99 为 16.755、16.732 ms，星港 02 附同批可见链证据后为 16.726、16.730 ms。报告分别为 `f65a9609994b8f8e1e3091fb62021d172515671979787f1b0effdd009bc6ea75`、`ebb553c15953265f3ac366473990e185bc309936ae05b28dc8db4ff12f70b84f`。
- 在新建的隔离 A 用户档占用诊断写者锁，首帧业务回调至解锁的重叠时间分别为星潮 525.46 ms、星港 522.24 ms。解锁前两款游戏都没有第二次 Surface 返回。原件位于 `E:/Nova94/hold-fall93-01` 与 `hold-port93-01`。受控反例确认实时帧循环会等待诊断写入。文件时间无法独立区分真实慢盘时的强刷、关闭和换名耗时。

第 93 轮保留为对照。首帧后的实测停顿需要改动宿主。新一轮按新宿主摘要重新封存四份 A 并签发 B，性能三轮和长稳使用同批新版本，不能与此处的 160 个样本拼接。
