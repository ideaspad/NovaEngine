# PLEDIT-02 · 星港按钮的状态来源

[状态编辑工具](../../../../tools/asset_baker/nova_baker/state_edit.py)按声明字段号和有效的整数状态选择放置。[星港创作工程](../../../../games/authoring/Starport/)把 `state=0` 用作共享来源，`1` 表示中文地面，`2` 表示独立对照。角色不依赖数组顺序或显示名。下面的用例覆盖[编辑契约](../../../../specs/012-game/contracts/edit.md)中的源变更部分。界面边界、点击、语言切换和渲染须由游戏消费者另行验证。

## 运行

在 Windows 上选择支持 USN 和事务写入的仓外卷。将 `$env:TEMP` 与 `$env:TMP` 指向独立测试目录。用 `NOVA_EDIT_PORT_PROJECT` 指定 [project_types.py](../../../../tools/binding_generator/project_types.py) 为星港生成的 `project/` 目录，每个用例都会先复制一份。省略变量时，测试从同一场景和模板生成独立的测试类型表，便于单测，不能据此判定 C# 导出已经通过。

```powershell
python -I -B -S -X utf8 -m unittest discover -s tests/play/edit/port -p "test_*.py" -v
```

按步骤复测时，把 `$project` 指向上述生成工程的一份可写副本。测试驱动 [operate.py](operate.py) 的动作只适用于这个固定用例。省略 `--dry-run` 和 `--approved` 时，选定动作会直接批准相应测试变更。产品调用方应向用户展示提案并显式核准对应摘要。

```powershell
$driver = 'tests/play/edit/port/operate.py'
python -I -B -S -X utf8 $driver --project $project --action inspect
python -I -B -S -X utf8 $driver --project $project --action widen
foreach ($action in 'split', 'widen', 'restore') {
    $plan = python -I -B -S -X utf8 $driver --project $project --action $action --dry-run | ConvertFrom-Json
    if ($LASTEXITCODE -ne 0) { throw $plan.error.message }
    python -I -B -S -X utf8 $driver --project $project --action $action --approved $plan.plan
    if ($LASTEXITCODE -ne 0) { throw "Failed $action" }
}
```

## 核对

| 操作 | 预期结果 | 写入范围 |
| --- | --- | --- |
| 查询 | 放置 16，宽度继承模板的 378 | 无 |
| 直接调宽 | 退出码 2，`shared_state` | 无 |
| 拆分 | 初次分配 18，仅覆盖状态，宽度仍为 378 | 场景与身份账同次提交 |
| 调宽 | 中文地面 420，共享和独立对照仍为 378 | 场景 |
| 恢复继承 | 仅删除宽度覆盖，场景与拆分后的字节一致 | 场景 |

撤销新增会追加 `retireLocal`。再次拆分应分配 19。模板的同值换版、角色重复、身份错配、数值越界、实时遮罩或共享实例的单局修改会使相应请求失败。当前拆分支持场景根下同一模板的直接放置。存在嵌套来源或共享放置已有覆盖时，须先明确覆盖的归属。
