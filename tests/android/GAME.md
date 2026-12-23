# Android 游戏包验证

从同一工程分别导出 android/GLES3 与 android/Vulkan。每个导出目录和对应的原生生成目录均须来自同一次签名构建。这里使用 arm64-v8a、最低 API 29、目标和编译 API 34。独立开发探针仍由 build_apk.py 和 verify.py 验证。

## 主机

构建需要 JDK 17、Gradle 8.7、AGP 8.5.2、NDK 28.2.13676358、Build Tools 34.0.0、bundletool 1.17.2、CMake 和 Ninja。设置 JAVA_HOME、GRADLE_HOME、ANDROID_HOME、ANDROID_NDK_HOME。NOVA_ANDROID_MAVEN_REPO 指向预置依赖仓库，NOVA_ANDROID_VERIFICATION 指向经过独立审核的 Gradle verification-metadata.xml，NOVA_ANDROID_BUNDLETOOL 指向可执行 JAR。宿主提供可信 Ed25519 公钥和单独的 Android 签名密钥。签名工具从 NOVA_ANDROID_STORE_PASSWORD、NOVA_ANDROID_KEY_PASSWORD 读取密码，Gradle 不继承这两个变量。使用隔离的临时目录、Gradle 缓存和仓外新输出目录。

下例中的变量由构建环境提供。GLES3 可以省略 VMA 参数。打包阶段使用前一步生成的 native_build.json 复核原生制品。启用工具链锁或使用官方 Spine 时必须通过 --native-build 传入该回执。

~~~powershell
python -B -m unittest discover -s tests/android -p "test_*.py"
python -B tools/project_builder/build_native.py --package $export --native-package-dir $generated --trusted-public-key $publicHex --output $build --dascript $env:DASCRIPT_DIR --rmlui $env:RMLUI_SOURCE_DIR --ndk $env:ANDROID_NDK_HOME --vma $env:NOVA_VMA_INCLUDE
$native = Get-Content "$build/native_build.json" -Raw | ConvertFrom-Json
python -B shells/android/package_game.py --export $export --native-package $generated --trusted-public-key $publicHex --backend $native.backend --shell "$build/$($native.binary)" --native-build "$build/native_build.json" --keystore $store --alias $keyAlias --output $packages
~~~

检查 audit.json 和 commands.log。直接 APK、AAB、由 AAB 生成的 universal.apk 都须含相同的原生库，APK 证书须与签名密钥匹配。开发签名仅用于本地诊断。发布授权和设备验收单独记录。

## 真机

仅在已授权的专用测试机、解锁状态且包名未被占用时执行。脚本限定指定序列号，禁止覆盖安装。成功安装后会核对 APK 摘要，启动游戏，只读 NovaGame 标签，结束时核对设备上仍是本次安装的 APK 才卸载。截图需要单独指定 --capture 且确保没有通知或其他覆盖层。

~~~powershell
python -B tests/android/game_smoke.py --adb "$env:ANDROID_HOME/platform-tools/adb.exe" --serial $serial --apk "$packages/game.apk" --output $cold
python -B tests/android/game_smoke.py --adb "$env:ANDROID_HOME/platform-tools/adb.exe" --serial $serial --apk "$packages/universal.apk" --output $derived
~~~

对已知 Vulkan 加载器低于 1.1 的设备，使用 --expect-old-vulkan-loader 仅判定指定后端被明确拒绝且没有呈现帧。1.1 及以上使用正向呈现检查，基础与增强路径分别留证。冷启动检查只验证窗口、包标识和首次呈现，画面正确性、实际交互、恢复和长稳需要独立证据。

需要验证触摸时，先从同一设备当前分辨率下的游戏截图确认目标，重复传入 --tap X Y。脚本逐次检查锁屏、前台游戏窗口、输入法遮挡和坐标范围。配合 --capture 可保存触摸后的游戏截图，逐张核对实际界面变化。命令返回成功本身不能证明交互正确。
