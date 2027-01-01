# Windows 双游戏第 95 轮实测

[任务](TASK-012-12.md) · [第 94 轮对照](windows-94.md) · [启动契约](../../../hosts/windows/application/boot/README.md) · [成本口径](../data-model.md#cost) · [分端条件](../contracts/targets.md)

FR-012-12、TEST-012-12。记录 PLROUND-02、PLROUND-03 和 PLPORT-01 的本机部分。日期使用 UTC，未注明的验收目录相对于 `E:/Nova95`，建包目录相对于 `E:/Nova95-build`，摘要均为 SHA-256。仓库保留实现、用例、命令和结果，安装物、每轮图像、原始计量和用户副本在验收机独立留存。

## 首次确认的写入时机

第 94 轮已解决等待诊断锁时帧循环不前进的问题。首次进入新候选 B 时，展示后的确认仍会同步创建并强刷下一代选择记录。星潮与星港首次 B 的帧尾分别出现 318.836 和 168.736 ms。另有已确认版本在可操作之前启动缓慢，需分开计量。

`00395a5` 仅在零参数窗口已持久记录本次尝试后准备私有草稿。写入与配置读取和业务启动并行，建窗前等待准备任务。首帧业务展示成功后仍由窗口线程持原写者锁，重验代次、许可、尝试号、候选摘要和完整内容。根据实时状态重算确认记录，逐字节相符才替换日志。草稿失效则走原同步写入。一次换名的结果不明时停止，不重复提交。用户档、存档、权益和应用公开接口沿用原格式。宿主摘要已变，整套重新构建和签发。

- [启动与诊断夹具](../../../tests/play/desktop/health_async/README.md)用 `run.py --dotnet <私有运行时> --out E:/Nova95/health01` 实测，并用 `--verify` 复算。8/8 通过。启动中止时释放操作等待了 400 ms，清理 1 次、选择提交 0 次、诊断写入 0 次。实时候选的准备在后台线程执行，受控会话及无尝试号版本未准备。报告 `health01/summary.json` 为 `8484a09a756a1b22b254f4ce9916ef27aea41dbe2b6b6a16575a7df4bfc212e1`。另以未改副本和 12 份负例复核，负例均拒绝，`health-negative01/results.json` 为 `cf74d8aa26696f19063df61a525082227c593fba209f0c1de716b4c95b731121`。
- [选择记录夹具](../../../tests/play/desktop/confirm_prepared/README.md)先用第 94 轮四份旧安装配第 95 轮存储器，检查 56 组、112 次冷读、8 次受控强停。旧安装只提供已签发的测试输入和冷读参照。含同名文件已存在、草稿损坏、缺失、无写者资格、竞争启动、提前退出、换名前后故障。9 项含副本反例的单测通过。`E:/Nova95-confirm/trial01/result.json` 为 `893951626fc430984a342c92e6fafce4882a591822ec329908091df0eb479b28`。

## 封存前的来源

- 现场沿用第 94 轮硬件、屏幕、工具链和冻结操作卡。Windows x64、硬件 D3D12、星潮 960×540、星港 1080×1800 映射到 540×900。系统缓存保持当前状态，不人为断开网络。预登记 `prereg.txt` 为 `da560037abd305b915bc80bb69cadf46acc466b5e1fa419604beae118fe71666`，[设备快照](../../../tests/play/targets/windows/environment/README.md) `env01/report.json` 为 `e62779ea202419e67a1ddbe89829ade2b2b62955fc617b28e478ddd63ec9138c`。
- 由同一批内层 SDK、运行时和原生库重新制作应用 SDK 两次，`application-sdk.json` 为 `ac88936886b100e64b17ce924cbe128e48787cda78a5ca88ada7d93844ee4a0f`。四档 A 的 `build01/matrix.json` 为 `908c1e75ef369d248dcf2613f0a29debceb0ed1edd4aa11c1712d09e3d1eeb9e`，交接 `handoff.json` 为 `83e583ba9e4c10fb352a497d1ecfa3462d9a36ec70ca52bbb47bfb3325753bc7`。
- 签发工具也编译选择器。首次复核仍使用旧工具目录摘要，按预期拒绝。首次独立重制脚本缺少 SDK 模块路径，补齐后使用同一份冻结源码独立重制，四档工具都与重制件相符。94 与 95 互换试验信任的 8 例均拒绝，原信任的 8 例通过。`E:/Nova95-cpu/cross-issuer.json` 为 `fcb5a1bd458c5e29f16d174b1c95c06863484cfb64419a3ac0549408b0e3cf00`。原首次准备和拒绝计时 117.313 秒，含排查到完整独立复核结束的墙钟共 191.493 秒，两项范围重叠。

## A 实窗、封存与同批更新物

沿用[双工程操作路线](../contracts/dual-project.md)，先跑完四档 A，再运行封存核验并交出回执。各行墙钟含建档、实窗和驱动开销，不能用作单进程启动时间。原始起止在 `wall.jsonl`。

| 首轮目录 | 墙钟秒 | report.json |
| --- | ---: | --- |
| first01/Starport-pack | 30.047 | `42d98eb03504cf1a0dddc20553cd67d8949627b029fc71e8a049ae694e145a38` |
| first01/Starfall-pack | 211.124 | `50988e9354fbf127618ebdd05ff1dd4806fdef4aee48f852f67fa979ab25b410` |
| first01/Starport-preview | 147.217 | `ce42e3ff5feaed402de819bec78e800a0682997b4c14c5a9ea030a045ba52424` |
| first01/Starfall-preview | 118.216 | `8a9d2bff86f8f67f09f237818a7e83d1d5ec7d5a4a327a78e412740e83e1cd7b` |

- 19 时 07 分 06 秒 UTC 封存四份包、八幅图并校验实窗输入。封存步骤 11.717 秒。`seal01/receipt/receipt.json` 为 `54dc6b3849ab70231dd0ca15aac933b82e6d5a103400253666c88dd6a11fb5ee`，`seal01/result.json` 为 `494e05d79e4d7dc1f34729a78e0900965543c8c5fb6b6e8c870804d7925c86b0`。
- 之后独立签发 B 和故障候选 C。六件清单汇总 `E:/Nova95-cpu/bc95.json` 为 `3cdc5e8e3e5512c21fe1e7cb2382a7f786d8e74f96c7990053138c41fd3cad34`。公开交接 `public.json` 为 `7bda079969d50b2a8129bbbea9cbfb3ea7f63f5dbd3ecf2f92e42d2def797729`，四档更新矩阵为 `fe8bf8cdb3619e05a6666d37684157e324d472db1b33f1510007e8d8688cc221`，恢复矩阵为 `031769c18dfb50cc3f4b9a8cd5e7dc9dd52d8ffe84a3d00bd06a5478c8199e66`。
- 五件交付索引 `delivery/final01/release.json` 为 `8e1b9fba10a57ff68067e7fe37ab22f6d7a6a969e76b3d74e761833741c66613`。配对压缩包 `687f58dd5eb334dc56603cf4c79169c2da0b4f084295827f90ad74a0d1df3c11`，68,131,128 字节。解压到 `paired01`，校验五件并在本机准备两份独立安装。外场压缩包 `7e235fafe36668b80cdb4a4ecd772a8fbab9afa75dffe327e054c244fffce745`，68,140,656 字节。签发 B/C 30.876 秒，制作交付 52.326 秒，首次准备到五件完成的墙钟 839.472 秒，含实窗及排障。临时试验信任不外推至生产。
- [可见像素](../../../tests/play/desktop/scaled_player/README.md)逐档核对星港 3 帧 1,458,000 点，差异 0，各识别 9 个错误相位。玩家 `ff500cd8f8ea745e9c4422bf462501ccc134c4c254a4af2815cd8ce519bfb932`，开发 `a6aa783c66b5e88d55c7e2d4cead7347352b7428b9f0f9b5fbca26c2d5b4c076`。另测四窗 16 帧，复算 6 对 2,359,296 点。两作各自在一个进程中关窗、重开，代次从 1 到 2，`reopen01` 为 `fcd366c24930f941ba86de42bc3347962fcb13e57a00fa756c04a93670240777`。像素正确不代表显示间隔合格。

## 星潮慢盘复现

[星潮实窗驱动](../../../tests/play/flow/player_fall/README.md)保持原来的 750 ms 硬判据。首次 A 的四次新领取在松开后 85.58、80.22、83.50、86.07 ms 采到已领取。四档拒收 56 例并恢复原件，`reject01` 为 `498534d595cd539fbee8e5adc1eed11d1bdfc1ee81dd7762054afcf1fa71b3d6`。其中星潮玩家包恢复后，6 颗路线发生新失败。

| 同一恢复包独立起局 | 首次按下态 ms | 首次已领取 ms | 6/capture.json |
| --- | ---: | ---: | --- |
| repaired-a01-fall-pack | 87.14 | 1,238.30 | `96f3eebce03ba1c470bfa731983366cffc2e5fac70636771730152a73a985a09` |
| repaired-a02-fall-pack | 首样已领取 | 72.90 | `57b89165539beb83d070c4261e36964f00e80bfe2f62f7f0edc73906d0b72724` |

秒表从 `claim-up` 计。第一组至 1,037 ms 的连续采样仍为按下态，下一张已领取。最终账本余额为 1。两组重读 NTFS `FileBasicInfo`，由采集起始 UTC 和单调钟差对齐。失败组正式三件的创建时间约在松开前 2,558 ms，最后元数据变更约在松开后 1,116 ms。复测组对应为松开前 2,519 至 2,541 ms 和松开后 1 至 2 ms。元数据变更不能单独测出每个强刷耗时。失败组未同步采集卷负载，不能指定单一后台进程为原因。

第二组 6 颗及重开均通过，报告 `eae7831c325a9f0598aa22ea61ef3bdeebd89ee6b2ee711ac4cba1a55f8b6603`。保留第一组失败。只在最后一波后预写仍可能晚于点击，下一轮将提前准备不同结果，保持锁内核账、顺序发布和原时限。完整长稳及性能矩阵留给新一批，禁止拼入本批数据。

## 更新、恢复与隔离

[更新路线](../../../tests/play/desktop/updated_routes/README.md)读取同一交接和冻结操作卡。每次实窗捕获都用原件加摘要回放。先完成两作的故障组和星潮未领取组，再独立签发 D。

| 目录 | 覆盖 | report.json |
| --- | --- | --- |
| update-fall_pack | 星潮玩家包 12 局、8 个账户、462 帧、260 个输入边沿 | `2a8ff99db333586740d4c99372aa7cf7565ead2f8feb68528e6800b0410d8353` |
| update-port_pack | 星港玩家包 6 例 | `fa1deedd3353781aaaf9e17b27c302f53bc31b0d94f137c38d97341ecede6c86` |
| update-fall_play | 星潮开发档 16 例 | `be6cba95cb88f435e1a15e6b9be13ec0b17390d37335822b463dba8debb01d24` |
| update-port_play | 星港开发档 5 窗、46 个动作、174 帧 | `bf8653e07146c58ce20b5b12ca4f0c8e1a3f097e3b890132afcc577302792a8d` |
| fault-Starfall | 星潮 28 窗、59 项记录 | `8555847fc7a0acfb98bfbbc01e2aa759f186cfaf3bfcfec1ff7e94511c5d4f09` |
| fault-Starport | 星港 28 窗、59 项记录 | `d24fbcd198b2b334716f311e107a1ff9b679b1a2885f3a4255ccbd4c6a7d89f4` |
| unclaimed01 | 星潮未领取 3 窗、6 项记录 | `3d75d33631fbb89dfb5e3cbfdfb779f7f9e6eec51151acfda9d8e913cfc3d256` |
| repair-Starfall | 星潮 D 恢复 7 窗、未领取 2 窗 | `587dee029c53ca23a3b02e471bba41bd4838793649b0b4af4393bfc66ad33d4c` |
| repair-Starport | 星港 D 恢复 7 窗 | `30568b7322b127d1bd2092d1882a7db722631fa7ac72ea8dd44303bc60fb78aa` |

- D 前置 59 窗重算 `E:/Nova95-cpu/d-proof.json` 为 `4398ac5185f9e128de6a985c94fc9a8595c285ca01194551bf833d3bef9df971`，含前置复验共 23.047 秒。`repaired.json` 为 `390ae6eeaa8208dad242e4058bce9bb2a4d0ec83d8dee6c855145f49b59931a3`。末次核验 `E:/Nova95-cpu/rechecked95.json` 为 `98bd297de637436fb324a7f28e348d40a1896dcbee05f64172e52eb7c0a58ba7`，B、配对包及现场包未变。
- 控制边界首轮传入了候选清单的摘要，两作都在准备阶段拒收。改用 `update.json` 的摘要另开 02。开发档各观察两帧，玩家档各拒绝两次控制且两次可玩。星潮 `b2224b0028f05e2a2eaf4cce55f51c3f572838d86d2778f14f97c2ec502d2d02`，星港 `cef838f907edd4e49d9fbef21799afdd1cf17aa08c818b54b9ca05b5cb84aaca`。跨作实窗隔离 8 窗 912 帧、117 个样本，`isolation01` 为 `bed1508fba02071af311d3b42d77472535c52bd8594bc4213b21ea817374bcbd`。
- 解压交付物后两作各起 A、首次 B、重开 B。6 个新进程复核 `f27f5548d3ff86e3723d7f7259628ef78cc3a5109615ca07f5d113092746dddb`，计数器 `a89fade7a0309a6a81bba824366cb64980245d6b52eac8af0c89d986aff5d6b4`。本机独立目录，没有异机和物理断网结论。

### 开发迭代

[实窗重载](../../../tests/play/flow/reload/README.md)从写入或 Agent 调用开始到首次观测到变更的客户区画面，单位 ms。每项只记录一次编辑和一次撤销。Agent 用 C 盘带 USN 的独立副本。未计屏幕发光或人的等待时间。

| 游戏和方式 | 编辑 | 撤销 | 报告 |
| --- | ---: | ---: | --- |
| 星潮直接写 | 192.38 | 258.23 | `d6cb03465b7fe21b88695fec6a9c1769deff7e4e820066e9341a0746a18385f7` |
| 星港直接写 | 75.50 | 75.22 | `eb28637460548663d736b0c9c1ed4e8c2224c98296e6d8bc73d5edc70ed08a86` |
| 星潮 Agent | 1060.03 | 1128.25 | `fc2d39b1a8f19dceb6e5cf23b76f68d8cb83d4b8731c4a360916c796a11f501d` |
| 星港 Agent | 912.06 | 942.79 | `cc7b95517dcecae7769c4a22790c3bc076a23a73b0479603ea16b866c199de21` |

### 独立 CPU 复验

- `E:/Nova95-confirm/formal01/result.json` 为 `e38d8734fb7c9b9024262283ad94efab8a45c7b194017dd9f3d79a32a8eb9b6c`。56 例、112 次冷读、8 次强停，轨迹与第 94 轮相符。`E:/Nova95-cuts/audit.json` 为 `12af2451a3ba719d50807933861586e79a9f3e182e76977f36c0c9ced9ca5b55`。另覆盖 24 次强停和 32 次提交故障，各自双读。迟到确认首组两个观察线程错过观察时机，保留 `missed.json`，不计通过。完整第二组两档各 12 例通过，30 个反例拒绝。
- `E:/Nova95-cross/review.json` 为 `d9b0b60d721a16e0b6492f9287ecac49d329e19478b9c1af5c452cea94e37c8b`。4 份真实 A 旧档不变，76 个隔离反例、40 个候选错误和 28 个错误确认均被拒。40 个副本随后可暂存正确 B。
- `E:/Nova95-buildcost/summary.json` 为 `cb50172c4dfadcb484282477945eb6bc581af2ae72c1c2dd5143b36744f76776`。四档各 5 轮首编、无改动重编、增量 B、干净 B，80 次都复现目标 DLL 摘要。首编中位 3.455 至 3.995 秒，无改动 0.992 至 1.025 秒，增量 B 2.846 至 3.438 秒，干净 B 2.777 至 3.665 秒。最慢一次 8.444 秒。五件 67,795,535 字节，展开 152,995,305 字节、442 项。
- `all95-regular/tests.json` 和 `all95-usn/tests.json` 分目录各跑普通及优化模式，每种 1,034 + 58 项。另有 8 项 Agent 安装测试，两种模式分别合计 1,100 项通过。

## 首次 B 与紧接的 B 重启

用 [首帧复算器](../../../tests/play/desktop/first_frame/README.md)和 [冷启驱动](../../../tests/play/desktop/boot_times/README.md)的同一版判据，交错执行 94 与 95，逐轮交换顺序。每作 5 轮，每轮每版在新档第一次确认 B 后沿用同档重开 B。40 个独立进程全部有画面、输入、选槽与时序证据。两批游戏源码、计量代码相同，宿主和 SDK 不同。此处只比较附加诊断的玩家包。磁盘缓存和后台负载不受控。

表内均为 ms，每格为 94 → 95 的中位数。帧尾从首次 Presented 到首帧结束，提交间隔为头两次 Surface 返回之差。正确画面与正确操作反馈均从进程启动算起。最后一列先在同一轮相减，再取中位数。

| 游戏 | B 状态 | 帧尾 | 提交间隔 | 首个正确画面 | 正确操作反馈 | 反馈配对差 |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| 星潮 | 首次 | 53.078 → 8.537 | 56.456 → 11.743 | 1215.598 → 1152.228 | 1314.344 → 1253.132 | -61.212 |
| 星潮 | 已确认 | 8.228 → 8.258 | 11.529 → 11.424 | 972.226 → 1002.189 | 1055.419 → 1093.597 | 48.107 |
| 星港 | 首次 | 72.828 → 8.777 | 78.422 → 12.559 | 946.467 → 896.426 | 1059.105 → 1011.148 | -63.094 |
| 星港 | 已确认 | 7.809 → 7.865 | 11.868 → 11.663 | 928.901 → 800.522 | 1028.317 → 899.992 | -87.119 |

首次 B 帧尾五次最大值为星潮 8.773 ms、星港 8.820 ms。展示后到帧结束的等待明显减少，星潮已确认 B 的启动反馈配对中位反而增加了 48.107 ms。不能推断所有启动阶段均变快。预写与业务加载重叠，建窗前等待计入启动阶段，不能从这两个时间点推算单次磁盘耗时。

- `E:/Nova95-perf/verified.json` 为 `2ab7323ee51f3b65e1de1c2d9231bc778689f97341a304cae88e58d02d3b3b53`。诊断星潮 `7f763158ca7cdf0b6f83509f9745d5139cf01ad661943b8958bb9054092e5112`，星港 `70ee878b691bb07c1f653cb13df2942514e02274b360563a14a3e6cd63416149`。交错驱动 `E:/Nova95-perf/compare.py` 为 `83a07a98ce3e20e8ece333350df87e29d14ac92084135c80373fa8212e74d6f7`。
- 实测使用 `python -I -B -S -X utf8 E:/Nova95-perf/compare.py live <游戏名> <全新目录> --pin95 <verified.json 摘要> --exclusive-desktop`。用 `replay <原目录> <索引摘要>` 代替 live 及其参数，加 `-O` 重算。星潮 `first-fall01/report.json` 为 `e2568448caeb524d7ca917a6079ef77d55667ebab77f9433c89cb4d8597031c2`，星港 `first-port01/report.json` 为 `29f91ebff59a36e97f24433f2903454ef52751530d2548ae5468a8d0ee32e643`。
- 独立完整路线诊断另行计量。星潮 `diag-pair-Starfall-01` 在首局丢失前台，驱动已停止，未计入上述独立交错组。星港 `diag-pair-Starport-01` 真实 A、暂存 B 的当次 A 和首次 B 分别测得帧尾 10.301、9.821 和 8.643 ms。复算摘要为 `658f05ae38d53f2f38ea8c80899a940b4571dfa382273cdf555cbdb90419150d`。
- 星潮另起全套 `diag-pair-Starfall-02`，A、B 两个新账户各完成 8 颗实窗领取并再开。帧尾分别为 8.889、8.443 ms，头两帧起点间隔 24.976、24.027 ms。配对报告为 `bbc1ab2af0177f5b03691aca7aaa96ae71b8f70fb60d37d68e00a14d6f511efd`，首帧复算 `a72013f112994dcd2f657192bf6ac8f028cf54f2819710c7b2fd2840c73aa90e`。早先中断的录制没有拼入新组。

下一批见[第 96 轮](windows-96.md)。本批的短测及跨版本对照不计为新批次的发布判定。
