# 在已展示的视口中选取一个字段

[PLTRACE-01 契约](../../../../specs/012-game/contracts/session.md) · [选择算法](../../../../tools/qa_cli/agent_pick.py) · [会话入口](../../../../tools/qa_cli/nova_agent.py) · [CPU 反例](test_agent_pick.py)

从仓库根用 Python 3.11+ 执行以下命令。单测构造原帧数据，验证几何、来源和拒绝条件。它不打开窗口，也不证明设备实际呈现过该帧。

```powershell
python -I -B -S -X utf8 -m unittest discover -s tests/play/session/pick -p "test*.py" -v
```

还可用[星潮双装入](../../loop/ownership/run.py)产出的 `result.json` 复核真实 C# 实例身份。将 `$receipt` 设为该记录的路径，`$pin` 使用出具记录时保存的 SHA-256 小写十六进制摘要。原记录没有展示帧，第一步必须拒绝选取。随后[对照脚本](check_ownership.py)在 CPU 上构造三个独立矩形，核对重排前后放置号 18 的两份装入、覆盖层和实例限定。几何只用于验证身份，不计入实机画面验收。

```powershell
python -I -B -S -X utf8 tests/play/session/pick/check_ownership.py --receipt $receipt --pin $pin
```

## 从同一观察查询

开发工具通过 [nova_agent.select](../../../../tools/qa_cli/nova_agent.py) 校验工程快照、会话身份、版本和声明。它调用 [agent_pick.select](../../../../tools/qa_cli/agent_pick.py) 在提交的原始帧中计算命中。视口与命令行都用屏幕坐标。以下示例假定该视口最后确认展示的是第 19 帧、第 31 次提交。

```json
{
  "viewport": "main",
  "frame": 19,
  "submission": 31,
  "point": [810, 1530]
}
```

观察中同一视口已确认的帧必须同时有 `submitted=true` 和 `presented=true`。较新的展示失败不会替换旧帧。拿到旧帧号、错提交号或同帧多份展示记录时，重新获取该视口的观察。只有提交、回读或离线工程时，无法依据它们选择屏幕目标。

响应中 `hitStack` 按输入检查顺序列出指针下的项目，`contributors` 按从上到下的顺序列出有可见贡献的绘制项。两者的 `order` 都从 1 起，对应原始画序。透明按钮仍可能拦截输入。遮住它的装饰即使允许指针穿透，也会减小它的可见贡献。

若多个条目重叠，先读 `candidates`。在同一请求中补入 `instance` 字符串可以限定运行对象，附带原有的七项 `address` 可以核对场景 GUID、放置链、节点、组件、类型 GUID、稳定字段号和字段名。实例条件不能绕过遮挡。选中项带 World、装入实例、对象代次、各来源层和运行值。两个场景装入实例可能共用同一个可写放置点，`shared` 包括当前实例及所有同源存活实例，即使另一份没有绘制。限定一个实例不能把共享源改动缩小到这一局。选择结果始终为 `writesAuthorized=false`。

## 视口适配

| 数据 | 约定 |
| --- | --- |
| `bounds`、`rect`、`clips` | 屏幕视口、绘制局部矩形、屏幕裁剪列表。每项用 `[x,y,width,height]`，包含左上边，排除右下边。先求所有裁剪的交集 |
| `transform` | `[a,b,c,d,tx,ty]` 将局部点映射到 `(a*x+c*y+tx, b*x+d*y+ty)`，选取时做逆变换。奇异矩阵无效 |
| `draws` | 从底向上排列。`instance` 和 `objectGeneration` 绑定到原帧的运行对象。无遮挡时后画的目标先接收输入 |
| `input` | `target` 是目标，`pass` 允许下层接收，`block` 阻挡，`unknown` 表示没有可确认的交互声明。动作文字可与所属控件共用来源 |
| `opacity`、`mask` | 不透明度取 0 至 1。可用 `{width,height,alpha}` 提供单通道、逐行、每像素 8 位的标准 Base64 蒙版。按局部矩形归一坐标采样，与不透明度相乘。省略蒙版表示均匀覆盖 |
| 混合 | 支持 `source-over`，贡献等于该点有效不透明度乘以上层剩余透过率。遇到未知混合时不推断其自身及下层的数值贡献 |

缺少来源、存活列表不完整、实例已失效、字段被运行时覆盖或目标未能唯一确定时，保留现有证据并返回 `refused`。无效身份、非有限坐标和格式错误由调用者按无效输入处理。
