"""Generate one self-contained scene comparison page beside the inspection artifacts."""

from html import escape
from math import isfinite
from pathlib import Path
import re
from struct import unpack


_STAGES = {"original": "原有放置", "edited": "新增放置", "custom": "自定义覆盖"}
_LAYERS = {"default": "默认值", "field": "模板", "placement": "放置覆盖"}
_GAMES = {"Starfall": "星潮", "Starport": "星港"}

_STYLE = """
*{box-sizing:border-box}
body{margin:0;background:#f1f4f6;color:#15283a;font:15px/1.55 system-ui,"Microsoft YaHei",sans-serif}
main{max-width:1380px;margin:auto;padding:clamp(16px,3vw,40px);overflow-wrap:anywhere}
header,h2,.metric,figcaption{display:flex;align-items:center;justify-content:space-between;gap:8px;flex-wrap:wrap}
header{margin-bottom:20px}
h1,h2,p,figure,ol{margin:0}
h1{font-size:clamp(24px,3vw,32px);letter-spacing:-.03em}
h2{font-size:18px}
small,figcaption,.sub,summary{font-size:13px;color:#496074}
small{letter-spacing:.14em;font-weight:700}
code,b{font-variant-numeric:tabular-nums}
code{font:13px/1.5 ui-monospace,Consolas,monospace}
.mode{border:1px solid #becdd7;border-radius:24px;padding:5px 12px;font-size:13px}
.cards{display:grid;grid-template-columns:repeat(auto-fit,minmax(min(100%,325px),1fr));gap:16px}
article{--ink:#385770;min-width:0;background:white;padding:18px;border:1px solid #d7e0e6;
 border-top:4px solid var(--ink);border-radius:14px;box-shadow:0 3px 8px #15283a08}
.edited{--ink:#006f61}.custom{--ink:#6841aa}
h2,summary,.metric strong{color:var(--ink)}
.metric{margin:5px 0 10px}
.metric strong{font-size:32px;line-height:1.2}
.steps{display:grid;grid-template-columns:repeat(3,1fr);border-radius:8px;background:#eff4f7;
 padding:9px 0;margin:12px 0;text-align:center}
.steps div+div{border-left:1px solid #cfdde6}
.steps b,.origin code{display:block}
.origin code:first-of-type{font-weight:bold}
details{margin-top:10px}
summary{cursor:pointer;padding:4px 0;font-weight:600}
ol{padding:0;list-style:none}
li{padding-top:8px;margin-top:8px;border-top:1px solid #d7e0e6}
figure{margin:14px 0 10px}
.picture{background:#101b2b;border-radius:8px;overflow:hidden}
a{position:relative;display:block;width:100%;margin:auto;line-height:0}
a:focus-visible{outline:3px solid #ffde5c;outline-offset:-4px}
img{display:block;width:100%;height:auto}
i{position:absolute;width:15px;height:15px;border:2px solid #fff;box-shadow:0 0 0 2px #132539;
 border-radius:50%;transform:translate(-50%,-50%);pointer-events:none}
figcaption{margin:6px 0}
.check{border-radius:7px;background:#eff4f7;padding:9px 11px;font-size:13px}
.yes{background:#e1f6ef;color:#005f51}.no{background:#fff1d5;color:#753900}
.sample{display:inline-block;width:12px;height:12px;margin:0 5px;border:1px solid #172c3d66;
 vertical-align:-1px;border-radius:3px}
footer{font-size:13px;color:#496074;margin-top:18px}
@media(max-width:420px){article{padding:13px}.metric strong{font-size:28px}}
"""


def _text(value):
    if isinstance(value, str) and re.search(r"[/\\]|://|(?:token|password|secret)\s*=", value, re.I):
        return "—"
    if type(value) not in (int, float, str):
        return "—"
    if isinstance(value, float) and value.is_integer():
        value = int(value)
    return escape(str(value))


def _origin(source):
    # Only project-relative assets and known JSON pointers belong in a portable page.
    name, path = str(source.get("file", "")), str(source.get("path", ""))
    if not (re.fullmatch(r"catalog:[0-9a-f]{64}", name)
            or re.fullmatch(r"Assets/(?:[\w .-]+/)*[\w .-]+\.json", name) and ".." not in name.split("/")):
        name = "未提供相对文件名"
    if not re.fullmatch(r"/(?:children|types)(?:/[\w.~+-]+)+", path):
        path = "未提供字段路径"
    return f'<div class="origin"><code>{escape(name)}</code><code>{escape(path)}</code></div>'


def _pair(point):
    x, y = point
    if not all(type(n) in (int, float) and isfinite(n) for n in (x, y)):
        raise ValueError("invalid inspection point")
    return x, y


