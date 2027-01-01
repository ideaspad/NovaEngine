# 构建和核对一个 Windows 应用

将 SDK 和自己的一款工程分开解压，保留原始摘要。下文命令从安装根执行，适用于 Windows x64、Python 3.11+ 和 .NET SDK 10.0.405。SDK 包含 .NET 10.0.16 私有运行时。签发步骤另需本用户持有的本地测试密钥文件。密钥保存在工程、SDK 和输出目录之外。

本入口接受具有 `Application/application.json` 和 `Application/Business.csproj` 的项目。原版项目和原安装的 `nova.py` 保持原用法。新入口先验证同一 SDK 及唯一源工程，按源清单复制到新路径。内容、宿主、业务和签发工具均在仓外离线构建。宿主的 `Nova.Project`、`Nova.Profile` 和 `Nova.Trust` 随编译确定。业务单独编译，随包 A 在收集完所有依赖、声明和初始内容后签发。交付只用最后生成的 ZIP，`work/` 留给本机构建者定位错误。

先在安装根设置工具路径和交付方给出的 SDK 摘要。以下示例使用一个新的本地签发目录。请将 `$dotnet` 设为 .NET 10 SDK 的绝对路径，将 `$signing` 设为仓外全新目录，并让它与工程和交付目录保持分离。

~~~powershell
$tool = "build/application.py"
$pin = (Get-FileHash -Algorithm SHA256 application-sdk.json).Hash.ToLowerInvariant()
# 在执行安装中的脚本前，先和交付方提供的 SDK 摘要核对。
python -I -B -S -X utf8 $tool --sdk-pin $pin --dotnet $dotnet --init-signer $signing
if ($LASTEXITCODE) {throw "Issuer initialization failed"}
$key = Join-Path $signing "issuer.bin"
~~~

`--init-signer` 用安装内的 `signing/Issuer.csproj` 在新目录离线构建签发程序，生成当前 Windows 用户的本地测试密钥并重读公钥。仅首次独立接收时运行。已有测试根时直接指定原 `$key`。工具拒绝在已有目录重建密钥。新密钥对应新的信任根，不能用于接续其他人签发的客户端。

分别用新路径作为 `$preview` 和 `$player`，一次构建一个档。

~~~powershell
python -I -B -S -X utf8 $tool --sdk-pin $pin --project $project --profile preview --dotnet $dotnet --signer $key --out $preview
if ($LASTEXITCODE) {throw "Preview build failed"}
python -I -B -S -X utf8 $tool --sdk-pin $pin --project $project --profile pack --dotnet $dotnet --signer $key --out $player
if ($LASTEXITCODE) {throw "Player build failed"}
~~~

`--project` 指向含原始 `nova.project.json` 的游戏根。`--dotnet` 指向 .NET SDK 的 `dotnet.exe`。`--signer` 指向签发工具预先初始化的本地测试密钥。每次 `--out` 须为新的独立目录。一次只选一个档。构建过程中修改 SDK 或输入会使结果失效，失败时保留构建日志。修复后换一个空路径重新构建。

成功时输出 JSON，`pin` 是 `build.json` 的 SHA-256，`manifestPin` 对应本次签发清单，`archive` 是 ZIP 的文件名、摘要、字节数和件数。把输出摘要与制品分开留存。用该次构建交回的 `pin` 重读 `build.json`，核对解包前的 `app/` 和 ZIP 里的每一件。

~~~powershell
python -I -B -S -X utf8 $tool --sdk-pin $pin --check $player --pin $playerBuildPin
~~~

核对命令不启动游戏，也不签发。它比较的是初始快照，开发者主动调整可变内容后应另存副本和观察记录。预览档用 `project/` 与 `art/` 直接读场景和图片，保留开发会话所需的原始创作回执。玩家档使用 `delivery/` 和挂载的图像包，不含创作回执。两档都可将各自 ZIP 完整解压到独立目录，通过游戏名对应的 EXE 启动。签发结果只用于本地试验，渠道发布、有效业务帧和已安装证据分别核对。
