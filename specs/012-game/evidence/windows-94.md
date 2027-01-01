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
