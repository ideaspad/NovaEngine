# Android 同进程五轮恢复复核

SPEC-010 的独立补充检查，适用于 `nova.supplement.android.repeat5.v1` 格式的直装 APK 记录。程序只读取本地文件，不连接 ADB。保留外部采集器和原始报告，使用独立冻结的 SHA-256、设备序列号及端口核对来源。哈希只能证明材料一致，采集过程和设备归属仍需独立复核。

从仓库根运行。以下参数依次提供包目录、包内 `receipt.json` 摘要、原报告和日志及各自摘要。外部来源三项按 `repeat5.py`、采集时的 `repeat_verify.py`、`before.json` 顺序提供摘要，无需加载或运行这些文件。Vulkan 使用采集时的 `1.1`、`1.3` 或 `auto`，GLES3 用 `auto`。输出必须是新文件。

```sh
python -B tests/library/platform/android/repeat/verify_repeat.py \
  --package "$package" --pin "$receipt_sha" \
  --report "$report" --report-pin "$report_sha" --log "$log" --log-pin "$log_sha" \
  --collector-pin "$collector_sha" --collector-audit-pin "$original_verifier_sha" --baseline-pin "$baseline_sha" \
  --serial "$serial" --adb-port "$port" --expected-vulkan-tier "$tier" --out "$new_audit"
```

核验覆盖单一进程、输入取消和旋转、五次失窗与恢复、每轮保留内容和挂载、恢复后实际触摸及回执、反色读回、最终退出和清理。Vulkan 逐一检查启动及五次恢复的能力记录。输出分别列出外部来源 `collectorSources` 和本次核验程序 `verifierSha256`。复核通过返回 0，失败返回非零。该补充记录不能填入要求第二次冷启动的正式矩阵，也不能单独签收 N01 或发行。

成功报告不得包含主机失败、日志滚动、末次读取失败或触摸超时等诊断。每轮 HOME 必须在原始日志的失窗或同代暂停状态行末截止。允许同一读取中出现多条旧窗口暂停状态，新图形协商、能力记录和新目标状态必须位于恢复操作之后。

仅运行合成数据测试可执行以下命令。

```sh
python -B -m unittest discover -s tests/library/platform/android -p test_verify_repeat.py -v
```
