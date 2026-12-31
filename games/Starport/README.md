# STARPORT 星港

竖屏双语互动样例。点击左侧“中文”或“EN”切换语言。右侧 LAUNCH 或“升空”点火，LAND 或“降落”返回。空中仍可切换语言。两个操纵区中心为视口宽的 25% 和 75%，高的 85%。主玩法回归使用另一个样例 [Starfall](../Starfall/README.md)。

旧测试包为 org.novaengine.p129dockdev 和 org.novaengine.p129dockship。图像来自这两份自有 Nova 项目的运行时资源。两档 9 张图和 21 个字形切片一致。[新 C# 代码](Game.cs)按实机交互和位置重建。使用新的平滑升降曲线、悬浮与粒子参数，不依赖旧 APK 的托管程序集。旧版游戏区为 1080 × 2200，新版按可用全屏定位。

## 从现有 PNG 构建

[Assets](Assets/) 中的两套 PNG 随仓库提供。运行和构建不需要旧 APK。在项目根目录使用仓外全新目录。平台 SDK 使用无 Halo 配置，按 [Android 指南](../../ci/library/android/README.md)配置工具链与独立签名。

```powershell
$run = Join-Path $env:TEMP ("Starport-" + [guid]::NewGuid().ToString('N'))
python -B samples/library/cook_starport.py --target android --profile development --jobs 2 --out "$run/content"
python -B tests/library/starport/assemble.py --header "$run/content/project.h" --out "$run/game"
$pair = "$run/content/android/development"
$pins = Get-Content -Raw "$pair/pins.json" | ConvertFrom-Json
```

导出时使用游戏目录和对应档位的 p、q 两份交付及摘要。装配脚本提供 Game.Portrait.cs 标记，与横屏标记互斥。两套内容分别有 16 张图，15 号槽为无字备用按钮。该槽用于保持两套资源版本独立，游戏没有主题切换操作。

## 可选的来源校验

原测试包不随工程分发。持有原包时，可把原 APK 路径赋给 `$apk`，在同一终端执行以下检查。

```powershell
python -I -B -S tests/library/starport/extract.py --apk $apk --out "$run/original"
python -B samples/library/starport_art.py --art "$run/original/art" --verify
```

[提取工具](../../tests/library/starport/extract.py)只处理公开内容格式。[美术构建脚本](../../samples/library/starport_art.py)在构建时合成标题和按钮，所有字形来自游戏内的 alphabet。未在运行时加载外部字体。
