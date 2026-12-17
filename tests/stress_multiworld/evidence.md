# 多世界乱序销毁与恢复

四个世界共用 WorldManager 和存档后端，交叉验证场景、动画、二维特效和存档。核对乱序销毁后存活世界继续推进 500 步、同槽重建的旧句柄拒绝、快照保留、存档取消及十二组有向跨世界操作。

旧版六系统的接触、混音和回调排空结果不计入当前四系统摘要。

## 本轮检查

2026-12-15 在 Windows x64 使用 MinGW GCC 15.1.0。独立工程 CMake 配置通过，验证脚本的自有源码 STL 检查通过。单独编译当前用例，复用仓外已有的二维核心静态库运行。动画使用新接口直接编译三个实现文件。进程退出 0，用例报告如下。

```text
NOVA_STRESS_MULTIWORLD_PASS checks=69574 failures=0 leaks=0 stale_rejected=2393 overall_sha256=c51f954bd358af1b4132d131a48ccb4c65a0a585e64f946c7f24abd7207c7404
```

仓外目录 `C:/AA/.temp/NovaEngine/2d-harness-d1b3mmis/` 保留了编译命令、配置日志、程序输出和变更前副本。该检查未完整重建引擎，未复测 WASM、检测器或真机。使用下列命令独立重建并验证双端。

```powershell
python -B tests/stress_multiworld/verify.py
```
