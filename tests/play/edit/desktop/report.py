"""Build a portable, read-only comparison of six PLEDIT desktop captures.

Supply --runs EDIT_FALL COLD_FALL PACK_FALL EDIT_PORT COLD_PORT PACK_PORT in any order.
Each run contains capture.json, observed.json, P6 screenshots and GPU RGBA files.
--out is a new .html file outside those directories. Only original screenshots
are embedded. The page identifies the corresponding GPU readbacks by digest.
No game, desktop API, package, SDK or third-party library is needed.
"""

import argparse
from base64 import b64encode
from hashlib import sha256
import json
import math
from pathlib import Path
import re
import stat
import zlib


SIZES = {"Starfall": (960, 540), "Starport": (432, 720)}
MODES = ("preview", "cold", "pack")
KEYS = {
    ("Starfall", "preview"): {"add-half", "fast-half", "bad", "ordered-half", "final-half"},
    ("Starfall", "pack"): {"final-zero", "final-half"},
    ("Starport", "preview"): {"split", "wide", "final", "edge-up", "launch-up"},
    ("Starport", "pack"): {"final", "edge-up", "launch-up"},
}


def require(condition, reason):
    if not condition:
        raise ValueError(reason)


def unique(pairs):
    result = dict(pairs)
    require(len(result) == len(pairs), "duplicate field in observed.json")
    return result