def _pixel(pixel):
    if not pixel or type(pixel.get("covered")) is not bool:
        return '<p class="check">像素中心未核对，输入命中不能证明对象可见。</p>'
    x, y = _pair(pixel["point"])
    rgb = pixel.get("rgb")
    sample = ""
    if isinstance(rgb, str) and re.fullmatch(r"#[0-9a-fA-F]{6}", rgb):
        sample = f'<span class="sample" style="background:{rgb}"></span><code>{rgb}</code>'
    if pixel["covered"]:
        status, note = "yes", "该对象对像素中心有贡献。"
    else:
        status, note = "no", "输入命中，但像素中心没有该对象贡献，不能据此推断对象可见。"
    return (f'<p class="check {status}">像素中心 ({_text(x)}, {_text(y)}){sample}'
            f'<br>{note}</p>')


def _screen(out, stage, event):
    # Link the unchanged PNG. The marker is a separate overlay on the scaled preview.
    src = f"{stage}/screen.png"
    with (out / src).open("rb") as stream:
        header = stream.read(24)
    if len(header) != 24 or header[:16] != b"\x89PNG\r\n\x1a\n\x00\x00\x00\rIHDR":
        raise ValueError("expected a PNG inspection capture")
    width, height = unpack(">II", header[16:])
    x, y = _pair(event["point"])
    if not (0 <= x < width and 0 <= y < height):
        raise ValueError("inspection point outside capture")
    limit = min(width, 350 * width / height)
    return f"""<figure><div class="picture">
<a href="{src}" style="max-width:{limit:.2f}px" aria-label="打开{_STAGES[stage]}原图">
<img src="{src}" width="{width}" height="{height}" alt="{_STAGES[stage]}的展示截图">
<i style="left:{100*x/width:.4f}%;top:{100*y/height:.4f}%"></i></a></div>
<figcaption><b>输入命中 ({_text(x)}, {_text(y)})</b>
<span>帧 {_text(event['frame'])} · 提交 {_text(event['submission'])}</span></figcaption>
{_pixel(event.get('pixel'))}</figure>"""


def _card(out, row, presented):
    stage = row["stage"]
    layers = {item["layer"]: item for item in row["layers"]}
    steps, origins = [], []
    for key, label in _LAYERS.items():
        layer = layers.get(key)
        value = _text(layer["value"]) if layer else "无"
        steps.append(f'<div><span class="sub">{label}</span><b>{value}</b></div>')
        if layer:
            origins.append(f"<li><b>{label} · {value}</b>{_origin(layer)}</li>")
    capture = runtime = ""
    if presented:
        event = row["presented"]
        capture = _screen(out, stage, event)
        runtime = f'<span class="sub">运行时 {_text(event["runtime"])}</span>'
    return f"""<article class="{stage}">
<h2><span>{_STAGES[stage]} #{_text(row['placement'])}</span><code>{_text(row['field'])}</code></h2>
<div class="metric"><span>最终值</span><strong>{_text(row['value'])}</strong>{runtime}</div>
<div class="steps">{''.join(steps)}</div>
{capture}<p class="sub">最终值来源</p>{_origin(row)}
<details><summary>查看逐层来源</summary><ol>{''.join(origins)}</ol></details></article>"""


def write_card(out: Path, result: dict) -> Path:
    """Create out/index.html once, using only the fixed local inspection layout."""
    game = _GAMES[result["game"]]
    views = {row["stage"]: row for row in result["views"]}
    if (result["mode"] not in ("offline", "presented") or len(views) != len(result["views"])
            or not {"original", "edited"} <= views.keys() <= _STAGES.keys()):
        raise ValueError("unexpected scene inspection stages or mode")
    presented = result["mode"] == "presented"
    mode = "已展示 · 画面与来源" if presented else "无窗口 · 仅查源"
    note = ("圆圈标出输入命中点。点击截图可打开原尺寸图像。" if presented else
            "本次只核对工程字段及其来源，未运行窗口，也未核对展示点和像素。")
    cards = "".join(_card(out, views[stage], presented) for stage in _STAGES if stage in views)
    page = f"""<!doctype html>
<html lang="zh-CN"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<meta http-equiv="Content-Security-Policy" content="default-src 'none'; img-src 'self' file:; style-src 'unsafe-inline'">
<title>{game} · 场景字段对照</title><style>{_STYLE}</style></head>
<body><main><header><div><small>NOVA ENGINE</small><h1>{game} · 场景字段对照</h1></div>
<span class="mode">{mode}</span></header>
<div class="cards">{cards}</div><footer>{note}</footer></main></body></html>
"""
    target = out / "index.html"
    with target.open("x", encoding="utf-8", newline="\n") as stream:
        stream.write(page)
    return target
