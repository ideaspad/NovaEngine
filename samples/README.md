# 专项样例

要从一款完整的随仓工程开始开发，请打开 [《星潮》和《星港》](../games/README.md)，按[开发工具指南](../tools/README.md)查询或准备工程。下面的例子各自演示一项能力，按对应说明复跑。

| 想验证什么 | 入口与依赖 |
| --- | --- |
| 单资源包、撤销与关卡重置 | [Circuit 电池工坊](library/Circuit/README.md) 用[纹理表](library/CircuitArt/textures.json)和 [cook_game.py](library/cook_game.py) 构建。旧[基线检查](../tests/refactor/baseline/run.py)核对指定输入的文件名和摘要，试改时保留原件 |
| 同一工程切换两套规则 | [Orbit](library/Relay/README.md) 位于 `library/Relay/`，从菜单选择 Relay 或 Gate。[组装脚本](../tests/library/relay/assemble.py)复制《星潮》的两套主题，各替换[六张图](library/RelayArt/)。[内容脚本](library/cook_themes.py)仍按[星潮工程清单](../games/Starfall/nova.project.json)读取纹理槽位，复跑时请保留完整星潮工程 |
| JSON 改值、查看影响、独立复验 | [星辉商店](../tests/refactor/consumer/lab/README.md) 现位于测试树。在支持 F6 的开发体验包里，F5 只刷新右卡透明度并保留进度，F6 重读工程并在成功后重开。用[录制对照](../tests/refactor/consumer/reopen/README.md)核实影响范围 |

## 旧命令

[cook_starfall.py](library/cook_starfall.py) 和 [cook_starport.py](library/cook_starport.py) 保留按游戏准备内容的入口。历史脚本可继续配合 [星潮组装器](../tests/library/starfall/assemble.py) 或 [星港组装器](../tests/library/starport/assemble.py) 使用。新增双游戏开发流程统一通过 [nova_game.py](../tools/project_builder/nova_game.py) 读取工程清单。
