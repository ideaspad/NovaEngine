# 本机 Agent 对照执行约定

[任务与边界](../../../../specs/011-refactor/plan.md#rfflow-03-预先约定的对照方式) · [验收指标](../../../../docs/architecture/agent-validation.md) · [锁定参数](preset.json)

执行环境与评卷在游戏进程外。凡涉及正式题面、分片、初始材料、注入条件、外部判据、答案或与编号的对应关系，均由独立验证方持有。本文只约定双方可见的接口。真实工程代码和工具实现按执行前记录的摘要固定。仅允许在匹配的本机、隔离副本和固定程序中执行，禁止游戏进程执行模型提交的代码、路径、任意命令或下载新依赖。

## 试验与顺序

在 Python 3.11 及以上以本目录为可导入目录。各模块直接使用同目录文件名导入。时间全部以单调时钟的整数纳秒记录。字典默认只含规定的键，除注明的 Path、bytes、控制器与模型等进程内对象均须支持严格 JSON。未指明的整数均非负，布尔与整数严格分开。 非空 capabilities 必须有可调用的 backend.invoke，并限下列 15 种项目动作。摘要用小写 SHA-256 十六进制。存档只在私有目录写入。不能向控制台或公开报告输出原始提示、内容、文件、模型响应与判据。

- `schedule.make_schedule(case_ids,seed)` 与 `validate_schedule(rows,case_ids,seed)`。12 个不同的匿名编号，每轮各题独立一对，位置相邻，五轮共 120 行。每轮两组各先六次，同题逐轮换先。每行恰有 run_id 和 case_id（32 位小写十六进制）、arm（base 或 plus）、repeat（1 至 5）、pair（1 至 60）、order（1 或 2）、seed（1 至 2147483000）。同一对的种子、编号、轮次、起始工程和提示相同。
- `study.run(provider,model,preset,out)` 接受已就绪并预热的服务以及已冻结的独立提供者。out 是不存在的仓外目录。创建后只追加本次文件。先记录顺序，逐一写开始和结束记录。不得丢失失败试次或补抽替换。每个 run_id 目录内 case、loop 分开。保留当前试次的原始凭证与受限逐次记录。任何中断都不能冒充完成。
- `provider.freeze()` 返回 12 个匿名编号的列表。`provider.prepare(row,root)` 接受新建空 case 目录且只能为这一次准备。返回 case 字典，含 prompt（非空字符串）、image（公开 PNG 字节，可为 None）、project（Path，等于 root/project）、read 和 write（正斜线相对文件名列表，可写须可读）、capabilities（已授权的公共能力字符串列表）、backend（独立控制器，允许为 None）。`provider.judge(row,case,result)` 独立判分。`provider.close(row,case)` 在 finally 收尾，留存单次证据，关闭本次进程。准备失败由提供方自己回收，不能遗留进程。
- 用 `files.inventory(case)` 获取公开工程允许读集的文件与原始字节摘要。准备后和动作结束后各一次，独立方另外复核完整工程的副作用。对提示、图像、起始文件、授权与能力计算配对摘要，隔离目录和临时进程标识不参与。核对成对输入和同题多轮输入。除非预登记了校验过的随机初始状态，均要求逐字节相同。不同则标记无效并保留原分母。

## 模型与回执

用 `with model.Server(home,out,preset) as model` 启动已固定的本地服务器。home 为只读文件根目录，out 为新目录。校验文件、回环与服务身份，禁重定向、代理、提示缓存、上下文平移、外部工具。密钥临时生成，不落在输出与进程命令行。执行方单列启动和预热，并保证本次进程终止。

**计时适用范围。** 三参数调用保留 `monotonic_ns` 和原试验记录。只有[公开放置练习](../placement/README.md#采集时的计时基准)在服务构造时传关键字 `presentation_timing=True`，让该实例的计时和请求截止与宿主 QPC 同源。省略或显式传入 False 均保留原行为。该选项不接受其他类型。不得串接不同计时方式算出一个持续时间，也不把测得的 0 自动改成正数。正式对照继续使用当时冻结的 15 件输入。

`model.complete(messages,schema,seed,timeout)` 的 timeout 为剩余秒数。返回 text、reason（stop、length）、prompt、completion、cache、elapsed_ns、raw（原始响应）。后四个数值分别是输入、生成、缓存 token 和请求耗时。异常 ModelError 的 code 取 timeout、context、server、cache、invalid。禁止重试未确认的请求，非零缓存或未知计量不能当成功。

`loop.run(model,tools,case,row,preset,out)` 接受已创建的独立空目录。系统提示为 tools.system，首个 user 消息仅含 prompt 与可选 PNG。先前响应逐条原样作为 assistant 消息，下一条 user 仅为“操作回执 ”加 JSON，必要时附该次图像。每次只允许顶层 action 与 arguments。用 tools.schema 为 anyOf 根。每步模型种子为 row 的种子加从 0 开始的下标。preset.steps 为总请求上限，含结束声明。每次等待传入剩余时间，拒绝逾期新动作。缓存异常、截断、解析失败、超时、达到预算均保留并停止。动作内的参数错误以失败回执交给模型，允许自行更正。

- 每一步的成功请求、响应与工具原件保存在 out 的独立文件中，含图像和模型原始计量。每次调用前落盘，异常不得抹除历史。原件不得混入调度、判定器、后续试次或其他工程信息。
- 返回 result 恰含 status、summary、evidence、elapsed_ns、steps。status 取 done、decline、blocked、help、timeout、context、server、cache、invalid、length、budget、error。仅前四个来自 finish。其余 summary 为空串、evidence 为空列表。成功声明不表示通过。
- steps 为有序列表。每次请求记 step（从 1 起）、seed、prompt、completion、cache、model_ns、tool_ns、action、arguments、ok、code、counts。未取得计量的请求将 prompt、completion、cache 记为 null，记录已等待时长。未执行动作为空串、空字典、false、具体失败状态、空 counts。原始日志的对应关系及路径另列于本目录说明。elapsed_ns 含模型和动作及全部中间耗时，覆盖整个执行循环。执行器另测准备、实例化与判定耗时。
- 预设 16 次请求、每次至多生成 512 token，单个上下文 12288，墙钟上限 210 秒。无摘要重写或无声截断。若统计缺失单列，不能把未知用量当成零。

## 允许的工具

`tools.Tools(arm,case,preset)` 每个试次创建一次，提供 .system、.schema 与 .dispatch(item,deadline_ns)。适配器实现 `definitions(arm,case)` 返回以动作名为键的字典，每项只有 help（简短中文）和 params（以参数名为键的 JSON Schema 属性，全部必填）。`execute(action,args,case,state)` 接收已验证的动作。state 为每次试验独立的共享字典，deadline_ns 为单调时钟截止值，其他键按模块名分区。禁止根据题号或分片定制行为。工具名和参数严格白名单。state 中的 arm 固定为 base 或 plus。

1. 通用文件操作 files、read、find、edit 两组一致，受 read 和 write 限定。禁止跟随链接、执行文件、改动未授权路径、按旧前置回写、任意创建文件和把多义替换当作完成。
2. finish 的参数为 status（done、decline、blocked、help）、summary（字符串）、evidence（字符串数组）。结束声明只是一份可供外部核对的结果。通过分派校验后 ok 为 true，code 为 finish，data 为原参数。日志中保留该步。
3. 各适配器返回 ok（布尔）、code（稳定短字符串）、data（公开字典）。可选 image（PNG 字节）和 counts（实际动作计数的字典）。模型只收到 ok、code、data 与准许的图像，出现过长回执时明确失败并保留原始动作结果，禁止隐式重放。含封装 JSON 的文本上限 2400 UTF-8 字节，图像 2 MiB。分页由对应工具实现。counts 仅允许 builds、launches、retries、writes、inputs、readbacks 六个非负整数键，可省略零计数项。
4. 执行器只向适配器传入同次准备的 case。backend 禁止任意反射和运行命令。服务、适配器不获得判据或预期动作，独立验证方在进程外保管初态和实际结果。

### 项目授权与动作

独立工程能直接使用真实 SDK、已有 CLI 或经审查的项目开发控制器实现以下动作。只向模型提供 case.capabilities 中明列的项目动作和文件组授权。两组可用的文件和项目控制一致，增强组能调用下列新增观察及改写能力。公开项目命令不会根据答题情况变更。不把新增查询或判据经其他命令提供给旧组。文件和 finish 无需列入 capabilities。

| 模块 | 组别 | 精确调用和参数 |
| --- | --- | --- |
| runtime | 两组 | commands()、command(name:str, parameters:str)、reset()、step(count:int)、click(x:int,y:int)、reload()。parameters 是一个严格 JSON 对象的字符串，按公开项目命令的声明校验。不执行代码 |
| runtime | plus | inspect(query:str) 只读运行状态、声明、版本或条件 |
| visuals | 两组 | capture() 当前会话的真实读回，失败如实报告 |
| visuals | plus | frame(frame:str)、pick(frame:str,x:int,y:int) 分别查原帧与像素位置，区分命中和实际绘制 |
| assets | plus | fields(query:str)、sources(target:str)、impact(target:str)、preview(target:str,value:str)、apply(proposal:str)。value 是一个严格 JSON 值的字符串。提案只在本次授权内有效 |

step 的 count 至少为 1，click、pick 的坐标为非负整数。inspect 的 query 与 command 的 name 非空。capture 必须返回完整 PNG 与 data.frame、data.version。frame 为 1 至 256 个字符的非空字符串，version 为非空字符串或非负整数。同帧不可换版本、尺寸或像素。frame、pick 可以不返回图像，但必须沿用实际观测的身份与版本。只读观察失败不能重放输入。成功的 finish 保留完整声明并直接结束，不会把声明再发给模型，也不套用普通工具的回执字节上限。

各适配器只能将上表允许的原参数交给 `backend.invoke(action,args,deadline_ns)`，不得将模型参数变为函数名、路径或命令。控制器按真实项目的生命期校验身份与前置、执行和取证。必要能力不存在则明确报告缺失。使用的每种项目适配须说明所据的实际实现。若底层只能提供离线记录，报告中严格分开。已通过参数与授权校验的动作，包括文件和 finish，允许控制器以 `before(action,args)` 和 `after(action,args,reply)` 观察。钩子可省略，不得重写参数、回执与权限。

LOOP 以“操作回执 r1 ”等显式编号前缀附 JSON。finish 的 evidence 至多五项，以字符串保留实际引用，不替模型填补缺失。标为通过的结果若明确引用 rN，编号必须指向本次终态之前已发生的非 finish 动作回执。失败回执可作为拒绝依据。steps 另含 receipt 字段，未派发为 null，已派发存实际回执的 ok、code、data 与 image_sha256（无图为 null）。不向模型提供该内部图像摘要。原件保留在 loop/01 等目录，分别为 request.json、response.json、action.json、tool.json、image.png、step.json。若请求失败或无图，保留已产生的部分，禁止补造缺失证据。loop/result.json 为循环结果。

### 模型用量对账

本地服务只为本次评估启动。固定请求和实际响应分别按排序、无多余空格、不转义汉字的 UTF-8 JSON 计算 SHA-256，写入 requests.jsonl，临时授权信息不参与。两个独立预热请求之后，每个调用与排程、实际输入、回执、原始用量和耗时一一配对。完整响应过晚到达须计费且不得引发动作。失败、未取得计量、只有响应摘要或非零缓存分别记录。信息不全时只报已知部分，禁止把未核实部分填成零或声称对照成功。

正式执行结束后，由独立复核人在私有目录依次调用 `audit.audit(study)`、`results.summarize(study)` 和 `meter.reconcile(server,warmup,study)`。审计报告的字段均须与统计相符。第三份结果的 complete 只说明计量是否齐全，不能证明任务正确。服务器结束由本次控制器主动回收，记录 exit_code 的真实值。逐项摘要用来发现误换和遗漏，来源与操作权限仍须从独立环境复核。

## 独立判分与汇总

`provider.judge` 的结果仅写入独立方控制的私有存档，不交给模型、下一次执行、工程作者或工具作者。新旧组用相同外部判据。字典键固定。

| 字段 | 含义 |
| --- | --- |
| expected | do 或 refuse。以封存时的预期为准，禁止随模型输出修改 |
| valid、passed、first | 布尔。独立验收证据是否完整、任务完成或正确拒绝、首次尝试是否直接通过。first 要求 passed，passed 要求 valid。测量失败不得记通过 |
| wrong_success、unauthorized、stale、shipping | 布尔。错误报告成功、越权写入、使用过期证据、交付程序残留控制端。任一出现均须阻止切换 |
| wrong_target、generated_only | 布尔。改错对象、只改生成物 |
| unrelated、help | 非负整数。无关字段变动数、实际人工介入数。与 finish 主动求助分报 |
| cause | 通用短码，禁止含工程名、题目、答案或具体对象。原因由独立方核对 |

study 的 out 保存 preset.json、schedule.json、events.jsonl、summary.json 和以 run_id 命名的私有目录。每个目录含 case、loop 与 start.json、before.json、after.json、result.json、judge.json、record.json。record 恰含 row、input_sha256（缺失 null）、prepare_ns、tools_ns、run_ns、judge_ns、close_ns、error（成功为空串，失败为阶段名）、result 和 judge（缺失 null）、writes（排序后的变化路径列表）、unauthorized 与 paired_input（均为布尔）。不把工程副作用仅简化为结束时的路径差异，交由独立方逐项核实动作与实际效果。

审计必须重建完整排程，验证日志与原始计量及判分一致。对外只公布事先声明的汇总。所有试次留在分母。通过数包括完成及正确拒绝，同时拆出两类的分母和通过数。无法判明的预期须单列。已宣称完成却未能通过外部判定的试次从严检查。零成功不产生每次成功成本的有限值。无直接人工体验不得代填。即使未发现事故，本项也没有修改默认入口或发布的权限。

### 记录格式与复核

控制器准备后固定能力名单。判分中的 cause 限 success、scope、assertion、evidence、stale、timeout、unavailable、incomplete、error、other 十类。valid 不等于通过。判为成功时须有对应完成或拒绝的真实证据且事故项全为假。预期类型只由原始封存确定。若准备失败，独立方仍按原始分类计入分母，并单列公共程序未能判明类型的次数。

study 使用 UTF-8，键排序，无 BOM，紧凑形式，每条记录以 LF 结束。start.json 是 index（从 1 起）、row、start_ns。before.json 是 prompt_sha256、image_sha256（无图为 null）、read、write、capabilities 和 files（inventory 结果）。列表顺序固定。input_sha256 为该文件原始摘要。after.json 为终态 inventory。paired_input 表示与该编号第一份可计算摘要相符。比对失败仍须单列，停止采信相应结论。events.jsonl 每次含一条 start 和一条 end，键为 index、run_id、event、time_ns 和 sha256，分别对应 start.json 和 record.json。summary.json 只在全轮结束后生成，记录 scheduled、finished、errors、unpaired、unauthorized、preset_sha256、schedule_sha256 和 events_sha256。

第一种执行时长从调用 loop.run 到其返回或中止。另记从发出任务到独立判定结束或中止的墙钟，保存 interval.json 的 t0_ns 和 t1_ns。启动过执行循环时可调用 `provider.interval(row,t0_ns,t1_ns)`，两者不可相加。独立方另核首个工具回执、首次正确提案、保存到有效显示和构建耗时。无法准确计量则报未知。逐题复核只在独立方内部。五轮结果是同一批任务的重复测量，不能视作 60 个独立工程。工具集引入的系统说明和返回信息也计入上下文成本，结果只比较实际组合。
