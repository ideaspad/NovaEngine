# Windows 双游戏第 94 轮验收

[任务](TASK-012-12.md) · [第 93 轮的首帧停顿](windows-93.md) · [启动策略](../../../hosts/windows/application/boot/README.md) · [成本口径](../data-model.md#cost) · [分端验收](../contracts/targets.md)

FR-012-12、TEST-012-12。PLROUND-02、PLROUND-03、PLPORT-01 在同一台 Windows x64 上的预验。下文各次时长按独立运行计算。日期按 UTC 记录。仓外目录相对于验收机 `E:/Nova94`。报告和采集原件分开保存，摘要为 SHA-256。

## 首帧修复与验收条件

`e4ff000` 修改实时窗口宿主。首帧展示及业务回调后，仍在窗口线程确认版本选择和生成该帧的诊断内容，再将诊断写入交给后台任务。正常关闭等待写入，轮询和关闭只传播一次异常。临时文件、独占锁、原子换名、两次强刷与受控会话的同步行为保留。启动时的安装校验、B 的首次版本提交和采集器等候回执仍可能受到磁盘延迟影响。分别测量首两帧间隔与首次正确反馈。

- [CPU 回归](../../../tests/play/desktop/health_async/README.md)使用真实启动类和文件操作，在隔离副本加入闸门并替代版本存储器。7 组通过，6 个错误证据均被拒绝。后台阻塞 1000–1010 ms，四个实时场景各完成 100 次无等待轮询，受控路径仍然等待。报告 `E:/Nova94-health/run01/summary.json` 为 `e821c52f2ec06c007339113ea55e2c1b1081ce339658c0950a7780321f030f12`。
- [现场快照](../../../tests/play/targets/windows/environment/README.md)沿用第 93 轮的 Windows 10 专业版 x64 19045、i9-13900K、RTX 3060 Ti、交流供电、主屏 2560×1440、标称 59 Hz、缩放 125%。运行目录在 E 盘，未清操作系统缓存。使用 Python 3.15.3、.NET SDK 10.0.405 和自带运行时 10.0.16。冻结卡、原输入顺序、750 ms 领取反馈要求及失败留存规则不变。
- 重新构建正式应用 SDK 和四份 A。内层 SDK、5 个原生文件、183 个运行时文件和游戏源码与第 93 轮一致。业务模块嵌有宿主摘要，随宿主重新编译。四份安装共 888 件，各档仅宿主、业务模块、应用配置、业务清单和签名变化。
- 预登记 `prereg.txt` 为 `7754b90f863784328ef55b558e20f982855658346d552847668035ce1d02d618`，现场 `env01/report.json` 为 `d6e0804dcd8214b3c077fee1c9b6d3a83234cebbef963449e6d828f5be65b2e7`。应用 SDK 为 `cb97a0be2d355dc5775a461573e04f46bfd827baca6f24ebf76e93b294bb0e09`，`E:/Nova94-build/handoff.json` 为 `55296ed5bee21962514d7efc653e569cc7a8c6a2ac85c47a5f0d85cb64fd1f4c`。构建 A 阶段连续墙钟 68.149 秒，含复用材料核验、两次 SDK 组装、安装和四档构建复核。`E:/Nova94-cpu/timing-a.json` 为 `da5c11b00dbbe98032c118ff2cf72474cc01bb5e391eb5b380c3a1338acf3597`。

## 锁竞争与首两帧

[首帧夹具](../../../tests/play/desktop/first_frame/README.md)使用两轮单独编译的计时宿主、相应玩家安装和全新 A 用户目录。预先持有同一个诊断锁，在第一次业务展示回调结束后继续持锁约半秒。报告位于表中目录的 `report.json`。时间单位为 ms，后续返回数只统计解锁前的 Surface 完成。Surface 计时反映进程内帧循环，实际系统显示间隔另测。

| 目录 | 首次回调后持锁 | 回调结束到帧尾 | 首两次 Surface 间隔 | 后续返回 | 报告 SHA-256 |
| --- | ---: | ---: | ---: | ---: | --- |
| hold-fall93-01 | 525.461 | 632.951 | 638.155 | 0 | `a93827202d8c4a85f52ada67467fa143d856847e6c9d16f0ab300b8eed8adb30` |
| hold-fall94-01 | 518.394 | 8.882 | 12.290 | 33 | `31cc8a8391951d50de440fae2301a4a64d34f2fd0d6791a3c084b833c3cedbd8` |
| hold-port93-01 | 522.241 | 697.173 | 705.199 | 0 | `3d64c92da5b366f85401173a8ea58de605d7d29dec30c7abcd33e8862b340cb9` |
| hold-port94-01 | 532.123 | 10.000 | 14.020 | 33 | `3a06377489c8cad2832a7bbc5f79b7287e98c88e8f8b9a937ca03b2581691d54` |

复验使用 `hold.py live` 的 `--expect blocked` 与 `--expect progress` 两个条件。第 94 轮的诊断构建复核见 `E:/Nova94-perf/verified.json`，摘要 `b9d6581dfc9fb83f617a1d7cd88a735cb2e8c96e872b036f3b29014618d4a948`。每组一次，留给磁盘的时间是人为控制量。可据此确认持锁期间帧循环继续推进，无法推断所有磁盘负载下的启动耗时。

## 四档 A、后制 B 和交付包

实测从 2027-01-01 18:09:09 UTC 开始。`wall.jsonl` 记录驱动墙钟，含启动、交互、等待和复核。表中原件位于 `first01/<目录>/report.json`。星潮玩家档按领取松开到首张可辨认的 OWNED 客户区样本计，6、7、8 和暂停恢复四例依次为 84.58、71.28、92.98、85.72 ms，均在 750 ms 内。该值受截图频率影响。

| 目录 | 墙钟秒 | 核对范围 | 报告 SHA-256 |
| --- | ---: | --- | --- |
| Starport-pack | 32.248 | 5 例 | `711f3e22427a4c7612bca5351545df4ad5f26899ad064c7326088ce0ada000ff` |
| Starfall-pack | 199.929 | 7 例 | `3a27dee2d95f5b18c7eb54e7fa92a4006628b2a9ac164426909c6e986fb9e6c4` |
| Starport-preview | 70.902 | 8 例、19 窗、1729 帧、178 样本、81 动作 | `6c35b63d271caada55cec20a9a30dacee8698115aafcbba7d57b3ee7b10c4921` |
| Starfall-preview | 64.295 | 11 例、2058 帧、211 样本 | `4c9e10ad47c38b049140a176304611ac0ee96a30b72802f12808bf483757221f` |

18:15:21.901139 UTC 封存四份安装及八张画面，耗时 7.546 秒，`seal01/receipt/receipt.json` 为 `6772f4936124432fc7ddb2bba16e1a11aad392dd47bddd874370431f574abd42`。通过封存回读后才构建四份 B 与测试故障件。公开验收索引 `E:/Nova94-build/public.json` 为 `97e9b8e288c0ced1cd90517e9403aeec50faa696f7ccd2c13ac3bf22aa720845`，仅使用本轮测试信任。后制阶段 20.989 秒，五件交付与复检 49.026 秒。三个构建和交付阶段合计 138.165 秒。从开始构建 A 到五件交付通过的连续墙钟为 600.058 秒，包含中间现场试验、封存和等待。计时索引 `E:/Nova94-cpu/status94.json` 为 `47d3bb497622b1362dbfc695d457af071dbe7ac92714e1f4ff90a2937b6569e2`。

- `E:/Nova94-build/delivery/Nova-Windows-Paired-AB.zip` 共 68,128,737 字节，`3e459bfd2fd24ab277dbaab15edd8733110f1490a112d58548489fd608218457`。包含两份玩家 A、两份玩家 B 候选及共用工具，未混入故障件或修复件。
- 同目录的现场验收包 `Nova-Windows-Field-94.zip` 共 68,138,265 字节，`318c69057a2dad0724d5e998eeb61c18366d47033b21b6d5d89bdaf4d9c1fb69`。本机已核对解包及现场预检。两包的适用平台都是 Windows x64，异机和物理断网保留。
- 四份 B 的独立归档 `Business-B-four.zip` 为 `27fa1dfb41eede24225e29cdc3ebdd6c5dae389a63827839f1c8b5c003f6b8aa`。验收目录和大文件在仓外保留，源码仓库只提交实现、驱动、复核口径和摘要。

## 隔离、故障注入与画面

- [安装拒收](../../../tests/play/desktop/rejection/README.md)的 56 个反例均被拒绝，`reject01/report.json` 为 `a1913cce66a81fd0b167689fe618376c4f650a7deb685fb901a2195936c2a089`。将四份安装恢复后，从 `repaired-a01-*` 四个新目录分别打开并跑一条选定路线。完整流程另以四份首轮原件核对。
- [交叉复核](../../../tests/play/desktop/cross/README.md)检验 888 个安装文件、四份后制 B 和四份真实 A 存档。两份玩家档的 SceneClient 均无 CLR 入口，开发档可识别创作入口。40 次错误候选全部拒绝，对应 40 次正确候选全部可暂存。12 次异档、12 次映像错配、4 次迟到确认和 76 个附加静态反例均检出，四份未确认 B 退回 A。独立脚本核对 2309 份材料，原件前后摘要相同。重算用 `python -I -B -S -O -X utf8 E:/Nova94-cross/review.py b80bfe17488c92c0107b20dc85b30131199d2dd37f40d66ecfb769051fbc2a5a`。
- [存储切点](../../../tests/play/desktop/store_cut/README.md)的 24 组强停和[提交故障](../../../tests/play/desktop/commit_outcome/README.md)的 32 组注入共复读 112 次。8 组同步诊断故障保留已提交的 B，新进程生成第 3 代回执。异步路径由首帧夹具另验。星潮两档另做 24 组[迟到确认](../../../tests/play/desktop/late_confirm/README.md)，检查 56 份未发布草稿与 130 组绘制列表。60 个反例均拒绝，恢复和重复点击后始终只有一条已领取记录，余额为 1。强停仅作用于受测子进程，未切断电源。`E:/Nova94-cuts/commands.txt` 记录实际命令，`E:/Nova94-cuts/audit.json` 为 `a3e9a2fd95d76f6a2b6a88bbc2e3fbb4c9b2179807faad3e9a62ed55d6da2cdb`。
- 四档硬件渲染复核共 4 窗、16 帧、6 对相符，`render01/gpu.json` 为 `359173f882c67125b447ab15e0ddc5df0519b6999e3537e910a06e9e5ea91a48`。星港[缩放直显](../../../tests/play/desktop/scaled_player/README.md)在 540×900 客户区分别检查全部、最大边界和恢复三帧，每档 1,458,000 像素均为零差异，均拒绝两种无效网格。玩家档 `pixels01/pixels.json` 为 `5556d7457bbc0eb690d97367b198def705754ca9053c2ad2a3bbb7c9bb1b5090`，开发档 `preview-pixels01/pixels.json` 为 `fe11f5b42479a3f40b97eaeac512666e480d2feb431f751540252686a94f958b`。
- 两款游戏均在[独立实窗宿主](../../../tests/play/targets/windows/reopen/README.md)保留业务实例，主动关闭窗口再创建，设备代次从 1 到 2。旧按下对应的迟到松开不触发点击，新按下与松开只生效一次。`reopen01/summary.json` 为 `58b9d83503395df486051ca21aa43d3f3f8700328bd03bf556a90bccb96d854c`。本项未触发显卡移除，不能证明原启动器会自动恢复。

## 四条更新路线

[更新入口](../../../tests/play/desktop/updated_routes/README.md)按 `run.py live <路线> --public E:/Nova94-build/public.json --pin <公开索引摘要> --out <目录> --exclusive-desktop` 开窗。按原驱动再次校验各目录的 `report.json`。首次 `update-fall_pack` 在 `b8-from-a6` 检测到外部桌面输入后中止，保留 `failure.json`。新目录从首场重新运行，未拼接中止样本。两次尝试的命令、起止及回读见 `update-batch01.jsonl` 和 `update-batch02.jsonl`。

| 目录 | B 候选摘要 | 窗口 | 报告 SHA-256 |
| --- | --- | ---: | --- |
| update-fall_pack02 | `17cf2ef98eb56b4949bdb102ddc2ff20ad2871db5a7c63dc9099f14ed7159a41` | 12 | `e8b1a64a5970050e73e276c482748a22454b35d701a9048e72278d8207a3ef61` |
| update-fall_play | `57969d8cf1f7bbd3ea595eed60fa90cc902f078348f9ed11c1dca1e0af4d4d6c` | 16 | `32b996305696a72aa0659555ed6bb673f94bc5ff10c2efe9354443b5d56304c7` |
| update-port_pack | `cd3b8bf2b3652cdb1270b65906ba93a6e8e3a385bcb21aa0bb13099c5de998c5` | 6 | `fbca0274e2371728a26f167087228651605cc122d00996dc4ab67e1346b7d29a` |
| update-port_play | `39466d1b6138af4bc09d103d825d4992b2d1e14b38c29a2a80bf9fc4ae7eeb01` | 5 | `e5d6c74fc453def93f71379736de72bfcb80070822194386455165dfa9bc16c0` |

- 星潮玩家档 8 份账户、462 帧、260 条输入边。A 在 6、7、8 颗新领取的首张 OWNED 样本为 85.5、86.0、87.3 ms。B 在 6、7 颗首张 DENIED 为 80.7、83.7 ms。被拒后重试 8 颗及独立 8 颗成功，首张 OWNED 为 86.1 和 82.2 ms。升版、重开、回退时已持有的三组保持 OWNED，未算进新领取。开发档核对 2635 帧、229 次采样、5 次暂存。
- 星港玩家档核对 107 张图，开发档核对 174 帧、81 次采样和 46 个动作。暂存中仍为 A。冷启进 B 后，首降直接再飞被拒，换语再飞成功。两款游戏均以本机实窗验收，未插入网络状态切换。

## 故障后的修复与玩家边界

[故障驱动](../../../tests/play/desktop/recovery/README.md)先独立复读 56 个开发档窗口和星潮 3 个未领取窗口。再为两款游戏各制一份独立试验版 D，保留 B 的玩法，更新试验版标识。两作各自的 A、B、C、D 模块均不相同，正式安装和原交付件未变。签发阶段含前置复核共 21.733 秒。星潮和星港的 D 构建、签发与复核分别为 7.213、6.309 秒。签发报告 `E:/Nova94-build/repaired.json` 为 `9fd43e1530b1ba5d27afaa85f5d981c94b36baafe9913062841e68b2496f031b`，交付复核 `E:/Nova94-cpu/rechecked94.json` 为 `c8d8be5811994e1aba82c80ccd9b4b39ca25f3ccafb53b8d7643989d72725521`。

| 目录 | 窗口 | report.json 的 SHA-256 |
| --- | ---: | --- |
| fault-Starfall | 28 | `1fcb14a4195239f9d5cda09bb1b56de068e50955ea2f6cbd64e70ffc36d74176` |
| fault-Starport | 28 | `1933a75c87b21a8beb440c4425d18bc453fc4ed67b9b6ae56b88dafa65d4d0de` |
| unclaimed01 | 3 | `da17aea8b249a2d2dbeb13e81e39ffb84ac7c47fd3200bd29760af3624e7d033` |
| repair-Starfall | 9 | `e799017fac6fb5c61a03c38cd79ba7cbfc71da29e0a059e4c3c7efd1698d2c83` |
| repair-Starport | 7 | `f7fda1c305734873e63f4a3cd1a0abbe019b13ec05b02140465b7f214f327b46` |

[修复现场](../../../tests/play/desktop/repaired/README.md)在上述故障用户档上运行。星潮、星港 D 清单依次为 `20183204d0af207dfc4e33163642940691446263b6b3f28662f9eafdfa6664a3` 与 `499afd55103df752a6a1497e7b638050323e7a24cdcd6c07bdf6ffa04df59b59`。两款均保留失败候选的隔离状态，D 首次确认后重开，暂移 D 模块后可选回已确认的 B。星潮分开检查已有凭据、曾拒绝与尚未领取，首次有效操作只入账一次。星港落稳后须先换语，再点击起飞。命令与时间在 `unclaimed-batch01.jsonl`、`repair-batch01.jsonl`。

- [共用用户目录](../../../tests/play/desktop/isolation/README.md)实跑 8 窗、912 帧、117 次采样、2 次暂存，复核 462 个安装文件及 10 个检查点。`isolation01/report.json` 为 `08bf9dac2c1bc94ad79841c52273bbc9004776b43bf05d1dcac4cfd1617c1bbe`。
- [开发会话边界](../../../tests/play/desktop/control_boundary/README.md)在 A、B 都试用相同的 `--session` 输入。玩家档拒绝、退出码 2，未出帧，用户目录不变。使用同一安装与用户目录零参数重开，可正常进入战斗或升空。开发档则读回了预期帧。端点检查只覆盖探测时点。`control-Starfall-01` 与 `control-Starport-01` 报告分别为 `2af646014184c6e444e45bec7c1749ba25c5b25171fabd223b11cdc82c9d4243`、`e132b0b7847eb209fc17f70f731e988b73ded347e3920d1382d719c7081c8f08`。
- `first01` 两款玩家档各 7 个进程记录均为 120 DPI、退出码 0。星潮 `6-again`、星港 `focus` 含按住时最小化再恢复，星港另验取消捕获与双实例切换。四档[无窗回归](../../../tests/play/flow/window/README.md)逐档检查 2,990,061 个投影像素、2000 次暂停恢复和 7 类输入中断。仓外 `E:/Nova94-window/summary.json` 为 `84ab6d13dc3e71d5bd788358e68ca3dee75b89d96c7c0c08091204baac3a832a`。现场四个 XInput 槽均未连接。固定缩放、鼠标和开发档刷新键的结果不能外推到跨屏 DPI 变化、完整键盘玩法或手柄。

## 交付复读、业务构建与开发修改

从原[双游戏交付 ZIP](../../../tests/play/desktop/paired_delivery/README.md)解压到 `paired01`，用其中的工具准备安装，再用 `metrics/measure.py live` 分别运行 A、首次 B、再次 B。6 个进程完成，`receipt/receipt.py replay` 和 `metrics/measure.py verify` 独立复核。现场复核摘要 `db6f24fa1944ed03a2383cee7fe9aabe97981d8283e6b70dcc718169603c96c1`，计量摘要 `2843d840279ae0de560d6f92bd9148428560f6f9ab274de478272a6d9fe5c5a8`。五份交付件压缩后合计 67,793,144 字节，展开 152,991,209 字节，未重复计入外层包。

四档业务模块另做计时。表中每格为 5 次 `dotnet build` 含还原的墙钟中位数，单位 ms。80 次编译的 DLL 均与正式件摘要一致。采用低优先级，18:26:25–18:30:30 UTC 与脚本回归和部分功能验收并发，星港开发档首次编译最慢 13,622.79 ms。与第 93 轮调度条件不同。复算命令 `python -I -B -S -X utf8 E:/Nova94-buildcost/summary.py`，`summary.json` 为 `7dfd216c22864d2acdd68af6346d2f7109692ce78436276faf6af69738dc48b5`。

| 业务模块 | A 首编 | 无改动 | A 增量改 B | B 干净 |
| --- | ---: | ---: | ---: | ---: |
| 星潮开发 | 2854.05 | 1011.80 | 2607.33 | 2802.18 |
| 星潮玩家 | 2710.08 | 1010.29 | 2534.12 | 2711.01 |
| 星港开发 | 2853.75 | 1014.27 | 2659.76 | 2827.77 |
| 星港玩家 | 2934.37 | 986.29 | 2624.35 | 2654.23 |

[开发档刷新](../../../tests/play/flow/reload/README.md)的 `run.py --timing` 先验证坏图、坏值和恢复，再记录一对直接保存。另以 `agent.py --timing` 验证审批、内容和撤销。受控提交使用启用 USN 的 C 盘隔离副本，未修改卷设置。工具安装摘要 `fff5180a28d790f431532f0b06a694324815cdcb5ea8b162e7aca41d74f69f65`。下表按修改、撤销的顺序给出一次实测，单位 ms。直接保存从写文件调用计时，受控调用含命令行进程启动和退出。保存返回后还要显式 F5，最后校验更新后的客户区。采样包含驱动检查，不测物理面板和人工等待。

| 目录 | 保存调用 | F5 到应答 | 保存返回到正确画面 | 调用开始到正确画面 | 报告 SHA-256 |
| --- | ---: | ---: | ---: | ---: | --- |
| reload-Starfall-01 | 0.05 / 0.05 | 44.48 / 45.18 | 175.45 / 190.85 | 175.51 / 190.90 | `3cd3e91adaf64224ffa9fb5a007b390be0480b619b46b520c894d26b17a558af` |
| reload-Starport-01 | 0.07 / 0.07 | 55.61 / 46.67 | 93.08 / 75.99 | 93.15 / 76.06 | `d6d60f25d0f5afadc6f73eae90d45c4a8a92193d74fe42dd1551c47217ea42a7` |
| agent-Starfall-94-01 | 371.99 / 355.82 | 54.52 / 51.59 | 692.30 / 628.49 | 1064.30 / 984.31 | `22652d5a48fb4f91d877372ffd5fd92adf80b03d620b34e2b4f626c3c5494090` |
| agent-Starport-94-01 | 336.18 / 366.90 | 54.68 / 50.69 | 528.59 / 548.61 | 864.76 / 915.51 | `af00883bffc05c1253fe0db16b837de861d68dbf2edbadced2ad2baca94d3a5c` |

## 正式包同动作区间与显示

[配对成本](../../../tests/play/desktop/player_cost/README.md)比较玩家档 A 与首次使用 B 的对应动作。星港另验暂存 A，采用本批直显构建和像素报告。按 [PresentMon](../../../tests/play/desktop/display_timing/README.md) 的系统显示时间戳与提交时刻各自裁剪。间隔单位 ms，丢帧列为标记丢弃的提交数。复核的 `paired-cost-Starfall-01` 为 `349e8b83dfdbd176167a4a74458316172de4b225183c8027d4d181fe0294cb19`，`paired-cost-Starport-01` 为 `d04a29b2ba1ef0e369fe68a0bb5e01cd5d5f3451d0f71cf60b80cd5807d33a06`。

| 玩家档 | 动作数 | 提交 P99 | 显示间隔数 | 显示 P50 | 显示 P95 | 显示 P99 | 显示最大 | 丢帧 | 托管分配字节 |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 星潮 A | 63 | 18.030 | 1657 | 16.680 | 16.777 | 16.791 | 33.397 | 128 | 2,598,528 |
| 星潮 B | 63 | 18.206 | 1659 | 16.680 | 16.776 | 16.786 | 33.459 | 127 | 2,671,776 |
| 星港 A | 21 | 18.028 | 140 | 16.679 | 16.777 | 16.798 | 16.798 | 9 | 635,400 |
| 星港 B | 21 | 17.927 | 138 | 16.681 | 16.787 | 16.792 | 16.801 | 10 | 692,816 |

四段的 GC 暂停均为零。托管计数窗口含读数边缘，见 `paired-cost-*-01-comparison.log`。四次短测 `smoke-batch01.jsonl` 均能复算。星港玩家 B 和零参数开发 A 前台显示间隔各 788、798 个，P99 为 33.382、33.348 ms。星潮玩家 B 和开发 A 各 854 个，P99 为 16.741、16.746 ms。短测不计入预算三轮、1800 秒长稳或物理屏幕扫描。

## 首次使用 B 的额外停顿

[诊断配对](../../../tests/play/desktop/performance/README.md)使用独立测试宿主。没有人为持锁。星潮 A、B 同为 8 颗，领取松开后 300 ms 内重叠帧最大工作时长分别为 6.259、6.621 ms，首个 OWNED 样本分别为 85.5、82.8 ms。星港首轮 `diag-pair-Starport-01/cold` 中 `settled` 采样调用迟到 95.003 ms，超过 80 ms 上限，原件保留。采样点附近进程仍在提交，未归因为首帧。新目录从头重跑，未改判据。

| 复核窗口 | 首次业务回调结束到帧尾 ms | 首两帧起点间隔 ms | 首两次 Surface 返回间隔 ms |
| --- | ---: | ---: | ---: |
| 星潮 A | 9.038 | 26.510 | 12.256 |
| 星潮首次 B | 318.836 | 334.649 | 324.107 |
| 星港 A | 9.583 | 34.133 | 13.537 |
| 星港暂存 A | 9.544 | 34.128 | 13.425 |
| 星港首次 B | 168.736 | 209.170 | 180.585 |

- 星潮 `diag-pair-Starfall-01/pair.json` 为 `2f12a660cd755637a04c5c752a7b931bad62c2d8f67cd9d982d56370f43bbf62`，首帧汇总 `76a10c845ef09ef8fdae39c703c9a3c7a9df3c2cc221e5905306c1942ca612f5`。
- 星港 `diag-pair-Starport-02/pair.json` 为 `8903e4e00b8d8da9e98409bc5dba3b58dd65294970ff743d8e71a7ba1f8372aa`，首帧汇总 `b8f4728aeb1ac4999e48ab37b6248a841ee3bdd6985eb7e7a10ac2bee5c398d3`。两款均用 `first_frame/run.py pair <目录> <原报告摘要> --probe <对应诊断件> --check <首帧汇总摘要>` 复核。
- 两次首次 B 均有第 2 代尝试及第 3 代确认，帧尾没有 GC 暂停，线程 CPU 计数均约 15.6 ms。验收盘上 `selection.json` 从最后写入到元数据变更约为星潮 306.4、星港 136.8 ms，接近同步提交区间，包含强刷、关闭、换名及调度影响。文件时间只能估计该段，无法单独计出强刷耗时。诊断回执后台写入已避开帧循环，首次候选的选择记录仍在展示后同步写。下一轮保留同步校验与原子发布，考察将私有草稿强刷提前到加载期的效果，同时复查启动总时长。

## 独立进程启动对照

[启动驱动](../../../tests/play/desktop/boot_times/README.md)于 18:42:30 至 18:54:40 UTC 分八组串行执行，每组 20 个新进程。冷启计到首次操作出现正确反馈，输入至反馈另列。B 先在独立一次启动中确认，之后 20 次都使用已确认的第 3 代。表中时间单位 ms，末两列单列首次 B，不混入分位数。使用系统当前缓存，机器还有其他活动。每组样本量为 20 时最近秩 P99 等于最大值。

| 目录 | 冷启 P50 | 冷启 P95 | 冷启最大 | 最慢序号 | 输入至反馈最大 | 首次 B 至正确画面 | 首次 B 至确认 UTC |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| boot-fall_pack-A | 1048.27 | 1382.88 | 1494.13 | 9 | 109.71 | — | — |
| boot-fall_pack-B | 1058.02 | 1207.45 | 1426.65 | 19 | 109.77 | 1151.45 | 705.66 |
| boot-fall_play-A | 1278.54 | 2643.14 | 7536.40 | 14 | 100.24 | — | — |
| boot-fall_play-B | 1279.49 | 4080.55 | 6706.69 | 10 | 108.39 | 1466.71 | 1034.30 |
| boot-port_pack-A | 864.88 | 1160.60 | 1164.42 | 9 | 101.54 | — | — |
| boot-port_pack-B | 876.53 | 1471.78 | 1944.07 | 9 | 102.34 | 933.50 | 646.03 |
| boot-port_play-A | 1080.36 | 1168.45 | 1682.02 | 17 | 101.41 | — | — |
| boot-port_play-B | 1071.61 | 1402.51 | 1639.63 | 11 | 102.56 | 1079.86 | 807.38 |

星潮开发 A 第 14 次总计 7536.399 ms，进程创建到健康时间戳 6918.784 ms，输入至反馈 88.717 ms。已确认开发 B 第 10 次总计 6706.686 ms，对应分段为 6129.733 和 92.134 ms。两次均在首次有效输入前出现长等待。另有开发 B 第 13 次进程到健康时间戳 1203.506 ms，驱动就绪读数 3778.810 ms。后者含等待诊断记录可读的影响。未同时记录磁盘队列，不能归因为单一设备或进程。保留慢次和全部原始读数。

从 `9f8e6bf` 的干净导出独立复算 `boot-batch01.jsonl` 的八份报告。用[分轮对照](../../../tests/play/targets/windows/comparison/README.md)的 `--partial --replay` 逐份调用原验收驱动，8/8 通过。`index-boot94only.json` 为 `8ec4d08556d6c0b6b42c824faa17bcb4cd943f4c985409e96e85b9341e5a2342`，对照摘要为 `4d55d953e2720ae0c21972039167d372f839e0aad55fa00794a5303e2b190d54`。本轮用于启动对照，完整矩阵为 false。后续预算和长稳使用新一批正式件，不能与本轮拼接。

本轮还在本机导出 4959 份已入库文件，独立复验环境、两份玩家 A、两作重建与异步诊断。脚本回归 252 项，游戏单元测试普通与优化模式各 1090 项。四组需要 USN 的测试使用 C 盘独立临时目录。第二次导出复验须保留本轮源码，后续宿主及夹具将随首次 B 修复更新。
