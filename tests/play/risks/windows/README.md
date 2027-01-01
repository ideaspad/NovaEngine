# Windows 冷启时保留已确认版本

[PLRISK-01](../../../../specs/012-game/work.md) · [确认与恢复](../../../../specs/012-game/contracts/recovery.md) · [分端排险](../../../../specs/012-game/contracts/targets.md)

先确认 B，再给 C 制造一次失败。若 C 的尝试记录确定未能写入，同一个启动进程必须复核并运行 B。直接运行随包 A 也算失败。这个 Windows x64 测试面向固定的最小 CoreCLR 宿主，使用独立积分规则。两款游戏的安装、画面、业务 A 封存和后续更新分别验收。

## 从空目录跑一轮

领取 Windows-host 和 Windows-CoreCLR，使用 Windows x64、Python 3.11+、.NET SDK 10.0.405、私有运行时 10.0.16 和同版离线 ILLink。命令从仓库根执行，工具路径可按本机调整。确认输出目录不存在。每次重建都使用仅驻留在签发进程中的新测试密钥。

~~~powershell
$test = 'tests/play/risks/windows'
$out = 'E:/NovaS4-Risk/新复核 01'
$net = 'C:/NovaRFFlowRun/private/dotnet.exe'
$linker = 'E:/NovaLanguageKit30/feed/Microsoft.NET.ILLink.Tasks.10.0.16.nupkg'
python -I -B -S -X utf8 "$test/run.py" --dotnet $net --linker $linker --out $out
(Get-FileHash -LiteralPath "$out/result.json" -Algorithm SHA256).Hash.ToLowerInvariant()
~~~

[驱动](run.py)复用 [RFBOOT 构建器](../../../refactor/startup/run.py)、[签发器](../../../../probes/refactor/startup/Publisher/Program.cs)、[校验器](../../../../probes/refactor/startup/Host/VerifiedPackage.cs)、[选择器](../../../../probes/refactor/startup/Recovery/ActivationStore.cs)和[业务帧](../../../../probes/refactor/startup/Recovery/GameSession.cs)。[测试入口](Program.cs)只观察各提交点，在本进程业务帧有效后提交健康回执。测试分数和故障命令只存在于测试环境。程序不连接真实账户。

| 测试规则 | 依次输入 9、10、11、12 分 | 创建与验证时间 |
| --- | --- | --- |
| A | 拒、允、允、允 | 随宿主安装，冻结摘要并在原进程运行 |
| B | 拒、拒、拒、允 | A 首帧后生成独立源码、编译并签发。暂存后原进程再验 A，冷启首次执行 B |
| C | 拒、拒、允、允 | 已确认 B 离线复验后生成。暂存期间 B 继续执行。四个中断点各用一份已确认 B 的原样副本 |
| C2 | 拒、拒、允、允 | 首次缺依赖失败与补齐后另制的修正版，模块和依赖均重编，分别复验修复与冷启 |

## 按首次分歧复查

| 场景 | 应观察到的事实 |
| --- | --- |
| 缺少依赖 | 暂存前缺失报 missing_dependency。补齐后可用。暂存后删除依赖报 candidate_changed，继续 B。工作目录的同名文件不得补入 |
| 无法创建尝试临时文件 | 在 attempt.next 位置建立目录使创建失败。拒绝 C，报告 attempt_write，同进程只执行 B |
| 无法替换选择记录 | 只读占用 selection.json。对照未提交的尝试文件和锁内读回的旧代。尝试和隔离均无法替换时，第一次执行 B，仍被占用时再启动继续 B。解除占用后隔离 C |
| 迟到确认 | 旧进程已执行 C，暂停在健康回执提交前。第二个进程在选择记录无法替换时先恢复 B。旧进程再确认必须报 stale_health |
| 强停 | 分别在尝试提交前、后及确认提交前强停，下次进程运行 B。确认提交后强停，下次进程运行 C。再破坏已确认 C 和 B，依次恢复 B 和 A |

同一已隔离的 C 必须拒绝重交。每个可重试的隔离场景继续确认 C2 并冷启复验。发布目录临时移出、宿主搜索路径仅含系统目录，按本地槽位执行。未断开整机网络。测试限于进程故障和确定的写入失败，不覆盖掉电、文件系统报告不确定提交、所有不可读状态、渠道准入或设备表现。

## 保留异常判断

共享 .NET 运行时保持完整，仅对 Host.dll 和 Binding.dll 做 ILLink 裁剪。[保留清单](roots.xml)覆盖选择记录与公开业务接口。若框架程序集在分析范围外，默认的 unusedtypechecks 优化在本例移除了文件异常判断。用同一份编译输出生成两份宿主，分别为它们绑定并签发同一规则。对照档能执行 A，但暂存缺依赖的 C 时只抛出 FileNotFoundException。此档是失败对照。对 Host 使用以下参数保留判断后，校验器返回约定的 missing_dependency，原 B 可用。

~~~text
--disable-opt unusedtypechecks Host
~~~

两次链接的日志分别保留 5 项 IL2026 和 1 项 IL2072，涉及选择记录的反射序列化、流式装载与运行时构造。这里只验证已列出的接口、模块与完整框架运行时。更改反射入口、公开字段、运行时或裁剪方式后需重跑。

## 单独重读一轮

复核时从交接人另取 result.json 的 SHA-256，将输出路径指向保留的原轮次。[离线检查器](audit.py)只读，不加载受测程序集。它核对运行时、安装文件、签发清单与业务模块的摘要，逐进程对照调用顺序、输入结果、磁盘状态和最终槽位，不代替宿主的实际验签与执行。不同轮次会有不同的公钥、宿主与签发材料。

~~~powershell
$pin = Read-Host '交接的 result.json SHA-256'
python -I -B -S -X utf8 "$test/audit.py" $out --pin $pin
$env:NOVA_PLRISK01_RUN = $out
$env:NOVA_PLRISK01_PIN = $pin
python -I -B -S -X utf8 -m unittest discover -s $test -p "test_*.py" -v
~~~

不设置上述环境变量时运行七个快速测试。带原始记录时再对十三种改动逐项拒绝，包括改回 A 的结果、伪造原进程、遗漏旧代、迟到确认成功和假装没有外部发布目录。所有改动仅作用于内存中的录制副本。结果中的 processes 只统计主要测试，control 另列两个对照进程。boots 统计实际输出业务帧的启动。首帧计时从测试入口初始化完毕后开始，工作集在业务帧采样，均不作整机性能验收。
