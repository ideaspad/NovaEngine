# N03 · NovaEngine 原生 iOS 修复与 iPhone 12 复验

2026-12-18 · 基线 main `8195e75d0c1358b0fc0a4e8aa0677f290837cad5` 加本地修改

[初验](ios-N03-8195e75.md)中五项构建和着色器缺陷已有通过的对照。以下区分开发包、带观测代码的诊断包和发行验收。所有设备结果均来自同一台 iPhone 12，iOS 17.4.1。使用 Xcode 27.2 (27B52)、iPhoneOS SDK 27.2 (24B8118)、CMake 3.31.10、Python 3.15.2、RmlUi 6.1。目标为 arm64、iOS 15.0、Metal 2.4、Release。原始记录均保存在本机仓外证据目录，下文以 T 表示该路径，以 D 表示其下的 device-fix 目录。

## 修复与对照

| 初验问题 | 修复与证据 |
| --- | --- |
| 最终链接找不到 DeviceBase 的类型信息 | Metal 与 RHI 统一编译选项。应用实际链接通过，覆盖原先只编静态库未触发的路径。 |
| 空归档、缺失 dSYM | 设置应用安装目录、保留静态库符号、明确 dSYM 输出。自动化归档检查 arm64、隐私清单、符号 UUID 和宿主、运行时、Metal 三个源文件。 |
| MSL 2.4 标准名错误 | 早期标准使用 ios-metal2.4，3.x 使用统一命名。以标准输入交给编译器，排除随机目录对 AIR 的影响。 |
| 链接默认指向 SDK 版本 | 编译和链接都指定最低系统。Quad、Mesh 两个程序的四个阶段均为 iPhoneOS 15。两次独立 Slang 构建和 Arena 得到同一 NVSH，SHA-256 为 `92d666595a024c45851d9a30b9ac7e4bfa0bcfd82e208ce501f79b571158f4d7`。 |
| 目标错配仍可装载 | 在编译、预热和运行时校验实际 MTLB 平台、系统和 MSL 版本。重算摘要后，仅真机 iOS 15 对照通过，模拟器 iOS 15 和真机 iOS 27 冒充 iOS 15 均被拒绝。见 T/metal-fix 的 wires.log、cpp.log、integrate.log。 |

宿主改为单窗口 UIScene，按屏幕实际像素更新视口、触控和安全区。首次显示和重建期间，等 Metal 命令完成且收到对应 drawable 显示回调才开放宿主输入并清零重试。预编辑失败取消旧状态，隐藏的 UIKit 输入框跟随 RmlUi 光标。真机唤起键盘时发现开发语言缺失，模板补充字符串 en，游戏语言仍由项目控制。脚本通用回归中，符号链接与目录联接分别检验对应的拒绝路径，并在用例退出时清理别名。

## 诊断批次

以下观测与故障注入只在仓外诊断构建使用。图片是 Metal drawable 在呈现前经 blit 取回的 BGRA 数据，按行距解码，无系统键盘、刘海或系统叠层。故障由测试代码注入，不能据此判断真实驱动重置时的行为。

| 批次与本机文件 | 实测 |
| --- | --- |
| D/launchAOTdiag.log、D/frameAOT | 仓外测试项目 NovaIosAot 使用真实静态 daScript Nano AOT、脚本和内嵌资产。第 75、330、515 帧依次显示点亮次数 0、1、0，图形由黄变蓝再恢复黄色。期间注入一次空 drawable，调用一次 didReceiveMemoryWarning，随后动作与重置均生效。 |
| D/launch6.log、D/frame6 | Arena 使用真实 RmlUi、CoreText、Metal 和测试模拟逻辑。回放经 Runtime2D 接口送入按下、抬起和两次双指取消，触发系统窗口方向变更。1170 × 2532 → 2532 × 1170 → 1170 × 2532，简体转繁体，得分 0 → 10 → 20。第 75、330、690 帧已回读核对。 |
| D/launch6.log | 第 101 次请求返回空 drawable 后继续。第 150 帧模拟异步提交错误，在 tick 154 第一次重建即得到显示回调，分数仍为 10。运行至第 292 次采样，最后记录的引擎帧号 17453。第 12 到 292 次采样中，引擎跟踪的堆活跃量为 6,862,014 字节，GPU 资源为 288,672 字节。此项仅反映短时引擎计数。 |
| D/launch5.log | 第 150 帧出错后连续让三次重建首帧失败，第 153 帧停止渲染。下一次独立启动成功。此批次使用较早的测试 HUD，仅用于验证重建上限。 |
| D/launchIme.log、D/launchImeRegion.log、D/frameIme | 真机聚焦 RmlUi 文本框，向 UIKit 依次发送 ni、128 字节标记文本、ni、你。超长更新被拒绝后 marked=0、textLength=0，重新提交后画面只有一个“你”。光标横坐标由 78.33 移到 95.67 点。补开发语言后在同一诊断应用上重签复测，警告消失。 |
| D/launch2.log、D/arena.trace、D/profile.txt | 早期开发包切回前台，同一进程 7198 收到恢复显示回调。Time Profiler 约 12 秒，匹配 1862 个 CPU 样本，仅作运行取证。 |

