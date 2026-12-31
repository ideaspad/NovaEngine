# RFPORT-03-PREP · iOS 独立业务探针

[TEST-011-13](../../../../specs/011-refactor/spec.md) · [冷启动契约](../../../../specs/011-refactor/contracts/updates.md) · [设备矩阵](../../../../docs/architecture/target/platforms.md)

只验证隔离工程。正式模板、原 LBPORT-03 和 LBSHIP-02 的 NativeAOT 交接不变。LBSHIP-05 仅涵盖移动浏览器。主机执行、UIKit 引用编译、Apple 构建、真机与渠道五项分别判定。

## 主机复跑

在仓库根使用 Python 3.11+ 和 .NET SDK 11。每轮指定未创建的仓外输出目录。默认不需要联网或移动工作负载。

```powershell
python -B tests/refactor/targets/ios/run.py --out $out
$r = Get-Content -Raw -Encoding UTF8 "$out/result.json" | ConvertFrom-Json
python -B tests/refactor/targets/ios/check_receipts.py --family host --plan "$out/expected.json" $r.planPin --trace "$out/data/Documents/receipts.jsonl" $r.tracePin
python -B -m unittest discover -s tests/refactor/targets/ios -p "test_*.py" -v
```

单测会重新编译并执行，可用 `NOVA_RFPORT03_OUT` 指定另一个新目录保留结果。接收他方材料时，独立取得计划和原始回执的 SHA-256。上例从本次本地结果读取，只用于自查。

