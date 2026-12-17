# 二维核心内存压力与恢复

保留 S1 资产、S2 存档、S3 场景、S4 二维特效与 S7 跨系统 120 轮故障注入。S7 在场景中更新角色并检查变换，跨世界重建恢复存档，回收后检查四个分域。保留独立线性内存上限探针。

原 S5、S6 随对应模块移出，S7 保留编号。当前汇总分母为五项，旧七项记录不用于本轮判断。

## 本轮检查

2026-12-15 在 Windows x64 使用 MinGW GCC 15.1.0。独立工程 CMake 配置通过，验证脚本的自有源码 STL 检查通过。单独编译当前用例，复用仓外已有的二维核心静态库运行。进程退出 0，用例报告如下。

```text
STRESS_WASM_OOM_SUMMARY scenarios=5 checks=1247 failures=0 injected=159 recoveries=15 leaks=0 digest=218d4d7090969040
```

仓外目录 `C:/AA/.temp/NovaEngine/2d-harness-d1b3mmis/` 保留了编译命令、配置日志、程序输出和变更前副本。该检查未完整重建引擎，未复测 WASM、检测器或真机。使用下列命令独立重建并验证双端。

```powershell
python -B tests/stress_wasm_oom/verify.py
```
