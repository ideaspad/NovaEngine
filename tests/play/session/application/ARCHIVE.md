# 在新目录核对原始业务查询

[现场取证](../results/run.py)和[原地命令](README.md)需要同一开发副本及其文件身份。正式档搬迁后，旧的 sourceRevision 不再指向当前工程。只读复核器保留原会话归属，单独核实接收方目录中的签发清单、业务模块、宿主依赖、场景内容、贴图摘要和版本。它从归档采集中再算每条业务结论和分段证据，不启动游戏，不打开控制通道，也不修改安装或原证据。

准备 Windows x64、Python 3.11+、同版 Agent 安装和各自完整解压的开发档。将现场的 report.json 与其中每条查询目录的 capture.json、request.json、response.json 一并保留。两个摘要分别由工具发布方和原始核验方交接。单作报告只传对应的一次 `--app`。

每条查询的 witnessPin 由独立核验者写入外部摘要已固定的 report.json。没有这项输入时保留显式 null。复核器逐条读取该输入，核实原件、对应命令和完整帧区间，不从片段、请求或响应中提取可信见证。旧版没有独立见证的报告仅保留为历史资料，不作为本版本的业务验收依据。

~~~powershell
python -I -B -S -X utf8 tests/play/session/application/review.py --run $run --pin $reportPin --agent $agent --install-pin $installPin --app $fall --app $port
~~~

将命令中的 review.py 换为 [bundle.py](bundle.py)，增加 `--out $newZip`，可生成仅含复核器、说明、参考结果、原始报告及三份逐条查询文件的便携档。打包前后各复核一次。输出应放在仓库、原始记录、工具和游戏安装之外的独立目录。

输出中的 archived 表示复算历史记录，hostBound、captureEligible、replay 均为 false。复核器检查原件与固定摘要，原始 sourceRevision 只参与历史记录中的关联。重新启动、重新授权和实时选择均须由新安装另行发起。此项不替代原地 USN 复验、账本和图像独立核实，也不代表另一台设备已运行游戏。
