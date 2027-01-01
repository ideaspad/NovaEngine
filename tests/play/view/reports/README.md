# 离线回看实机画面与操作

[表现契约](../../../../specs/012-game/contracts/view.md) · [场景循环](../../../../specs/012-game/contracts/loop.md) · [面向 Agent 的开发会话](../../../../specs/012-game/contracts/session.md)

[生成器](report.py)只读采集清单与原始 P6 文件。按清单中的游戏、运行、尺寸和状态浏览，可固定一帧跨视口对照。单击画面以原尺寸查看，在大图中用左右键切换 A、B。开发者和 Agent 可从同一条记录核对命中对象、字段来源和变更前后的值。

## 星潮与星港的 S3 精选

[精选适配器](show.py)读取已封存的窗口结果。在仓库根执行下列命令，将 `$root` 指向本轮验收根，将 `$page` 换成未使用的仓外文件名。

~~~powershell
$root = 'E:/run/desktop'
$page = 'E:/run/Showcase.html'
python -I -B -S -X utf8 tests/play/view/reports/show.py --roots $root --out $page
python -I -B -S -X utf8 tests/play/view/reports/test_show.py --roots $root --report $page
node tests/play/view/reports/check_viewer.cjs $page
~~~

根目录下应有 11 个场次目录，各含 `result.json`。星潮有两组 flight 和一组 source。星港有 source、port、text、list 各一组，plume 和 order 各两组。若同一批输入分组保管，在前两条命令的 `--roots` 后依次列出各根。缺项或重复会停止生成，失败中断的整批现场单独保留。

先看星潮的胜利，再用左侧目录回到机库、转场失败与恢复、暂停、重试和返回。星光使用固定测试回执。切到星港，在运行下拉框选「升空按钮与换肤」和对应的画布尺寸。点「查看关联帧」对照两种皮肤，也可以在目录中选中加宽前后的按钮。其他运行可查故意错序的标题和连续尾焰。两款游戏的 Agent 记录分别演示飞船调速和按钮改宽，可以复查原帧实例、源字段、修改和撤销。

适配器核对每步的设备回执，并复算每份窗口样本。详情中的鼠标坐标位于全幅画布，窗口坐标单列。缩放时依照原始采样间距和起点逐点核对 RGB。若新提交已在 GPU 完成、宿主暂缓更新窗口，检查新旧像素确有差异，保留窗口实际拍到的旧画面。选取的全幅读回另列，按原尺寸从 RGBA 提取 RGB，保留原 RGBA 摘要。

页面计数对应精选记录，同一步可以同时收录窗口实拍和全幅读回。生成器 JSON 的 `recorded` 另列全部步骤、设备读回、窗口采样、提交前拒绝和窗口暂缓更新次数。`inputs` 给出各场次清单摘要。[原件核对](test_show.py)重新读取 HTML 与输入，检查窗口 PPM 的原始字节、全幅 RGB 各通道、关联回执和 Agent 对象。展示文件只含项目相对位置，不依赖输入目录。

## 复跑

在仓库根用 Python 3.11 或更新版本执行。将两个输入改为实际清单，可继续追加。输出选仓外新文件。可在命令中加上 `--pins`，按输入顺序列出独立保管的各清单 SHA-256。

~~~powershell
python -I -B -S -X utf8 tests/play/view/reports/report.py --runs E:/run/flight/view.json E:/run/port/view.json --out E:/run/report.html
~~~

输出为单个 HTML，查看需要支持 `DecompressionStream` 的浏览器。页面直接解压 P6 原件，画布只补不透明的 alpha 通道，下载仍保留原文件头和 RGB 字节。每个输入文件都要重新验摘要，即使同一图已经嵌入。输出 JSON 包含各状态条数、去重后的原件数、清单摘要和网页摘要。输入异常返回退出码 2。

## 采集清单

每次运行提供一个 UTF-8 JSON，对应的 PPM 均放在同一目录。以下示意中的摘要须用真实文件摘要替换。

~~~json
{
  "game": "Starport",
  "title": "中文地面操作",
  "size": [432, 720],
  "focus": "retry",
  "frames": [
    {"name": "before", "title": "原布局", "file": "before.ppm", "screen": "<原图 SHA-256>"},
    {"name": "miss", "title": "显示失败", "status": "failed", "visible": "before"},
    {"name": "retry", "title": "重新提交", "file": "retry.ppm", "screen": "<重试图 SHA-256>", "compare": "before"}
  ]
}
~~~

| 字段 | 约定 |
| --- | --- |
| 顶层 | 必填 `game`、`frames`。可给 `title`、`profile`、`pid`、`note`、`facts`、`fields`、`focus`。同一游戏可交多份清单。`focus` 是优先打开的帧名，不改变原顺序。 |
| 帧 | `name` 在本清单内唯一。可给 `title`、`note`、`compare`。`compare` 引用同一清单内另一帧，生成对照入口。 |
| 尺寸 | `size` 为宽、高两个正整数，可放在顶层或每帧覆盖。以该条像素的实际尺寸填写。原尺寸读回和缩放窗口实拍分成两条，分别标尺寸和来源。 |
| 图像 | `file` 只允许同目录常规 PPM 文件名。`screen` 是含文件头的 SHA-256。格式为 `P6\n宽 高\n255\n` 后接逐行 RGB，每通道一字节。 |
| 事实与输入 | `facts` 或 `fields` 推荐用短中文标签和标量。可附 `mouse` 三元组（按下或松开的英文名、x、y）、`step`、`view`、`receipt`、`rejected`。 |
| Agent | 在 `agent` 中提供公开的来源、实例、代次、差异或操作回执。优先放便于阅读的短字段。展开后可核对完整观测和摘要，超出浏览器安全整数范围的标识按十进制字符串保留。 |

| `status` | 画面来源 |
| --- | --- |
| `presented`（默认） | 确认呈现的画面，须含 `file`、`screen`。 |
| `readback` | 仅取得 GPU 读回。须含相应 P6 和摘要，单独计数。 |
| `failed` 或 `rejected` | 展示失败或请求被拒。可附当时实拍，或用 `visible` 引用本清单内之前的已呈现帧。没有像素和引用就留空。引用仅作溯源，旧图不会计入本条采集。 |

清单只应包含可对接收者公开的观测。使用项目相对路径和源地址，避免本机绝对路径与凭据。程序会拒绝重复 JSON 字段、外部图片路径、链接文件、错配摘要和错误的旧帧引用。单个清单最多 16 MiB，合计最多 64 MiB、8192 条记录，压缩编码后的图片区最多 512 MiB。更大规模按采集批次拆分。

## 无窗口复核

~~~powershell
python -I -B -S -X utf8 -m unittest discover -s tests/play/view/reports -p "test_*.py" -v
node tests/play/view/reports/check_viewer.cjs E:/run/report.html
~~~

[格式测试](test_report.py)使用专门的字节夹具。装有 Node 时还会执行页面交互测试。[页面检查](check_viewer.cjs)核对本目录模板与脚本摘要，以替身控件逐帧校验画布、下载、筛选、联动与旧帧标识，不打开浏览器。实际排版另验。清单中的状态、业务结果与权限应由对应采集端独立核对，不能用报告生成成功代替验收。
