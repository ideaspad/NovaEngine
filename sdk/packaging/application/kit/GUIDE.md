# Windows 应用 SDK

在一台 Windows x64 电脑上，将完整的 `NovaApplicationSDK/` 解压到干净目录。指向它的环境变量和全局安装都不是必要条件。先取得独立交接的 SDK 清单摘要，并使用已信任的工具核对压缩包摘要。需要 Python 3.11 或更高版本、x64 .NET SDK 10.0.405 和对应的 Windows 系统运行库。运行游戏另需 D3D12、可用的 x64 Visual C++ 运行库及图形桌面。解压本身不会安装系统组件。

## 先核对，再构建

在 SDK 根目录打开 PowerShell。以下命令使用交接时给出的清单 SHA-256。校验器会清点两个工具集、桌面入口、编译声明、独立的原生渲染库、随包的 .NET 10.0.16 和许可。它不需要网络、源码树、设备或签发密钥。

~~~powershell
$pin = '<交接时的 application-sdk.json SHA-256>'
python -I -B -S -X utf8 kit/verify.py --sdk-pin $pin
if ($LASTEXITCODE) { throw 'SDK verification failed' }
python -I -B -S -X utf8 build/application.py --help
~~~

通过后按[构建说明](build/README.md)选择游戏工程、档位、工具链、签发输入和全新的输出目录。每份游戏可独立开发和构建。保持 SDK 只读，不把项目副本、临时目录或签发文件放在安装目录下。

| 位置 | 内容 |
| --- | --- |
| `NovaSDK/` 和 `RuntimeSDK/` | 原生基础工具与托管场景工具，各自保留独立清单 |
| `source/`、`content/`、`build/` | 核对单一工程，生成项目程序集和内容，装配应用 |
| `host/` 和 `signing/` | 桌面入口、开发桥及本地试验签发工具的源码。私钥由项目在仓外管理 |
| `native/preview/` 和 `native/pack/` | 开发档从源图绘制，玩家档只挂发行内容。两者各有独立的绘制适配器 |
| `runtime/` 和 `licenses/` | 两档共用的应用本地运行时及分发许可，交付时一并保留 |

发现文件缺失、被替换或意外增加时，保留该目录和错误，在另一新目录中从同一份已核对的压缩包重装。不要跨安装复制单个 DLL。普通开发改值在游戏副本的可编辑目录进行。更新 C# 源码、公开声明、构建输入或 SDK 后要重新构建、签发并独立复验游戏。安装校验只覆盖工具及其输入身份，不能代替业务帧、设备验证或渠道审批。
