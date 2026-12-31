# 随仓测试游戏

这两款游戏使用同一套 NovaEngine LIB 和 C# SDK。拉取仓库即可拿到可编辑的游戏源码、两套主题的原始 PNG 和构建说明。日常修改直接在各游戏目录进行。

| 游戏 | 操作与测试重点 | 开发入口 |
| --- | --- | --- |
| [Starfall · 星潮](Starfall/README.md) | 横屏。驾驶飞船换道、射击、收集水晶，验证暂停、胜负、重开和特效 | [入口](Starfall/Game.cs) · [规则](Starfall/Simulation.cs) · [画面](Starfall/Flight.cs) · [界面](Starfall/Hud.cs) · [素材](Starfall/Assets/) |
| [STARPORT · 星港](Starport/README.md) | 竖屏。切换中英文，控制火箭升降，验证触摸、布局和喷焰 | [入口与交互](Starport/Game.cs) · [素材](Starport/Assets/) · [Android 构建](Starport/README.md#从现有-png-构建) |

## 检查新拉取的仓库

在仓库根目录使用 Python 3.11 或更高版本。以下命令用两款游戏的默认素材分别构建内容，在临时目录组装 C# 工程，并核对源文件、纹理和屏幕方向。无需手机或旧安装包。

```powershell
python -B tests/library/gameplay/test_game_inputs.py
```

## 编译和修改

- **星潮**　按 [Windows 开发指南](../docs/engineering/LIB_GAMEPLAY.md) 构建 SDK、打包并启动。改玩法后重做[源码组装](../tests/library/starfall/assemble.py)和编译。素材变化时先运行[内容脚本](../samples/library/cook_starfall.py)。
- **星港**　按[工程说明](Starport/README.md)生成 Android 内容和源码。平台导出沿用 [Android 宿主指南](../ci/library/android/README.md)。[内容脚本](../samples/library/cook_starport.py)和[源码组装](../tests/library/starport/assemble.py)仍使用原命令。

每款游戏的 `Assets/p` 和 `Assets/q` 各含 16 张 PNG，插槽顺序由对应内容脚本固定。请把组装输出交给平台构建器的 `--project` 参数。组装会带上 SDK、纹理表和方向标记，并排除制图工具、图片和说明文件。输出目录选在仓库之外，修改输出副本不会写回游戏源。

## 验收范围

两款游戏随 Git 维护，用于引擎回归，SDK 和默认工程不依赖它们。原始样例见 [R02 集成记录](../reports/library-integration-r02.md)，后续变更见 [R03 集成记录](../reports/library-integration-r03.md)。历史截图只覆盖当时的版本。独立作者、设备与发行验收仍按[产品验证规程](../docs/engineering/PRODUCTION_VALIDATION.md)分别记录。