加做 UIKit 编译时，使用 [Microsoft.iOS.Ref.net11.0_27.2 的 27.2.11039 版本](https://www.nuget.org/packages/Microsoft.iOS.Ref.net11.0_27.2/27.2.11039)。在仓外核对 nupkg 的 SHA-256 为 `d6d05831fdd51d8eccf7eb6330a592b966b6ea65d582938cf87183dbdd77d919`，用 `dotnet nuget verify <包路径> --all` 验证微软作者签名和仓库签名后再解包。把 `ref/net11.0/Microsoft.iOS.dll` 的绝对路径传给 `run.py --ios-ref` 或单测环境变量 `NOVA_RFPORT03_REF`。脚本验证引用摘要，在独立 net11.0 项目编译同一份 UIKit 入口。该程序集不在桌面加载，不执行 Apple 链接、注册、裁剪或签名。

`build.log` 和 `stderr.log` 保存构建与错误。`events.jsonl` 记录源输入、冻结快照、签发先后、进程和受控终止。`expected.json` 绑定模块及目标。`result.json` 记录验证范围和摘要。每轮仅使用临时发布进程中的测试密钥，不导出私钥。

1. 以 `sdk/csharp/generate.py --platform ios --no-halo` 生成绑定。直接复用 RFBOOT-02 的 IRule、VerifiedPackage、ActivationStore 和 GameSession。先封存宿主、绑定、积分数据和签名 A。
2. 主机启动 A 后才复制并编译既有 B 夹具与独立 Eligibility 依赖。Trial 和 B 持有同一份业务 IL，版本与签名清单不同。Trial 专用于确认前停止。程序集依赖隔离不能用作不受信任代码的执行沙箱。
3. 五个进程依次观察 A、Trial、恢复的 A、确认 B、再启 B。主机在第二次启动强制终止进程，第三次后移走导入目录。得分 9、10、11、12 下 A 为拒、允、允、允，B 为拒、拒、拒、允。另查签名损坏、缺依赖、隔离版本重交、暂存后的旧实例及回执篡改。主机直接调用后台和恢复方法，未操作 UIKit 或切断物理网络。

## 受控 Mac 交接

按 [ADR-0031](../../../../docs/adr/0031-ios-metal-baseline.md) 选用 Apple Silicon、macOS 26.6+、Xcode 27+ 与相匹配的 iPhoneOS SDK、.NET 11 iOS 工作负载和已安装的离线运行时包。部署下限 iOS / iPadOS 15.0。先核对实际设备运行时版本，将 `IOS_RUNTIME` 设为对应的 11.0.x。工程采用 CoreCLR 复合 ReadyToRun 和内置解释器，保留动态代码支持。使用 `TrimMode=copy` 保留绑定与反射入口，未测发行裁剪。实际加载仍须实机确认。[微软解释器说明](https://learn.microsoft.com/en-us/dotnet/maui/macios/interpreter?view=net-maui-11.0) [裁剪与动态装载](https://learn.microsoft.com/en-us/dotnet/core/deploying/trimming/incompatibilities#dynamic-assembly-loading-and-execution)

```bash
python3 -B tests/refactor/targets/ios/run.py --mac --runtime "$IOS_RUNTIME" --out "$OUT"
```

如有单独的已批准应用标识，传入 `--bundle-id "$ID"`。离线包未随工作负载安装时，可以用 `--offline-feed "$LOCAL_PACKAGES"` 指定本地 NuGet 包目录。构建器使用独立的缓存和输出。

默认仅准备未签名应用与候选输入。脚本不会获取签名凭据、连接或安装到设备。需要实机验收时，另领 RFPORT-03，在已具备授权的受控环境中用全新输出加 `--wait-for-signature`。脚本在加入 A 之后暂停。按该环境的授权流程签署提示路径下的 Host.app，保持应用路径不变。在发布进程 30 分钟时限内输入 `verified`。脚本执行 `codesign --verify --strict --deep` 并复核绑定、基线和内容，封存后才编译签发 B。只核对签名结构，不判定分发资格。保留最终签包、安装记录与完整快照，不允许再修改宿主或重签。若工作负载无法生成可读 Host.dll 和 Binding.dll，或设备报告的 RID、运行时和实际程序集摘要不匹配，保留错误并停止该批。

## 预定真机步骤

分别使用已登记的物理 iPhone 和 iPad。按设备矩阵记录机型、系统构建号、采集渠道、签名安装与宿主摘要。保留原始日志和每次启动的计时、下载量、内存、帧耗。15、16 代设备另走兼容的受控分发与采集。两台设备各从干净的应用数据开始，单台五次之间严禁重装、换包或清空数据。

| 次序 | 操作 | 预期 |
| --- | --- | --- |
| 1 | 启动 A。经已授权的文件共享将本批 Candidates 整目录放入应用 Documents，点一次验证按钮，真正切入后台再恢复 | 两次拒绝后暂存 Trial，仍执行 A。看到 resumed 再结束进程 |
| 2 | 冷启，看到 held 后从外部终止进程 | Trial 已执行首帧，未确认 |
| 3 | 冷启，点一次验证按钮，切入后台再恢复 | 恢复 A，拒绝已隔离的 Trial，暂存 B。看到 resumed 再结束进程 |
| 4 | 移走 Documents/Candidates，完整启动后结束进程 | B 首帧成功并已确认 |
| 5 | 断网后重新启动 | B 无需重新尝试即可执行 |

保留 Documents/receipts.jsonl 原件，每台分开复核。将 `FAMILY` 设为 iPhone 或 iPad。计划摘要与日志摘要须独立交接。

```bash
python3 -B tests/refactor/targets/ios/check_receipts.py --family "$FAMILY" --plan "$OUT/expected.json" "$PLAN_PIN" --trace "$TRACE" "$TRACE_PIN"
```

`matched_offline_only` 只表明 14 条记录与计划一致。脚本无法证明真实设备、断网、现场终止、性能、解释器路径或渠道准入。RFPORT-03 仍须独立实机复核。未取得具体渠道许可时保持独立下发关闭，走获准的客户端升级途径。[Apple 审核指南 2.5.2](https://developer.apple.com/app-store/review/guidelines/#software-requirements) [开发者协议 3.3.1 B](https://developer.apple.com/support/terms/apple-developer-program-license-agreement/)