## 回归入口

使用 [iOS 说明](../shells/ios/README.md) 重建 Arena 和执行回放。Nano AOT 用例从仓库测试工程生成临时调用方，见 T/aot/generate2.py 与 D/aot-final.sh。使用有效的无点 gameId 和显式平台参数。开发包使用 Xcode 的 Apple Development 身份。AOT 只在本机归档命令覆盖签名设置。正式导出脚本仍要求批准的工具链锁、签名内容和发行描述文件。带签名包、脚本及安装日志可能涉及设备和签发标识，仅供本地复核。

~~~sh
python3 -B scripts/check_docs.py
python3 -B -m unittest discover -s scripts -p 'test_*.py'
RMLUI_SOURCE_DIR="$T/rmlui" python3 -B shells/ios/test_export_ios.py -v
source "$T/metal-fix/setup.sh"
python3 -B -m unittest discover -s tools/shader_compiler -p 'test_*.py'
python3 -B -m unittest discover -s tools/project_builder -p 'test_*.py'
~~~

文档、git diff --check 和 scripts 91/91 通过。iOS 12/12 含真实无签名 Xcode 归档，主机 Metal 契约 1/1、UI 18/18 通过。着色器测试 46 通过、1 个 Windows SDK 用例跳过，项目构建器 116 通过、2 个 Web 用例跳过。原生包与 Metal 检查共 242 项断言，失败 0 项。构建仍有第三方 RmlUi、daScript 的整数转换警告及部分空目标文件警告。

## 最终开发包

以下两个归档不含故障注入或帧回读。应用和 dSYM 的 arm64 UUID 一致，隐私清单存在，动态依赖均为系统库。使用 ditto 封装 Payload，解包后重新执行 codesign --verify --deep --strict 并与归档可执行文件逐字节比较，再以 devicectl 安装解包的应用。版本 1.0.0 (1)，开发描述文件有效至北京时间 2026-12-25 12:12:04。两包共用独立开发标识，互相覆盖。归档与包均在 D 下。

| 开发包与归档 | UUID 与 SHA-256 | 真机运行 |
| --- | --- | --- |
| NovaEngine-AOT-dev.ipa · aotFinal.xcarchive | `9942DBEB-D4C8-3DD9-8FA1-9EC8D68708A8` · `468d94636cd12316c57394d1d1c97d3543f59a12db4044ba096b84e13b56911b` | 卸载诊断应用后全新安装，进程 7230 在 tick 0 确认 1170 × 2532 首帧显示。见 launchAOTFinal.log。 |
| NovaEngine-QA-dev.ipa · qaFinal.xcarchive | `CDBD9E75-2D81-37B6-AE77-582A27BF13FF` · `f5bb258674969c1e98c01a825f989498f00b3de1ff8466e53a28148e8656fee1` | 进程 7234，首帧、横竖屏、简繁切换、双指取消与计分回放通过。第 23 次采样为 6 个角色、12 次绘制、8 条 UI 命令、20 分，无致命错误或设备丢失。见 launchFinal.log。 |

替换开发包或主动重新启动时，旧控制台会报告进程被终止。测试结束后移除本次安装的 XCUITest Runner，保留 Nova QA 并关闭自动回放重新启动。

## 结论与边界

**本次开发包真机回归通过，发行验收仍有缺口。** XCUITest 三次在启用系统自动化时超时，见 D/ui3.log。未完成真实手指、恢复后首触及系统键盘选词。以上中文测试借助 UIKit 标记文本接口。未覆盖 iOS 15 和 iOS 27 实机、真实系统内存压力或驱动重置、全部在途资源故障组合、四角颜色与裁剪的逐像素基准、温升及长稳。没有获得批准的发行工具链锁与签发输入，不能将开发签名 IPA 记为[完整 N03 放行](../docs/engineering/RENDERING_ACCEPTANCE.md)。
