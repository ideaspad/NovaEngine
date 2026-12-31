# 复核 SPEC-010 的发行样本与 Web 内部符号

这套预检为 [TASK-010-13](../../../specs/010-library/evidence/TASK-010-13.md) 提供可复查的静态结果。07 和 13 关闭前，14 保持 Planned。预检不执行应用，不记录签收，不授权发布或删除旧入口。

## 准备可信输入

在仓库根使用 Python 3.11+。固定当前源码版本，外部接收各项小写 SHA-256。将命令中的路径变量替换为真实文件或目录。保留输入原件及失败版本，输出写入新的仓外路径。

- `$desktop` 是 Windows 与 Web 八包 `matrix.json`，旁边为 `packages/`。两个 `$windowsRoot`、`$webRoot` 目录分别提供原始 `kit/`、`shipping-native/` 和 `shipping-managed/`。每个应用保留 `receipt.json`、`app/`、`src/` 及 `work/` 下回执所指链接图。
- Windows 根目录保留 `native-raw.json`、`managed-prov2.json` 和 `prov2.json`，由发行隔离检查与 Windows 运行库核验生成。Web 根目录保留两份 `native-raw.json`、`managed-raw.json` 和对应的部署文件。原始扫描报告按字节固定，搬迁时不要改写里面的旧路径。
- `$android` 是 [Android 构建矩阵](../platform/android/build_matrix.py) 生成的 `reports/android-matrix.json`。同级报告包括各档 `isolation-*.json` 与托管发行的 `runtime-*.json`，上层保留 `kit/`、`apps/` 和 `archives/`。`$winRuntimePin`、`$glesRuntimePin` 和 `$vkRuntimePin` 分别对应三个已经独立核验的运行库来源清单。
- `$link` 是[链接证据](../platform/web/check_link_evidence.py)的原始 JSON。用实际构建时的两个回执摘要重算。两份 Web 包来自同一 SDK、工具、源码与内容。部署 ZIP 不包含所有中间产物，无法仅凭部署 ZIP 还原编译输入或链接图。

```powershell
python -I -B -S tests/library/platform/web/check_link_evidence.py --native "$webRoot/shipping-native" $nativePin --managed "$webRoot/shipping-managed" $managedPin --out $link
python -I -B -S tests/library/audit/prepare_release_targets.py --desktop $desktop $desktopPin --android $android $androidPin --windows-root $windowsRoot --web-root $webRoot --web-link $link $linkPin --windows-runtime-pin $winRuntimePin --gles3-runtime-pin $glesRuntimePin --vulkan-runtime-pin $vkRuntimePin --out $review
```

[生成器](prepare_release_targets.py)重算部署归档成员、回执、输入文件、完整工具包、所选静态库、链接图和发行隔离结果，按目录解析 P/Q 两组已烘焙资源块并与矩阵核对。输出为 8 份逐目标报告、`manifest.json` 和 `audit.json`。本批缺 iOS 两档和各档独立验收，正常预期是返回 2。原始扫描错误或输入不一致返回 1。

## 独立重放 Web 两档

先用独立渠道接收的 `$manifestPin` 检查清单和 8 份报告。第二条命令可在搬迁后的输入树上运行。两个输出文件都必须尚不存在。

```powershell
$check = "tests/library/audit/check_release_bundle_manifest.py"
python -I -B -S $check --manifest "$review/manifest.json" --manifest-pin $manifestPin --out $standalone --quiet
python -I -B -S $check --manifest "$review/manifest.json" --manifest-pin $manifestPin --web-packages $webRoot $desktop $desktopPin $link $linkPin --out $replayed --quiet
```

未附包时检查器只接受真实导入和导出。当前 Web 原生应用公开三个入口，`NovaLangBind` 在内部绑定，托管应用的四项均在内部绑定。单独提交本批报告会得到两项 `MISSING_REQUIRED_SHIPPING_SYMBOLS`，返回 1。仅在显式重放时，[复核器](replay_web_symbols.py)从归档、部署的 Wasm 模块、LLD 链接图和来源文件重算两个报告。必须同时匹配定义、代码区间、引用对象、交付槽、入口、扫描结果与来源。内部 CODE 定义仅计入已链接符号，不能写入导出表。重扫时只允许原始扫描报告的诊断路径随目录迁移改变。

本批重放后为 `BLOCKED`，返回 2，零静态发现。8 份报告均保持 `deviceExecution=not_run`，另缺 iOS 平台的两份报告。桌面实测记录另列，不能凭这些静态报告推定签名、运行控制面隔离、移动浏览器实测、Android 或 iOS 真机覆盖、独立签收。历史负例另按[历史回归说明](HISTORICAL_INPUTS.md)复跑。
