# 从桌面 Web 实测移交同版移动站点

适用于 SPEC-010 的 TASK-010-13、LBSHIP-03 和 LBSHIP-05。将[桌面浏览器验证](../web/README.md)的完整四档结果与[移动浏览器验收](README.md)将要使用的站点做离线比对。工具不启动浏览器、站点或设备。

## 准备输入

- 从桌面运行的签收记录取得 `$summaryPin`，保留 `$desktop/summary.json`、各轮原始 JSON 和首访、复访截图。需四档标准全交互记录，启动专项、半透明诊断和失败批次会被拒绝。
- 从同一批制品的独立构建记录取得 `$matrixPin`。使用仅含 Web 四包的 `$frozen/matrix.json` 和同级 `packages/` 里的四份 ZIP。两项摘要均为小写 SHA-256，勿将现场重算的摘要当作签收输入。
- `$deploy` 下须有 `development-native`、`development-managed`、`shipping-native`、`shipping-managed`。每个子目录保留解包后的 `receipt.json` 和 `app/`，只部署 `app/`。可直接使用对应的原始构建目录布局。
- 使用 Python 3.11+、桌面复核所需的可信 Node 可执行文件 `$node` 和 PNGJS 包目录 `$pngjs`。保持桌面运行时的验证器源码和 Brotli 版本。报告 `$out` 应为独立仓外目录下的新文件。

## 只读回放和交接

在仓库根运行。

```powershell
python -B tests/library/platform/mobile_web/check_desktop_handoff.py `
  --summary "$desktop/summary.json" $summaryPin --matrix "$frozen/matrix.json" $matrixPin `
  --deploy-root $deploy --node $node --pngjs $pngjs --out $out
python -B tests/library/platform/mobile_web/test_desktop_handoff.py -v
```

[检查器](check_desktop_handoff.py)先核对四个 ZIP 全部成员、应用回执和工程身份，再按移动站点读取逻辑验证解包后的全部文件。桌面摘要只逐项记录使用的 WASM，其他部署文件也须通过矩阵的完整清单。最后调用 [verify.cjs](../web/verify.cjs) 复算原始网络、交互与截图记录。可在另一目录重复命令，将新输出的摘要与首轮留存值比对。错批、文件变化或桌面回放失败会返回非零。

退出 0 和 `MATCHED_OFFLINE_ONLY` 仅确认同一批制品与桌面实测相符。输出中 `deviceExecution=not_run`，`mobileGate` 使用零份会话输入，保留 `BLOCKED` 和 Android Chrome、iOS Safari 各四项缺测。真实设备仍按原流程独立验收。
