# TASK-005-02 · 本地 AI Probe 与离线盲测

2026-12-15，PRD-006 / FR-005-02 / TEST-005-02 / E08。父仓库基线 `339b0396f23a4b65b6634369a35c7524168d9f9b`。开始时 GameEngine 是未跟踪工作树，两个认领目录均不存在。改动限于 `engine/ai_probe/` 和 `tests/blind/`，由集成方决定根项目接入。

## 复现

在 GameEngine 下执行，三项命令退出码均为 0。

```powershell
python -B tests/blind/verify.py --output C:/AA/.temp/NovaEngine/TASK-005-02/ai-probe-20261215
python scripts/check_docs.py
python -B -m unittest discover -s scripts -p "test_*.py"
```

Windows x64 MinGW GCC 15.1.0、Emscripten 3.1.41 wasm32、Node 26.8.1、Python 3.11.0、CMake 3.27.0-rc4、Ninja 1.13.1。验证器把 CMake、编译缓存、头文件测试、映射、生成文档、逐轮原始数据和 PNG 写到上述输出目录。需要已验证的 M1 Wasm 解释器归档，默认读取 `C:/AA/.temp/NovaEngine/TASK-002-03/scripting-20261215/wasm-m1`，可用 `NOVA_DAS_WASM` 指定同布局镜像。脚本核验桥、完整解释器和 uriparser 三个 SHA-256。

两端自有翻译单元和两个独立头检查均用 `-std=c++20 -O2 -Wall -Wextra -Werror -fno-exceptions -fno-rtti -ffp-contract=off`。核心直接链接 `nova_scripting`、`nova_input`，复用 Scene、Foundation、Camera 和 Kernel。单独的 `nova_schema` 只链接 Reflection，避免 Scene 与 Reflection 的 EntityRef 定义冲突。四个原生 PE 的 objdump 导入均只有 KERNEL32.dll 和 msvcrt.dll。额外的 `nova_vm_probe` 复用 M1 私有 Wasm EH 桥，链接优化为 -O1，自有代码编译仍为 -O2。该组合程序包含第三方库。两个主程序、纯度程序、Shipping 拒绝和 schema 的归一化输出逐字一致。三种执行程序的七组测试与每个执行回合均检查 Foundation ActiveCount 和 ActiveBytes 归零。没有对第三方 VM 堆做独立泄漏检测。

## 逐项证据

| 编号 | Windows、Node 及额外 VM 验证 |
| --- | --- |
| PROBE-01 | 仅允许本地开发档，协商协议 1、能力、会话、世界、摘要和 tick。拒绝远程、版本错、越权、错误会话和旧代次。重置后槽位可复用，旧 EntityRef 失效。两端 Shipping 消费者编译不能实例化 LocalProbe，另有运行时拒绝及链接图检查。 |
| PROBE-02 | 按文件返回行、列、错误码与正文。错误参数类型在 4 行 39 列，错误 JSON 在 2 行 10 列。一次报告三个文件，拒绝 unsafe。有效和无效候选检查前后的实时 JSON 相同。 |
| PROBE-03 | 正式 Timeline 每秒 60 步，单次 1..600，拒绝 0、601 和不匹配的 dt。同种子复现指纹。实体销毁后第 5 步脚本调用失败，报告脚本错误与最后成功的第 4 步，指纹和独立四步一致。失败时间线重置前禁止发布半步快照。 |
| PROBE-04 | 固定字段顺序，64 位值用字符串。实际实体和观察字段、AABB、输入序号、实时布局与越界列表。删除节点后元素为空，实体提交销毁后列表为空，缺失 DOM、GPU 与时间统计为 null。 |
| PROBE-05 | 64 项队列，整批预检。第二项非法不执行第一项，纯模拟拒绝点击。虚拟按键和鼠标经 InputRouter，重复请求无二次作用，重置取消旧事件。 |
| PROBE-06 | 无读回提供者返回 UnsupportedPlatform。异步提交、待定、完成绑定任务号、帧号、提交 tick、设备代次。设备变化和重置均取消旧工作。Python 独立检查 PNG 块 CRC、zlib、尺寸、滤波和每帧全部 512 个 RGBA 像素。 |
| PROBE-07 | 只收 res://patch/ 下的 game.das、game.json、hud.rml 和 hud.rcss，最多 4 文件，每个 4096 字节。拒绝越界路径、存档、插件、超额、基线错和旧票据。受理后旧逻辑仍有效，边界提交不走步，保留得分 1，新倍率得 5，追加 JSON 配置后得 13。 |
| BLIND-01 | ClassDB 导出 api_schema.json，生成 packet/DAS_GAME_API.md，逐签名核对实际桥注册和参数、返回类型。3 个公开方法、1 个导出字段，私有标记字段未出现，3 个示例在锁定 VM 逐个编译执行。 |
| BLIND-02 | public/brief.md 和生成文档构成仅两文件的作者目录。独立进程读取该目录，参考脚本与隐藏断言留在 sealed/。正常泄漏 0，故意注入参考代码与隐藏标记检出两类问题，见 leakage.json。 |
| BLIND-03 | 预登记 5 组离线试验、7 次提交。参考解 6/6，单列。三种程序的归一化逐轮轨迹摘要和判定相同，完整保留失败、超时与人工标记。 |

## 离线结果与边界

真实脚本桥、原生和 Wasm 便携规则执行器均从种子 123 开始。第 1 步虚拟按键得 3，状态哈希 `0xea410109a319a36a`。边界切换后第 2 步鼠标命中 hit，累积得 8，哈希 `0x49edeac6d6d6772f`。布局版本 3 和 5。参考解第二帧 PNG SHA-256 为 `bdf69a7baf0a4e046704dabce1fcb911f1c6afc01045409f20aa71577edbb045`。

7 次提交依次为编译失败、一次无人工标记修复通过、仍用旧规则失败、静态标签失败、按钮裁剪失败、人工标记修复通过、模拟超时。总计通过预定断言 18/42。5 组的最终记录为无人工标记通过 1、辅助通过 1、未完成 3、基础设施阻塞 0。`plan.json`、`attempts.json` 与 `{native,wasm,vm}_rounds/` 下的 rounds.json、summary.json、seconds.json、原始日志和图片保留所有样本。文档检查通过 142 份，脚本单测 43/43。

本次覆盖单一计分玩法和单线程进程内控制泵，构造时由宿主提供会话标识与初始摘要。固定语法的 gen2 计分规则、RML 绑定、RCSS 偏移与 JSON 参数属于受限本地补丁契约。额外 VM 运行真实 daScript，未集成完整 RmlUi、任意玩法目录、网络或命令行服务。布局和像素来自测试提供者的离屏软件光栅化，尚未测 Vulkan 交换链、GPU 回读或物理设备。作者隔离是公开文件包和受控子进程，未提供操作系统沙箱。候选、人工标记和超时是预制回放，模型与 token 计数为 null，未执行云端模型、真实作者盲测或 tokenizer 预算评估。以上统计只验证工具链故障归因和分母保留。