def plain(path, directory=False):
    info = path.lstat()
    require(not getattr(info, "st_file_attributes", 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT
            and (stat.S_ISDIR if directory else stat.S_ISREG)(info.st_mode)
            and (directory or info.st_nlink == 1),
            f"expected unlinked evidence at {path}")
    return info.st_size


def local(path):
    path = path.absolute()
    require(not path.drive.startswith("\\\\") and ".." not in path.parts, "use a local absolute path")
    for parent in reversed(path.parents):
        if parent.exists():
            plain(parent, directory=True)
    return path


def read(path, limit, expected=None):
    require(plain(path) <= limit, f"oversized {path.name}")
    with path.open("rb") as source:
        data = source.read(limit + 1)
    require(len(data) <= limit, f"oversized {path.name}")
    digest = sha256(data).hexdigest()
    if expected is not None:
        require(len(data) == limit and digest == expected, f"size or SHA-256 mismatch for {path.name}")
    return data, digest


def files(folder, entry, number, size, payloads):
    """No path from the record is opened until checked against a flat, fixed filename."""
    name = entry["name"]
    require(re.fullmatch(r"[a-z][a-z0-9-]{0,47}", name) and
            not re.fullmatch(r"con|prn|aux|nul|com[0-9]|lpt[0-9]", name), "invalid frame name")
    ppm_name, rgba_name = name + ".ppm", f"{number:03}.rgba"
    require(entry["file"] == ppm_name and entry["filename"] == rgba_name,
            f"unsafe or misordered frame paths at {name}")
    require(all(isinstance(entry[key], str) and re.fullmatch("[0-9a-f]{64}", entry[key])
                for key in ("screen", "sha256")), f"missing digest at {name}")
    width, height = size
    header = f"P6\n{width} {height}\n255\n".encode("ascii")
    raw, digest = read(folder / ppm_name, len(header) + width*height*3, entry["screen"])
    require(raw.startswith(header), f"wrong P6 header at {name}")
    rgba, gpu = read(folder / rgba_name, width*height*4, entry["sha256"])
    # Compare RGB only. The on-screen source is never replaced with a GPU
    # sample, even for a one-level difference introduced by the compositor.
    maximum = 0
    for channel in range(3):
        a, b = raw[len(header)+channel::3], rgba[channel::4]
        if a != b:
            maximum = max(maximum, max(abs(x-y) for x, y in zip(a, b)))
    if digest not in payloads:
        payloads[digest] = b64encode(zlib.compress(raw, 9)).decode("ascii")
    return dict(screen=digest, sha256=gpu, maxDelta=maximum)


def fields(source, keys):
    """Keep an explicit set of scalars, excluding the operator's absolute paths."""
    result = {}
    for key in keys.split():
        value = source[key]
        if isinstance(value, str):
            if key == "file":
                value = re.split(r"[/\\]", value)[-1]
            require(len(value) <= 512 and "\\" not in value and "://" not in value
                    and not re.match(r"^[A-Za-z]:|^//", value), f"unsafe field {key}")
        elif type(value) is float:
            require(math.isfinite(value), f"invalid field {key}")
        else:
            require(isinstance(value, (bool, int)) or value is None, f"invalid field {key}")
            if type(value) is int and abs(value) >= 2**53:
                value = str(value)
        result[key] = value
    return result


def observation(game, view):
    if game == "Starfall":
        items = view["items"]
        require(1 <= len(items) <= 3 and len({i["placement"] for i in items}) == len(items),
                "expected distinct ship placements")
        return dict(fields(view, "revision"),
                    items=[fields(i, "placement speed dx x y layer file path field") for i in items])
    return fields(view, "revision placement width pixelWidth chinese launched height clicked held "
                        "clicks consumed state layer file path")


def receipt(record, prior):
    for key in ("frame", "device", "epoch", "completion", "records", "drawCalls", "vendor", "adapter"):
        require(type(record[key]) is int and record[key] > 0, f"incomplete receipt {key}")
    require(record["frame"] > prior and all(type(record[k]) is int and record[k] == 1
            for k in ("submitted", "readback", "presented")), "presentation or readback incomplete")
    return fields(record, "frame completion vendor adapter records drawCalls")


def mouse_at(value, size, held):
    if value is None:
        return held
    require(isinstance(value, list) and len(value) == 3 and value[0] == ("up" if held else "down")
            and all(type(n) is int and 0 <= n < limit for n, limit in zip(value[1:], size)),
            "unexpected mouse edge or coordinates")
    return not held


def trace(record):
    """Link each image and button edge to its own in-order desktop observation."""
    steps = iter(record["steps"])
    last = 0
    for item in record["frames"]:
        if item["mouse"] is not None:
            direction, x, y = item["mouse"]
            step = next(steps, {})
            require((step["action"], step["x"], step["y"]) == (direction, x, y)
                    and last <= step["beginNs"] <= step["endNs"]
                    and item["edges"] == [dict(code=1, hasPosition=True, injected=False,
                                                kind=2 if direction == "down" else 3, x=x, y=y)],
                    "mouse trace mismatch")
            last = step["endNs"]
        else:
            require(item["edges"] == [], "unmatched window input")
        step = next(steps, {})
        require(step["action"] == "capture" and step["file"] == item["file"]
                and step["sha256"] == item["screen"]
                and last <= step["beginNs"] <= step["observedNs"] <= step["endNs"] <= item["observed"],
                "screen trace mismatch")
        last = item["observed"]
    require(next(steps, None) is None, "extra steps in desktop trace")


def run(folder, payloads):
    plain(folder, directory=True)
    metadata, pin = read(folder / "capture.json", 2 * 1024 * 1024)
    capture = json.loads(metadata, object_pairs_hook=unique)
    raw, digest = read(folder / "observed.json", 8 * 1024 * 1024)
    require(capture["files"]["observed.json"] == digest, "observed.json digest mismatch")
    record = json.loads(raw, object_pairs_hook=unique)
    game, profile = record["game"], record["profile"]
    require((game, profile) in KEYS, "unknown game or profile")
    require(all(re.fullmatch("[0-9a-f]{64}", capture[k]) for k in ("kitPin", "buildPin", "sessionPin"))
            and all(record[k] == capture[k] for k in ("game", "profile", "buildPin", "sessionPin")),
            "capture identity mismatch")
    mode = profile
    if "coldFrom" in capture:
        require(profile == "preview" and re.fullmatch("[0-9a-f]{64}", capture["coldFrom"]),
                "invalid cold source capture")
        mode = "cold"
    before, after = [read(folder / name, 2 * 1024 * 1024)[1] for name in ("before.json", "after.json")]
    require(capture["files"]["before.json"] == before and capture["files"]["after.json"] == after,
            "changed session inventory")
    require(mode == "preview" or before == after, "read-only session changed")
    start = record["start"]
    size = SIZES[game]
    require(type(start["pid"]) is int and start["pid"] > 0 and start["foregroundSeen"] is True
            and start["ok"] is True and record["size"] == list(size)
            and (start["width"], start["height"]) == size, "unexpected process or viewport")
    require(record["closed"] is True and type(record["exit"]) is int and record["exit"] == 0,
            "incomplete desktop run")
    entries = record["frames"]
    require(isinstance(entries, list) and 0 < len(entries) == capture["frames"] <= 96, "invalid frame count")
    trace(record)
    frames, held, previous = {}, False, 0
    for number, item in enumerate(entries, 1):
        name, step = item["name"], item["step"]
        require(name not in frames and item["ok"] is True and step["number"] == number
                and type(step["reload"]) is bool and type(step["elapsed"]) is int
                and 0 <= step["elapsed"] <= 500_000_000, "invalid frame sequence")
        held = mouse_at(item["mouse"], size, held)
        shown = receipt(item["receipt"], previous)
        previous = item["receipt"]["frame"]
        require(capture["files"][item["file"]] == item["screen"]
                and capture["files"][item["filename"]] == item["sha256"], "capture inventory mismatch")
        frame = files(folder, item, number, size, payloads)
        rejection = item["rejected"]
        frame.update(step=fields(step, "number elapsed reload"), receipt=shown, mouse=item["mouse"],
                     rejected=None if rejection is None else fields(rejection, "code file path"),
                     view=observation(game, item["view"]))
        frames[name] = frame
    require(not held, "mouse still held at shutdown")
    missing = KEYS[game, "pack" if mode == "cold" else mode] - frames.keys()
    require(not missing, f"missing {game} {mode} frames {sorted(missing)}")
    return game, mode, dict(capture=pin, observed=digest, kit=capture["kitPin"], build=capture["buildPin"],
                            session=capture["sessionPin"], size=size, pid=start["pid"], frames=frames,
                            coldFrom=capture.get("coldFrom"), before=before, after=after)


def paired(group):
    changed, cold, pack = (group[k] for k in MODES)
    require(cold["coldFrom"] == changed["capture"] and cold["session"] == changed["session"]
            and cold["before"] == changed["after"] and cold["build"] == changed["build"] == pack["build"],
            "cold read is not linked to the final source")
    last = next(reversed(changed["frames"].values()))["view"]["revision"]
    a, b = cold["frames"], pack["frames"]
    require(list(a) == list(b), "inconsistent cold and pack sequence")
    matched = 0
    for name in a:
        require(a[name]["view"]["revision"] == last
                and all(a[name][k] == b[name][k] for k in ("step", "mouse")),
                f"source revision, timing or input differs at {name}")
        matched += int(all(a[name][k] == b[name][k] for k in ("screen", "sha256")))
    return matched


def collect(folders):
    payloads = {}
    games = {game: {} for game in SIZES}
    for folder in folders:
        game, profile, data = run(folder, payloads)
        require(profile not in games[game], f"reused run for {game}/{profile}")
        games[game][profile] = data
    require(all(set(group) == set(MODES) for group in games.values()),
            "need editing, cold and pack runs of both games")
    require(len({r["kit"] for group in games.values() for r in group.values()}) == 1,
            "the six captures must share an SDK")
    games = {g: {p: group[p] for p in MODES} for g, group in games.items()}
    frames = [f for group in games.values() for r in group.values() for f in r["frames"].values()]
    stats = dict(frames=len(frames), edges=sum(f["mouse"] is not None for f in frames),
                 rejected=sum(f["rejected"] is not None for f in frames),
                 exact=sum(f["maxDelta"] == 0 for f in frames), maxDelta=max(f["maxDelta"] for f in frames),
                 pairs=sum(len(group["cold"]["frames"]) for group in games.values()),
                 matched=sum(paired(group) for group in games.values()))
    return dict(stats=stats, games=games, ppm=dict(sorted(payloads.items())))


def render(data):
    serialized = json.dumps(data, ensure_ascii=False, allow_nan=False, separators=(",", ":"))
    return HTML.replace("@@DATA@@", serialized.replace("<", r"\u003c")).encode("utf-8")


def main():
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--runs", type=Path, nargs=6, required=True)
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()
    try:
        out = local(args.out)
        require(out.suffix.lower() == ".html" and not out.exists() and not out.is_symlink(),
                "choose a new .html file")
        roots = [local(p) for p in args.runs]
        require(not any(out.resolve().is_relative_to(p.resolve()) for p in roots),
                "save the report outside recording directories")
        data = collect(roots)
        page = render(data)
        out.parent.mkdir(parents=True, exist_ok=True)
        with out.open("xb") as stream:
            stream.write(page)
        result = dict(path=str(out), sha256=sha256(page).hexdigest(), bytes=len(page),
                      scope="same-machine", **data["stats"])
    except (OSError, ValueError, KeyError, TypeError, IndexError, RecursionError, OverflowError) as error:
        print(json.dumps(dict(ok=False, stage="desktop-report", error=str(error))))
        return 2
    print(json.dumps(dict(ok=True, stage="desktop-report", result=result), ensure_ascii=False))
    return 0


HTML = r"""<!doctype html>
<html lang="zh-CN">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<meta http-equiv="Content-Security-Policy"
      content="default-src 'none'; style-src 'unsafe-inline'; script-src 'unsafe-inline'; base-uri 'none'; form-action 'none'">
<title>资产编辑实机对照 · 星潮与星港 | NovaEngine</title>
<style>
*{box-sizing:border-box}
:root{color-scheme:dark;--bg:#0c121a;--card:#141f2d;--line:#2a394a;--muted:#a7b9ce;--mint:#68e6d4;
      --white:#f0f5fb;--warm:#ffb579;--mono:Consolas,monospace}
body{margin:0;background:var(--bg);color:var(--white);font:14px/1.6 "Segoe UI","Microsoft YaHei UI",sans-serif}
main{max-width:1420px;margin:auto;padding:0 clamp(14px,3.5vw,52px) 36px}
h1,h2,h3,p{margin:0}h1{font-size:clamp(24px,2vw,32px);letter-spacing:.035em}
h2{font-size:19px}h3{font-size:15px}p,small,summary,footer,.muted{color:var(--muted)}
small,footer,.caption{font-size:12px}code,pre,.mono{font:12px/1.65 var(--mono);overflow-wrap:anywhere;white-space:pre-wrap}
header,.group,.intro,.bar,.caption,.overview,.compare,.casebar{display:flex;align-items:center;gap:10px;flex-wrap:wrap}
header,.intro,.bar,.caption,.compare{justify-content:space-between}
header{padding:16px 0 14px;border-bottom:1px solid var(--line)}
.brand{font:700 13px var(--mono);letter-spacing:.12em;color:var(--mint)}
header small:before{display:inline-block;content:"";width:7px;height:7px;margin-right:9px;background:var(--mint);border-radius:50%}
.intro{padding:18px 0}.overview{gap:clamp(16px,2vw,32px)}.overview b{display:block;font:600 24px var(--mono);color:var(--white)}
button,select,a{border:1px solid var(--line);border-radius:7px;background:var(--card);padding:7px 12px;
                font:inherit;color:inherit;cursor:pointer;text-decoration:none}
button:hover:not(:disabled),a:hover,select:hover{border-color:var(--mint)}
button:focus-visible,select:focus-visible,a:focus-visible,summary:focus-visible{outline:2px solid var(--warm);outline-offset:3px}
button:disabled{opacity:.42;cursor:default}
#games{gap:6px}#games button{font-weight:650;padding:7px 17px}
#games [aria-pressed=true],dialog [aria-pressed=true]{background:var(--mint);color:#071b21;border-color:var(--mint)}
nav{padding:12px;background:#111b28;border:1px solid var(--line);border-radius:10px}
.casebar{gap:5px;padding-top:10px}.casebar button{flex:1 1 auto;font-size:13px;padding:6px 9px;background:none}
.casebar [aria-pressed=true],#sync[aria-pressed=true]{color:var(--mint);background:#183536;border-color:#397a77}
.compare{margin:12px 0 10px;align-items:baseline}#summary{max-width:76%}#summary p{margin-top:2px}
#match{color:var(--mint)}.warn,#error{color:var(--warm)}
.panels{display:grid;grid-template-columns:repeat(2,minmax(0,1fr));gap:14px}
article{--tone:var(--mint);background:var(--card);border:1px solid var(--line);border-radius:11px;overflow:hidden;min-width:0}
article+article{--tone:var(--warm)}
.picker{display:flex;gap:6px;align-items:center;padding:11px 12px}
.picker strong{font:700 17px var(--mono);color:var(--tone);margin:0 4px}
.picker select,.picker button,.caption a{background:#101925;font-size:13px;padding:6px 9px}
.which{flex:1;min-width:0}.picker .mode{color:var(--tone)}
.readout{padding:0 14px 9px;font-weight:600;font-size:15px}
.image{display:grid;grid-template-columns:minmax(0,1fr);place-items:center;width:100%;padding:0;border:0;
       border-radius:0;background:#070c13}
.image:not(:disabled){cursor:zoom-in}.image canvas{display:block;max-width:100%;height:auto}
.port .image canvas{max-height:clamp(320px,54vh,720px);width:auto;object-fit:contain}
.caption{color:var(--muted);padding:7px 14px 9px}.caption a{padding:2px 8px;font-size:12px}
.facts{padding:0 14px 12px}.facts p{padding-top:4px;font-size:13px}
table{width:100%;font-size:13px;border-collapse:collapse;font-variant-numeric:tabular-nums}
th,td{text-align:left;padding:4px;border-top:1px solid var(--line)}th{font-weight:400;color:var(--muted)}
tr.em{color:var(--tone);background:#1c2c3b}
details{border-top:1px solid var(--line);padding:10px 14px}summary{cursor:pointer}pre{margin:6px 0 0}
.notes{display:grid;grid-template-columns:repeat(2,minmax(0,1fr));gap:18px;margin:18px 0}
.notes h3{margin-bottom:4px}.notes p+p{margin-top:6px}
footer{border-top:1px solid var(--line);padding-top:14px}
dialog{background:var(--card);border:1px solid var(--line);border-radius:10px;padding:12px;max-width:96vw;max-height:96vh}
dialog::backdrop{background:#020509de}dialog .bar{margin-bottom:10px}
.native{max-width:90vw;max-height:76vh;overflow:auto}.native canvas{display:block;image-rendering:pixelated}
@media(max-width:820px){
 .panels,.notes{grid-template-columns:1fr}.overview{width:100%;justify-content:space-between;gap:6px}
 .overview b{font-size:20px}#summary{max-width:none}.hint{display:none}#games{width:100%}#games button{flex:1}
 .casebar{display:grid;grid-template-columns:repeat(3,1fr)}.casebar button{font-size:12px;padding:7px 2px}
 .picker{gap:4px;padding:10px 8px}.picker select,.picker button{padding:6px 5px}.picker strong{margin:0 1px}
 .facts{padding:0 8px 12px}th,td{padding:3px;font-size:12px}#summary p{font-size:13px}
}
</style>
</head>
<body>
<main>
<header><span class="brand">NOVAENGINE &nbsp; / &nbsp; PLAY 012</span>
  <small>本机 Windows · D3D12 · 资产编辑测试宿主</small></header>
<section class="intro">
  <div><h1>资产编辑实机对照</h1><p>两款游戏，同一份 SDK。逐帧检查源工程改动与脱源包表现。</p></div>
  <div id="stats" class="overview"></div>
</section>
<noscript>请启用本地 JavaScript，读取报告中嵌入的原始 PPM 画面。</noscript>
<nav aria-label="选择游戏和对照场景">
  <div class="bar"><div class="group" id="games"><button id="Starfall">星潮　机库调速</button>
    <button id="Starport">星港　按钮命中</button></div>
    <div class="group"><small class="hint">点开原图，用 ← → 切换 A、B 两帧</small>
      <button id="sync" aria-pressed="false">对齐源冷启与脱源包</button></div>
  </div>
  <div class="casebar" id="cases"></div>
</nav>
<div class="compare" aria-live="polite">
  <div id="summary"><h2 id="heading"></h2><p id="explain"></p></div>
  <span id="match"></span>
</div>
<div id="error" role="alert"></div>
<div class="panels" id="panels"></div>
<template id="card">
  <article>
    <div class="picker"><strong></strong>
    <select class="mode"><option value="preview">编辑时</option><option value="cold">源冷启</option><option value="pack">脱源包</option></select>
      <select class="which"></select><button class="back">←</button><button class="next">→</button>
    </div>
    <div class="readout"></div>
    <button class="image" title="按原始尺寸查看"><canvas></canvas></button>
    <div class="caption"><span></span><a>保存原始 PPM</a></div>
    <div class="facts"></div>
    <details><summary>帧回执、字段来源与 SHA-256</summary><pre></pre></details>
  </article>
</template>
<div class="notes">
  <section><h3>如何读图</h3><p id="guide"></p><p id="compareNote"></p></section>
  <section><h3>验收范围</h3>
    <p id="coverage"></p>
    <p>画面来自前台客户区，输入由 Win32 窗口消息驱动，时间步由测试程序给定。脱源包在独立宿主中读取，正式游戏整合和异机离线验证另行验收。</p>
  </section>
</div>
<footer>PLEDIT-02　·　报告只嵌入原始屏幕 P6 文件。GPU 的 RGBA 读回、输入轨迹与采集清单在各自记录目录中，可按展开的摘要复查。<br>
<code id="kit"></code></footer>
</main>
<dialog id="zoom">
  <div class="bar"><div class="group"><button id="a">A</button><button id="b">B</button>
    <strong id="zoomTitle"></strong></div><button id="close">关闭　Esc</button></div>
  <div class="native"><canvas id="full"></canvas></div>
</dialog>
<script type="application/json" id="data">@@DATA@@</script>
<script>
"use strict";
const $=id=>document.getElementById(id);
const {games,stats,ppm}=JSON.parse($("data").textContent);
const modes={preview:"编辑时",cold:"源冷启",pack:"脱源包"};
const names={Starfall:"星潮",Starport:"星港"};
const ab=["A","B"];
const guides={
  Starfall:"跟踪放置号 18。三行从上到下排列，横向起点为 320 px。速度来自组件，位移由本次加载时的起点计算。切换到零时刻可复查各架飞船的起点。",
  Starport:"客户区 432 × 720，设计尺寸 1080 × 1800。输入按上一帧已呈现的按钮判断。本帧宽度来自处理输入后绘制的按钮，所以升空成功后会立即切回共享宽度。"
};
const topics={
 Starfall:[
   ["新增放置","start-half","add-half","新增的 18 号与前两架共用飞船模板。两侧都前进了半秒。"],
   ["单架调速","add-half","fast-half","只覆盖 18 号的速度。比较半秒后的船头位置，也可在表格中核对其余两架。"],
   ["非法改值","fast-half","bad","重读含负速度的源文件。查看拒绝原因与两帧摘要，核对上一次有效画面。"],
   ["修正与撤销","fixed-half","undo-half","修正为 60 后再撤销这次修改，按放置号核对覆盖值。"],
   ["调整顺序","again-half","ordered-half","18 号从第三行移到第一行。比较同一放置的速度与位移。"],
   ["恢复继承","ordered-half","restore-half","保留新顺序，只移除 18 号的速度覆盖。"],
   ["最终状态","restore-half","final-half","重新为首行的 18 号设定速度，随后从这份源独立启动。"],
   ["冷启对照","cold:final-half","pack:final-half","重新启动已修改的源工程与脱源包。切换任一侧帧号，两侧同步定位。"]
 ],
 Starport:[
   ["拆分来源","before-up","split","中文地面按钮从共享定义拆为独立放置。核对宽度、放置号和字段来源。"],
   ["仅改宽度","split","wide","对比右下角中文升空按钮。两次均为地面静止，按钮中心不变。"],
   ["撤销","wide","undo","撤销覆盖，保留已经拆分的状态。"],
   ["新增命中区","split-test-up","launch-up","同一点 (404, 612) 对应设计坐标 (1010, 1530)。对照修改前后的释放事件。"],
   ["边界","edge-up","launch-up","右边界 x = 1020 不计入命中区。向内移动 10 个设计单位，再次完整按下和松开。"],
   ["首次切中文","language-up","cold:language-up","左侧仍在编辑前，右侧从已改完的工程启动。同名帧处在不同编辑阶段。"],
   ["最终状态","final","pack:final","编辑后重读的源工程与脱源包，均已切换到中文地面状态。"],
   ["冷启对照","cold:launch-up","pack:launch-up","已改完的源工程和脱源包执行相同时步与鼠标操作。切换任一侧帧号，两侧同步定位。"]
 ]
};
const labels={
 start:"初始",add:"新增",fast:"调速",fixed:"修正",undo:"撤销",again:"再调速",ordered:"重排",
 restore:"恢复继承",final:"最终",bad:"非法重读",initial:"英文地面",language:"切中文",before:"改前点击",
 split:"独立来源","split-test":"拆分后点击",wide:"加宽",undone:"撤销后点击",edge:"右边界",launch:"升空",
 "air-language":"空中切英文",land:"降落","english-again":"落地英文","chinese-again":"再切中文",
 "english-miss":"英文边界"
};
function label(key) {
  const m=/^(.*)-(zero|half|down|up)$/.exec(key);
  if (m) return labels[m[1]]+" · "+({zero:"起点",half:"半秒",down:"按下",up:"松开"})[m[2]];
  return labels[key]||key.replace("rising-","上升 ").replace("falling-","下降 ");
}
function elem(tag,text) {
  const node=document.createElement(tag);
  if (text!==undefined) node.textContent=text;
  return node;
}
const figures=[
  [stats.frames,"实机呈现"],[stats.exact+"/"+stats.frames,"屏幕与 GPU 的 RGB 一致"],
  [stats.matched+"/"+stats.pairs,"冷启与包一致"],[stats.edges,"鼠标按下与松开"]
];
for (const [n,tag] of figures) {
  const note=elem("small");
  note.append(elem("b",n),tag);
  $("stats").append(note);
}
$("kit").textContent="SDK　"+games.Starfall.preview.kit;
$("coverage").textContent="两款游戏各有编辑、改后源冷启、脱源包三次独立运行。"+
  "屏幕与同帧 GPU 读回的 RGB 通道最大差值为 "+stats.maxDelta+"。冷启和脱源包按帧名、时步与输入顺序配对，同时比较 PPM 与 RGBA。";

async function original(f,size) {
  if (!globalThis.DecompressionStream) throw Error("当前浏览器缺少 DecompressionStream 解压支持");
  const compressed=Uint8Array.from(atob(ppm[f.screen]),ch=>ch.charCodeAt(0));
  const stream=new Blob([compressed]).stream().pipeThrough(new DecompressionStream("deflate"));
  const raw=new Uint8Array(await new Response(stream).arrayBuffer());
  const [w,h]=size, header="P6\n"+w+" "+h+"\n255\n";
  if (raw.length!==header.length+w*h*3||String.fromCharCode(...raw.subarray(0,header.length))!==header)
    throw Error("原始 P6 文件头或尺寸不符");
  if (globalThis.crypto?.subtle) {
    const hash=new Uint8Array(await crypto.subtle.digest("SHA-256",raw));
    if (Array.from(hash,b=>b.toString(16).padStart(2,"0")).join("")!==f.screen) throw Error("原图摘要不符");
  }
  const image=new ImageData(w,h);
  for (let i=header.length,j=0;i<raw.length;i+=3,j+=4) {
    image.data[j]=raw[i];image.data[j+1]=raw[i+1];image.data[j+2]=raw[i+2];image.data[j+3]=255;
  }
  return {image,raw};
}
function paint(canvas,image) {
  canvas.width=image.width;canvas.height=image.height;
  canvas.getContext("2d").putImageData(image,0,0);
}
const ship=f=>f.view.items.find(s=>s.placement==="18");
const width=v=>v.width+" 设计单位 / "+v.pixelWidth+" px";
function annotate(target,f,previous) {
  const view=f.view;
  target.replaceChildren();
  if (view.items) {
    const table=elem("table");
    function row(values,tag,marked) {
      const tr=elem("tr");
      if (marked) tr.className="em";
      for (const v of values) tr.append(elem(tag,v));
      table.append(tr);
    }
    row(["行","放置","速度 px/s","位移 px","中心 X","来源"],"th");
    view.items.forEach((s,i)=>row([i+1,s.placement,s.speed,s.dx,s.x,
       s.layer==="placement"?"覆盖":"模板"],"td",s.placement==="18"));
    target.append(table);
    if (f.rejected) {
      const warning=elem("span","拒绝重读　"+f.rejected.code);
      warning.className="warn";
      target.append(warning);
    }
    const s=ship(f);
    return s?"18 号　"+s.speed+" px/s　·　位移 "+s.dx+" px":"机库共 "+view.items.length+" 架飞船";
  }
  const state=(view.chinese?"中文":"英文")+" · "+(view.launched?"升空指令生效":view.height>0?"下降中":"地面");
  if (f.mouse) {
    const [edge,x,y]=f.mouse;
    target.append(elem("b",(edge==="down"?"按下":"松开")+" ("+x+", "+y+")　·　设计坐标 ("+x*2.5+", "+y*2.5+")"));
    if (previous) target.append(elem("p","上帧右侧按钮宽 "+width(previous.view)+"　·　本帧触发 "+view.clicks+" 次"));
  } else {
    target.append(elem("b","本帧没有新增输入　·　升空进度 "+Math.round(view.height*100)+"%"));
  }
  target.append(elem("p","右侧放置 "+view.placement+"　·　"+(view.consumed?"已处理输入":"无输入处理")+
    "　·　按住按钮 "+(view.held?"#"+view.held:"无")+"　·　触发按钮 "+(view.clicked?"#"+view.clicked:"无")));
  return state+"　·　"+width(view);
}
function record(run,f) {
  const v=f.view,r=f.receipt,rows=[
    "PID "+run.pid+"　GPU "+r.vendor.toString(16)+":"+r.adapter.toString(16)+"　"+run.size.join(" × "),
    "帧 "+r.frame+"　完成值 "+r.completion+"　绘制记录 "+r.records+"　绘制调用 "+r.drawCalls,
    "提交 1　呈现 1　读回 1　屏幕 RGB 最大偏差 "+f.maxDelta,
    "时步 "+(f.step.elapsed/1e6)+" ms　重读 "+(f.step.reload?"是":"否"),""
  ];
  for (const s of (v.items||[v])) rows.push(s.placement+"　"+s.layer+"　"+s.file+"　"+s.path);
  if (f.rejected) rows.push(f.rejected.code+"　"+f.rejected.file+"　"+f.rejected.path);
  rows.push("","SHA-256","PPM  "+f.screen,"RGBA  "+f.sha256,"版本  "+v.revision,
    "observed.json  "+run.observed,"capture.json  "+run.capture,"build.json  "+run.build,
    "session.json  "+run.session,"before.json  "+run.before,"after.json  "+run.after);
  if (run.coldFrom) rows.push("来源 capture.json  "+run.coldFrom);
  return rows.join("\n");
}
let game, current=-1, linked=false, version=0, loaded=[];
function zoom(i) {
  const {image,title}=loaded[i];
  paint($("full"),image);
  $("zoomTitle").textContent=title+" · "+image.width+" × "+image.height;
  $("a").setAttribute("aria-pressed",i===0);
  $("b").setAttribute("aria-pressed",i===1);
  if (!$("zoom").open) $("zoom").showModal();
}
$("a").onclick=()=>zoom(0);
$("b").onclick=()=>zoom(1);
$("close").onclick=()=>$("zoom").close();
document.addEventListener("keydown",e=>{
  if (!$("zoom").open || (e.key!=="ArrowLeft"&&e.key!=="ArrowRight")) return;
  e.preventDefault();
  zoom(e.key==="ArrowLeft"?0:1);
});
const panels=ab.map((letter,i)=>{
  const card=$("card").content.firstElementChild.cloneNode(true);
  $("panels").append(card);
  const find=selector=>card.querySelector(selector);
  find("strong").textContent=letter;
  const mode=find(".mode"), which=find(".which"), prev=find(".back"), next=find(".next");
  for (const [node,label] of [[mode,"运行方式"],[which,"选择帧"],[prev,"上一帧"],[next,"下一帧"]])
    node.setAttribute("aria-label",letter+" "+label);
  mode.onchange=()=>{
    linked=false;
    fill(i,mode.value,which.value);
    return select(i);
  };
  which.onchange=()=>select(i);
  prev.onclick=()=>{which.selectedIndex--;return select(i)};
  next.onclick=()=>{which.selectedIndex++;return select(i)};
  find(".image").onclick=()=>zoom(i);
  return {mode,which,find,prev,next};
});
function fill(i,id,name) {
  const {mode,which}=panels[i];
  mode.value=id;
  const keys=Object.keys(games[game][id].frames);
  which.replaceChildren();
  keys.forEach((key,j)=>{
    const option=elem("option",String(j+1).padStart(2,"0")+"　"+label(key)+"　/　"+key);
    option.value=key;
    which.append(option);
  });
  which.value=keys.includes(name)?name:keys[0];
}
function select(i) {
  current=-1;
  if (linked) panels[1-i].which.value=panels[i].which.value;
  return update();
}
function scene(index) {
  current=index;
  const [,a,b]=topics[game][current];
  linked=a.startsWith("cold:")&&b.startsWith("pack:");
  [a,b].forEach((key,i)=>{
    const [mode,name]=key.includes(":")?key.split(":"):["preview",key];
    fill(i,mode,name);
  });
  return update();
}
function align() {
  linked=!linked;
  current=-1;
  if (linked) {
    const frames=games[game].cold.frames;
    const key=panels.map(p=>p.which.value).find(k=>Object.hasOwn(frames,k))||
              (game==="Starfall"?"final-half":"final");
    fill(0,"cold",key);
    fill(1,"pack",key);
  }
  return update();
}
$("sync").onclick=align;
function choose(id) {
  game=id;
  document.body.classList.toggle("port",id==="Starport");
  for (const key of Object.keys(games)) $(key).setAttribute("aria-pressed",id===key);
  $("cases").replaceChildren();
  topics[game].forEach(([label],i)=>{
    const button=elem("button",label);
    button.onclick=()=>scene(i);
    $("cases").append(button);
  });
  $("guide").textContent=guides[game];
  const runs=games[game], source=runs.cold.frames, pack=runs.pack.frames;
  if (game==="Starport" && runs.preview.frames["language-up"] && source["language-up"]) {
    $("guide").textContent+=" 首次切中文时，编辑前宽度为 "+runs.preview.frames["language-up"].view.width+
      "，改后冷启为 "+source["language-up"].view.width+"。";
  }
  const all=Object.keys(source);
  const same=all.filter(k=>source[k].screen===pack[k].screen&&source[k].sha256===pack[k].sha256).length;
  $("compareNote").textContent="当前游戏的源冷启与脱源包有 "+same+" / "+all.length+
    " 组截图和 GPU 摘要一致。点击「对齐源冷启与脱源包」同步浏览同一阶段。";
  return scene(1);
}
for (const id of Object.keys(games)) $(id).onclick=()=>choose(id);
function describe(f) {
  if (f.view.items) {
    const s=ship(f);
    return s?"第 "+(f.view.items.indexOf(s)+1)+" 行，"+s.speed+" px/s，位移 "+s.dx+" px":"未放置";
  }
  return f.mouse?f.view.width+"，触发 "+f.view.clicks+" 次":width(f.view);
}
function prepare(panel,i) {
  const {mode,which,find,prev,next}=panel;
  const id=mode.value,key=which.value,run=games[game][id],f=run.frames[key];
  const index=which.selectedIndex,keys=Object.keys(run.frames);
  prev.disabled=index===0;
  next.disabled=index===keys.length-1;
  const button=find(".image"),canvas=find("canvas"),link=find("a");
  const title=names[game]+" · "+modes[id]+" · "+label(key);
  button.setAttribute("aria-label",ab[i]+" "+title+"，查看原始尺寸");
  button.disabled=true;
  [canvas.width,canvas.height]=run.size;
  if (link.href) URL.revokeObjectURL(link.href);
  link.removeAttribute("href");
  link.hidden=true;
  find(".caption span").textContent=key+".ppm　·　帧 "+f.receipt.frame+"　·　"+f.step.elapsed/1e6+" ms";
  find(".readout").textContent=annotate(find(".facts"),f,run.frames[keys[index-1]]);
  find("pre").textContent=record(run,f);
  const file=[game,id,key].join("-")+".ppm";
  return {f,run,title,apply:({raw,image})=>{
    paint(canvas,image);
    link.href=URL.createObjectURL(new Blob([raw],{type:"image/x-portable-pixmap"}));
    link.download=file;link.hidden=false;button.disabled=false;
    return {title,image};
  }};
}
async function update() {
  const revision=++version;
  $("error").textContent="";
  $("match").textContent="读取原图中";
  $("sync").setAttribute("aria-pressed",linked);
  $("sync").textContent=linked?"解除两侧同步":"对齐源冷启与脱源包";
  [...$("cases").children].forEach((btn,i)=>btn.setAttribute("aria-pressed",i===current));
  try {
    const jobs=panels.map(prepare);
    const [a,b]=jobs.map(job=>job.f);
    const subject=game==="Starfall"?"18 号":"右侧按钮宽度";
    $("heading").textContent=subject+"　"+describe(a)+" → "+describe(b);
    $("explain").textContent=current>=0?topics[game][current][3]:
       linked?"两侧按同一帧名、时步与输入同步。":"左右两侧可分别选择运行方式和帧。";
    const images=await Promise.all(jobs.map(job=>original(job.f,job.run.size)));
    if (revision!==version) return;
    loaded=jobs.map((job,i)=>job.apply(images[i]));
    $("match").textContent=(a.screen===b.screen?"屏幕相同":"屏幕有变化")+"　·　"+
                           (a.sha256===b.sha256?"GPU 读回相同":"GPU 读回有变化");
  } catch (error) {
    if (revision!==version) return;
    $("match").textContent="";
    $("error").textContent="原始记录读取失败。"+error.message;
  }
}
choose("Starfall");
</script>
</body>
</html>"""


if __name__ == "__main__":
    raise SystemExit(main())
