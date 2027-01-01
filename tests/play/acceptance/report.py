"""Replay eight local PLFIRST runs and write a self-contained Windows comparison.

--reference contains the two original development runs under Starfall/ and
Starport/. --starfall and --starport point directly at the changed development
runs. Each --*-player directory contains offline.json and <game>/play/.
Repeat --failed for unsuccessful attempts, which are listed separately.
--retry FIRST REPEAT checks an additional pair of changed-player runs with
<game>/comparison.json, including a failed frame check and a full repeat.
--out must be a new .html file outside all evidence directories.
Requires the repository's play.py, frames.py and evidence.py. Neither generation
nor viewing starts a game, opens a package or contacts a service.
"""

import argparse
from base64 import b64encode
from hashlib import sha256
import json
from pathlib import Path
import re
import sys
import zlib

sys.path.insert(0, str(Path(__file__).resolve().parent))
import frames
import play
from frames import require


CASES = {"swappedReceipt", "foreignPinAndReceipt", "missingGame",
         "badContent", "foreignTheme", "debugSymbols"}
SLOTS = (("development", "original"), ("development", "changed"),
         ("shipping", "original"), ("shipping", "changed"))


def read_json(path, expected=None):
    raw = path.read_bytes()
    digest = sha256(raw).hexdigest()
    require(expected is None or digest == expected, f"changed {path.name}")
    return json.loads(raw, object_pairs_hook=frames.unique), digest


def read_offline(folder):
    record, digest = read_json(folder / "offline.json")
    require(record["scope"] == "same-machine" and record["ok"] is True
            and record["pairVerified"] is True and record["playRequested"] is True
            and record["quick"] is False and record["independentMachineVerified"] is False
            and record["networkDisconnectionVerified"] is False
            and set(record["games"]) == set(frames.SIZES), "expected full same-machine offline pair")
    return record["games"], digest


def check_player(offline, report, digest):
    games, offline_digest = offline
    item = games[report["game"]]
    attempt = item["play"]
    identity = report["identity"]
    # offline.json uses package-relative names. play.json lists license basenames.
    licenses = {"licenses/" + k: v for k, v in identity["licenses"].items()}
    require(item["originalVerified"] is True and item["pin"] == report["pin"]
            and item["identity"] == dict(identity, licenses=licenses, game=report["game"],
                                         variant=report["variant"])
            and item["recovered"] == report["package"] and attempt["sha256"] == digest
            and attempt["driverExit"] == attempt["returncode"] == 0
            and attempt["inputs"] == len(report["inputs"]) and attempt["frames"] == len(report["frames"])
            and all(attempt[k] == report[k] for k in ("pid", "query", "queryAgain")),
            "shipping recovery and play records disagree")
    rejected = item["rejections"]
    require(len(rejected) == len(CASES) and {r["case"] for r in rejected} == CASES
            and all(r["reason"] == r["expected"] ==
                    ("receipt pin" if r["case"] == "swappedReceipt" else "deployed files")
                    for r in rejected), "incomplete rejection evidence")
    return dict(sha256=offline_digest, rejected=[r["case"] for r in rejected])


def check_queries(report, trace):
    replies = [s["replies"] for s in trace["steps"] if s["action"] == "query"]
    require(replies == [report["query"], report["queryAgain"]], "query trace mismatch")
    for values in replies:
        if report["profile"] == "shipping":
            require(values == [0, 0, 0, 0], "shipping query accepted")
        else:
            require(len(values) == 4 and values[0] == 0x4E4F5601 and values[1] > 0
                    and values[2:] == [0, 0], "invalid development query")


def snapshots(folder, report, observations, payloads):
    """Bundle original P6 files byte for byte, including headers. No image conversion."""
    pending = []
    result = {}
    clicks = iter(report["inputs"])
    for event in frames.steps(report["game"], False):
        if isinstance(event, tuple):
            click = next(clicks)
            pending.append({k: click[k] for k in ("name", "x", "y", "downNs", "upNs", "capture", "uncapture")})
            continue
        item = report["frames"][event]
        observation = observations[event]
        digest = observation["sha256"]
        raw = (folder / item["file"]).read_bytes()
        require(sha256(raw).hexdigest() == item["sha256"] == digest, f"changed PPM at {event}")
        if digest not in payloads:
            payloads[digest] = b64encode(zlib.compress(raw, 9)).decode("ascii")
        result[event] = dict(observation, observedNs=item["observedNs"], clicks=pending)
        pending = []
    return result


def replay(folder, game, slot, base, payloads, offline=None):
    report, digest = read_json(folder / "play.json")
    require(report["game"] == game and (report["profile"], report["variant"]) == slot
            and report["quick"] is False, f"expected complete {game} {slot}")
    host = play.recheck(folder)
    pixels = frames.verify(folder, base)
    require(digest == host["playSha256"] == pixels["playSha256"], "play.json changed during review")
    trace, _ = read_json(folder / "trace.json", host["host"]["trace"])
    check_queries(report, trace)
    player = check_player(offline, report, digest) if offline else None
    source = report["identity"]
    require(source["purpose"] == "desktop-acceptance" and source["mode"] == "managed",
            "expected managed desktop acceptance")
    identity = {key: source[key] for key in ("kit", "sdkSha256", "gameDll", "hostBuild", "contentBuild")}
    require(all(re.fullmatch("[0-9a-f]{64}", v) for v in identity.values()), "bad build digest")
    shots = snapshots(folder, report, pixels["frames"], payloads)
    return dict(profile=slot[0], variant=slot[1], system=report["system"], utc=report["utc"],
                size=report["size"], playSha256=digest, pin=report["pin"], host=host["host"],
                identity=identity, project=source["project"], query=[report["query"], report["queryAgain"]],
                comparison=pixels.get("comparison"), player=player, frames=shots)


def check_matrix(games):
    runs = [run for group in games.values() for run in group]
    require(len({r["pin"] for r in runs}) == len(runs), "reused receipt")
    for field in ("kit", "sdkSha256"):
        require(len({r["identity"][field] for r in runs}) == 1, f"mixed {field}")
    for group in games.values():
        original, trial, packaged, changed = group
        require(all(r["comparison"]["playSha256"] == original["playSha256"] for r in group[1:]),
                "development reference changed during review")
        require(original["project"] == packaged["project"] and trial["project"] == changed["project"],
                "development and shipping sources differ")
        require(play.TRIAL not in original["project"] and play.TRIAL in trial["project"],
                "wrong TrialChange.cs variants")
        for a, b in ((original, trial), (packaged, changed)):
            require(a["identity"]["contentBuild"] == b["identity"]["contentBuild"]
                    and a["identity"]["gameDll"] != b["identity"]["gameDll"],
                    "expected changed game code with unchanged content")
    return dict(runs=len(runs), frames=sum(len(r["frames"]) for r in runs),
                clicks=sum(len(f["clicks"]) for r in runs for f in r["frames"].values()),
                edges=sum(r["host"]["edges"] for r in runs),
                rejections=sum(len(r["player"]["rejected"]) for r in runs if r["player"]))


def failure(folder, games):
    report, digest = read_json(folder / "play.json")
    game = report["game"]
    slot = (report["profile"], report["variant"])
    require(report["ok"] is False and report["pin"] == games[game][SLOTS.index(slot)]["pin"],
            "failure must match a successful package")
    clicks = report["inputs"]
    return dict(game=game, slot=SLOTS.index(slot), utc=report["utc"], sha256=digest,
                reason=report["error"]["reason"], last=clicks[-1]["name"] if clicks else None)


def review_retry(folders, reference, games):
    """Replay both independent rounds without counting either as a matrix row."""
    seen = {r["playSha256"] for group in games.values() for r in group}
    rounds = []
    for folder in folders:
        offline = read_offline(folder)
        rows = []
        for game, group in games.items():
            path = folder / game / "play"
            report, digest = read_json(path / "play.json")
            check = play.recheck(path)
            require(digest not in seen and digest == check["playSha256"]
                    and report["game"] == game and report["pin"] == group[3]["pin"]
                    and report["variant"] == "changed" and report["profile"] == "shipping"
                    and report["quick"] is False, "expected another run of the same changed player")
            seen.add(digest)
            check_queries(report, read_json(path / "trace.json", check["host"]["trace"])[0])
            check_player(offline, report, digest)
            comparison, saved = read_json(folder / game / "comparison.json")
            reason = None
            try:
                current = frames.verify(path, reference / game)
            except ValueError as error:
                reason = str(error)
                require(comparison == dict(ok=False, stage="frames",
                                            error=dict(code="frame_mismatch", reason=reason)),
                        "could not reproduce recorded frame failure")
            else:
                require(current["playSha256"] == digest
                        and current["comparison"]["playSha256"] == group[0]["playSha256"]
                        and comparison == dict(ok=True, stage="frames", result=json.loads(json.dumps(current))),
                        "independent frame review differs")
            rows.append(dict(game=game, playSha256=digest, comparisonSha256=saved,
                             reason=reason, frames=check["frames"], clicks=check["inputs"]))
        rounds.append(dict(offlineSha256=offline[1], rows=rows))
    if rounds:
        require(any(r["reason"] for r in rounds[0]["rows"])
                and not any(r["reason"] for r in rounds[1]["rows"]), "expected failed then successful pair")
    return rounds


def collect(args):
    packages = (read_offline(args.original_player), read_offline(args.changed_player))
    payloads = {}
    games = {}
    for game, trial in (("Starfall", args.starfall), ("Starport", args.starport)):
        base = args.reference / game
        folders = (base, trial, args.original_player/game/"play", args.changed_player/game/"play")
        games[game] = [replay(folder, game, slot, base if i else None, payloads,
                              packages[i-2] if i >= 2 else None)
                       for i, (folder, slot) in enumerate(zip(folders, SLOTS, strict=True))]
    totals = check_matrix(games)
    failures = [failure(path, games) for path in args.failed]
    require(len({f["sha256"] for f in failures}) == len(failures), "duplicate failure")
    rounds = review_retry(args.retry, args.reference, games)
    for group in games.values():
        for run in group:
            run["trialSha256"] = run.pop("project").get(play.TRIAL)
    return dict(games=games, totals=totals, failures=failures, retries=rounds, ppm=payloads)


def render(data):
    # Embedded records are data, never markup. No external assets or absolute paths.
    serialized = json.dumps(data, ensure_ascii=False, allow_nan=False, separators=(",", ":"))
    return HTML.replace("@@DATA@@", serialized.replace("<", r"\u003c")).encode("utf-8")


def main():
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    for name in ("reference", "starfall", "starport", "original-player", "changed-player", "out"):
        parser.add_argument("--" + name, required=True, type=Path)
    parser.add_argument("--failed", action="append", type=Path, default=[])
    parser.add_argument("--retry", metavar=("FIRST", "REPEAT"), type=Path, nargs=2, default=[])
    args = parser.parse_args()
    try:
        out = args.out.resolve()
        require(out.suffix.lower() == ".html" and not args.out.is_symlink() and not out.exists(),
                "use a new .html file")
        for source in (args.reference, args.starfall, args.starport,
                       args.original_player, args.changed_player, *args.failed, *args.retry):
            require(not out.is_relative_to(source.resolve()), "keep output outside evidence directories")
        data = collect(args)
        page = render(data)
        out.parent.mkdir(parents=True, exist_ok=True)
        with out.open("xb") as stream:
            stream.write(page)
        result = dict(path=str(out), sha256=sha256(page).hexdigest(), bytes=len(page), scope="same-machine",
                      captureFailures=len(data["failures"]), independentRounds=len(data["retries"]),
                      frameFailures=sum(bool(r["reason"]) for p in data["retries"] for r in p["rows"]),
                      **data["totals"])
    except (OSError, ValueError, KeyError, TypeError, IndexError, RecursionError, OverflowError) as error:
        print(json.dumps(dict(ok=False, stage="report", error=str(error))))
        return 2
    print(json.dumps(dict(ok=True, stage="report", result=result), ensure_ascii=False))
    return 0


HTML = r"""<!doctype html>
<html lang="zh-CN">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<meta http-equiv="Content-Security-Policy"
      content="default-src 'none'; script-src 'unsafe-inline'; style-src 'unsafe-inline'; base-uri 'none'; form-action 'none'">
<title>星潮与星港 · Windows 实机对照 | NovaEngine</title>
<style>
*{box-sizing:border-box}
:root{color-scheme:dark;--bg:#0c121b;--panel:#131d2a;--line:#2a394c;--ink:#edf3fa;--sub:#a4b5c9;
      --cyan:#68e6d4;--warm:#ffaf77;--mono:Consolas,monospace}
body{margin:0;background:var(--bg);color:var(--ink);font:14px/1.65 "Segoe UI","Microsoft YaHei UI",sans-serif}
main{max-width:1400px;margin:auto;padding:0 clamp(14px,3vw,48px) 36px}
header,.row,.bar,.controls,.counts,.title,.status,.caption,.menu{display:flex;align-items:center;gap:12px;flex-wrap:wrap}
header,.bar,.title,.status,.caption,.menu{justify-content:space-between}
header{padding:16px 0;border-bottom:1px solid var(--line);font-size:13px;color:var(--sub)}
.brand{font:700 13px var(--mono);color:var(--cyan);letter-spacing:.13em}
.mark{display:inline-block;width:8px;height:8px;border-radius:50%;background:var(--cyan);margin-right:8px}
h1,h2,h3,p{margin:0}h1{font-size:clamp(24px,2.3vw,34px);letter-spacing:.03em}h2{font-size:18px}h3{font-size:15px}
.title{padding:18px 0 20px}.sub,.counts,.fine,summary,.caption,footer,p{color:var(--sub)}
.counts{gap:clamp(12px,2vw,32px);font-size:12px}.counts strong{display:block;color:var(--ink);font:600 24px var(--mono)}
button,select,a{cursor:pointer;color:inherit;font:inherit;border:1px solid var(--line);border-radius:7px;
                background:var(--panel);padding:7px 12px;text-decoration:none}
button:focus-visible,select:focus-visible,summary:focus-visible,a:focus-visible{outline:2px solid var(--warm);outline-offset:2px}
button:hover:not(:disabled),a:hover,select:hover{border-color:var(--cyan)}
button:disabled{opacity:.4;cursor:default}button[aria-pressed=true]{color:#081b21;background:var(--cyan);border-color:var(--cyan)}
.tabs{display:flex;gap:6px}.tabs button{font-weight:650;padding:8px 18px}.tabs small{font:12px var(--mono);margin-left:9px}
.controls label,.fine,.caption,.status{font-size:12px}
.bar{padding:12px;background:#111b28;border:1px solid var(--line);border-radius:11px}
.menu{margin:16px 0 10px}.menu .row{gap:8px}.menu button{padding:4px 13px}
#position{font:14px var(--mono);color:var(--sub)}#compare{max-width:100%}
#steps{display:grid;gap:4px;grid-template-columns:repeat(auto-fit,minmax(67px,1fr))}
#steps button{padding:6px 2px;font-size:13px;line-height:1.4}
#steps small{display:block;font:11px var(--mono);opacity:.8;margin-bottom:3px}
.status{padding:10px 0;color:var(--sub)}#match{color:var(--cyan)}#focus{font-weight:600}
.panes{display:grid;grid-template-columns:repeat(2,minmax(0,1fr));gap:14px}
article{--accent:var(--cyan);background:var(--panel);border:1px solid var(--line);border-radius:10px;overflow:hidden}
article+article{--accent:var(--warm)}
.letter{color:var(--accent);font:700 15px var(--mono);padding-right:8px}
article .bar{border:none;padding:10px 14px;background:none}
.shot{border:0;border-radius:0;display:grid;grid-template-columns:minmax(0,1fr);place-items:center;background:#070d14;width:100%;padding:0}
.shot canvas{max-width:100%;height:auto;display:block}.shot:not(:disabled){cursor:zoom-in}
.port .shot canvas{max-height:clamp(350px,57vh,720px);width:auto;object-fit:contain}
.caption{padding:7px 14px}.caption a{padding:2px 7px}.metric{padding:0 14px 8px;font-size:15px;font-weight:600}
.metric i{display:inline-block;height:12px;width:12px;border-radius:2px;margin-right:7px}
.events{border-top:1px solid var(--line);margin:0 14px;padding:10px 0;min-height:48px}
.events p+p{margin-top:6px}.events b{color:var(--ink);font-weight:500}.events small{display:block;font:12px/1.6 var(--mono)}
details{border-top:1px solid var(--line);padding:10px 14px}summary{cursor:pointer}
pre,code{font:12px/1.7 var(--mono);white-space:pre-wrap;overflow-wrap:anywhere}
pre{margin:8px 0 0}.notes{margin-top:16px;display:grid;grid-template-columns:repeat(2,minmax(0,1fr));gap:20px}
.notes h3{margin-bottom:6px}.notes p+p{margin-top:5px}.warn{color:var(--warm)}
#failure code{display:block;margin:4px 0;color:var(--sub)}footer{margin-top:16px;font-size:12px;border-top:1px solid var(--line);padding-top:12px}
dialog{background:var(--panel);border:1px solid var(--line);border-radius:10px;padding:10px;max-width:96vw;max-height:96vh}
dialog::backdrop{background:#03080edb}dialog .menu{margin:0 0 10px}.native{max-width:90vw;max-height:78vh;overflow:auto}
#full{display:block;image-rendering:pixelated}
@media(max-width:780px){
 .panes,.notes{grid-template-columns:1fr}.title{padding:12px 0}.counts{width:100%;justify-content:space-between;gap:6px}
 .counts strong{font-size:20px}.tabs{width:100%}.tabs button{flex:1;padding:8px}.controls{width:100%}
 .controls select{flex:1;min-width:0}#steps{grid-template-columns:repeat(5,1fr)}.port #steps{grid-template-columns:repeat(4,1fr)}
 .menu{gap:6px}#focus{font-size:13px}.hint{display:none}
}
</style>
</head>
<body>
<main>
<header><span class="brand">NOVAENGINE &nbsp; / &nbsp; PLAY 012</span>
<span><i class="mark"></i>本机 Windows · D3D12 · 主题 p　<span class="warn">异机断网复验待做</span></span></header>
<div class="title">
  <div><h1>双游戏实机对照</h1><p>同版 SDK · 2 场原作开发基线与 6 场试改及发行实测</p></div>
  <div class="counts" id="totals"></div>
</div>
<noscript>需要启用本地 JavaScript 才能读取嵌入的 PPM 原件。</noscript>
<div class="bar">
  <div class="tabs" role="group" aria-label="游戏">
    <button id="Starfall">星潮<small>STARFALL</small></button>
    <button id="Starport">星港<small>STARPORT</small></button>
  </div>
  <div class="controls"><label for="compare" class="sub">对照组</label>
    <select id="compare">
      <option>开发包　原作 → 试改</option><option>发行包　原作 → 试改</option>
      <option>原作　　开发 → 发行</option><option>试改　　开发 → 发行</option>
    </select>
    <button id="keyshot">定位试改帧</button>
  </div>
</div>
<div class="menu">
  <div class="row"><h2 id="stage" aria-live="polite"></h2><span id="position"></span></div>
  <div class="row"><span class="fine hint">← → 切换采样帧</span>
    <button id="prev" aria-label="上一帧">←</button><button id="next" aria-label="下一帧">→</button></div>
</div>
<nav aria-label="采样帧" id="steps"></nav>
<div class="status"><span id="focus"></span><span id="match"></span></div>
<div id="error" role="alert" class="warn"></div>
<div class="panes" id="panes"></div>
<template id="pane">
  <article>
    <div class="bar"><h3><span class="letter"></span><span class="name"></span></h3><span class="stamp fine sub"></span></div>
    <button class="shot" title="查看原始尺寸"><canvas></canvas></button>
    <div class="caption"><span class="source"></span><a>保存原始 PPM</a></div>
    <div class="metric"></div>
    <div class="events"></div>
    <details><summary>运行环境、回执与文件摘要</summary><pre></pre></details>
  </article>
</template>
<div class="notes">
  <section><h3>怎样读图</h3><p id="method"></p>
    <p>两次运行按操作阶段配对，采样时间各自从启动计起。点击记录依次列出按下和松开的回执序号、宿主帧号与呈现序号。点击画面查看原始尺寸。</p>
  </section>
  <section><h3>证据范围</h3>
    <p>每份发行包恢复后都复跑全流程。每包的错配回执、错配固定摘要与回执、缺失游戏文件、内容损坏、串用主题和附带调试符号六项均按预期被拒绝。发行版两次开发查询均返回全零。</p>
    <p class="warn">只覆盖本机隔离环境。异机运行和物理断网尚未验证。</p>
    <div id="failure"></div>
    <div id="retry"></div>
  </section>
</div>
<footer>PLFIRST-02 / 03　·　用 play.py 复核输入及呈现日志，用 frames.py 对照开发原作逐帧验图。页面内嵌原始 P6 文件，浏览时按原尺寸解压，所有 SHA-256 均可展开查看。<br>
<code id="sdk"></code></footer>
</main>
<dialog id="zoom"><div class="menu"><strong id="zoomTitle"></strong><button id="close">关闭　Esc</button></div>
<div class="native"><canvas id="full"></canvas></div></dialog>
<script type="application/json" id="evidence">@@DATA@@</script>
<script>
"use strict";
const el = id => document.getElementById(id);
const {games, totals, failures, retries, ppm} = JSON.parse(el("evidence").textContent);
const names = {Starfall:"星潮",Starport:"星港"};
const slots = ["开发包 · 原作", "开发包 · 试改", "发行包 · 原作", "发行包 · 试改"];
const pairs = [[0,1],[2,3],[0,2],[1,3]];
const stages = {
  title:"标题",left:"左道",right:"右道",paused:"暂停",frozen:"静止",resumed:"继续",
  wave3:"第 3 波",wave4:"第 4 波",wave5:"第 5 波",wave6:"第 6 波",wave7:"第 7 波",wave8:"第 8 波",
  collected:"集齐",won:"获胜",replay:"重玩",ground_en:"地面英文",ground_zh:"地面中文",air_zh:"空中中文",
  air_en:"空中英文",descending:"下降",landed:"落稳",relaunch:"再升空"
};
const actions = {launch:"启动",chinese:"切中文",english:"切英文",land:"降落",relaunch:"再升空",
                 pause:"暂停",resume:"继续",replay:"重玩"};
const number = n => String(n).padStart(2,"0");
const sec = ns => (ns/1e9).toFixed(3)+" s";
const hex = rgb => "#"+rgb.map(v=>v.toString(16).padStart(2,"0")).join("").toUpperCase();
const timestamp = utc => new Date(utc).toISOString().slice(0,19).replace("T"," ")+" UTC";
let game, keys, index, generation = 0;
const panes = ["A","B"].map(letter=>{
  const pane = el("pane").content.firstElementChild.cloneNode(true);
  el("panes").append(pane);
  const find = selector=>pane.querySelector(selector);
  find(".letter").textContent = letter;
  return find;
});
for (const [key,label] of Object.entries({runs:"完整运行",frames:"采样帧",clicks:"点击",edges:"输入回执",rejections:"异常拒绝"})) {
  const item = document.createElement("div");
  const count = document.createElement("strong");
  count.textContent = totals[key];
  item.append(count,label);
  el("totals").append(item);
}
const installation = games.Starfall[0].identity;
el("sdk").textContent = "SDK  "+installation.sdkSha256+"\nKit  "+installation.kit;
for (const f of failures) {
  const text = document.createElement("p");
  const detail = document.createElement("code");
  const reason = f.reason==="game window lost ownership, visibility or foreground"
    ? "窗口失去归属、可见性或前台状态" : f.reason;
  text.textContent = names[f.game]+" · "+slots[f.slot]+" 的另一次采集在 "+(f.last||"首次点击前")+
    " 中断，"+reason+"。中断记录单列，完整复跑计入上方统计。";
  detail.textContent = timestamp(f.utc)+"\nplay.json  "+f.sha256;
  el("failure").append(text,detail);
}
if (retries.length) {
  const note=document.createElement("p"), details=document.createElement("details");
  const summary=document.createElement("summary"), record=document.createElement("pre");
  const lines=[], errors=[];
  for (const [i,round] of retries.entries()) {
    lines.push("第 "+(i+1)+" 轮　offline.json  "+round.offlineSha256);
    for (const r of round.rows) {
      lines.push(names[r.game]+"　"+r.frames+" 帧 / "+r.clicks+" 次点击　"+(r.reason||"通过"),
                 "play.json  "+r.playSha256,"comparison.json  "+r.comparisonSha256);
      if (r.reason) {
        const title=/^ground_en: STARPORT RGB .*got (\d+) pixels .*expected (\d+)\.\./.exec(r.reason);
        errors.push(names[r.game]+(title?"英文标题命中 "+title[1]+" 像素，低于下限 "+title[2]:r.reason));
      }
    }
  }
  note.textContent="另有两轮同机独立复验，单独计数。首轮"+errors.join("、")+
    "。原因待查。相同试改发行包按原标准整组重跑，两款均通过。";
  summary.textContent="独立复验明细与摘要";
  record.textContent=lines.join("\n");
  details.append(summary,record);
  el("retry").append(note,details);
}

async function unpack(shot, size) {
  if (!globalThis.DecompressionStream) throw Error("当前浏览器缺少 DecompressionStream 解压支持");
  const encoded = Uint8Array.from(atob(ppm[shot.sha256]), c=>c.charCodeAt(0));
  const stream = new Blob([encoded]).stream().pipeThrough(new DecompressionStream("deflate"));
  const raw = new Uint8Array(await new Response(stream).arrayBuffer());
  const [width,height] = size;
  const header = "P6\n"+width+" "+height+"\n255\n";
  if (raw.length!==header.length+width*height*3 ||
      String.fromCharCode(...raw.subarray(0,header.length))!==header) throw Error("原始 PPM 尺寸或头部不符");
  if (globalThis.crypto?.subtle) {
    const hash = new Uint8Array(await crypto.subtle.digest("SHA-256",raw));
    if (hex(Array.from(hash)).slice(1).toLowerCase()!==shot.sha256) throw Error("原始 PPM 摘要不符");
  }
  const image = new ImageData(width,height);
  for (let src=header.length, dst=0;src<raw.length;src+=3,dst+=4) {
    image.data[dst]=raw[src]; image.data[dst+1]=raw[src+1]; image.data[dst+2]=raw[src+2]; image.data[dst+3]=255;
  }
  return {image,raw};
}
function paint(canvas,image) {
  canvas.width=image.width;
  canvas.height=image.height;
  canvas.getContext("2d").putImageData(image,0,0);
}
function showInputs(target,clicks) {
  target.replaceChildren();
  if (!clicks.length) {
    const note = document.createElement("p");
    note.textContent = index ? "距上次采样无新增点击" : "启动后的首次采样，还未点击";
    target.append(note);
  }
  for (const click of clicks) {
    const p = document.createElement("p");
    const title = document.createElement("b");
    const detail = document.createElement("small");
    const action = click.name.startsWith("lane") ? (click.x===336?"左移":"右移") :
      (game==="Starport" && click.name==="launch" ? "升空" : actions[click.name]);
    title.textContent = action+" ("+click.x+", "+click.y+")";
    const edge = r=>"#"+r.serial+" / 帧 "+r.frame+" / 呈现 "+r.present;
    detail.textContent = "按下 "+edge(click.capture)+"　松开 "+edge(click.uncapture);
    p.append(title,"　+"+sec(click.downNs),detail);
    target.append(p);
  }
}
function metric(out,f) {
  out.replaceChildren();
  if (f.accentRgb) {
    const chip = document.createElement("i");
    chip.style.background=hex(f.accentRgb);
    out.append(chip,hex(f.accentRgb)+"　·　"+f.button+"　·　水晶 "+f.crystals);
  } else if (f.windowY!==undefined) {
    out.textContent = "舷窗 Y "+f.windowY+" px　·　提升 "+f.liftPx.toFixed(1)+" px　·　"+f.language+" / "+f.action;
  } else {
    out.textContent = (f.lane==="L"?"左道":"右道")+"　·　水晶 "+f.crystals+" / 8　·　生命 "+f.lives+
                      "　·　护盾开启　·　约 "+f.progressSeconds+" s";
  }
}
function details(run,f) {
  const h=run.host, i=run.identity;
  const lines = [
    timestamp(run.utc), run.system+" · GPU "+h.gpuVendor.toString(16)+":"+h.gpuDevice.toString(16),
    "首帧 "+h.firstPresentedSize.join(" × ")+"　采样窗口 "+run.size.join(" × "),
    "宿主帧 "+h.samples+"　点击 "+h.edges/2+"　输入回执 "+h.edges,
    "开发查询 "+run.query.map(v=>"["+v.join(", ")+"]").join(" → "),
  ];
  if (f.jetPixels!==undefined) lines.push("喷焰检测区 "+f.jetPixels+" px"+(f.residualPixels===0?"　落地残留 0 px":""));
  if (f.colorDrift) lines.push("首帧通道最大漂移 "+f.colorDrift.maxChannelDelta+"，见 frames.py 对照规则");
  if (run.player) lines.push("恢复前拒绝 "+run.player.rejected.join(", "),"offline.json  "+run.player.sha256);
  lines.push("","SHA-256","PPM 原件  "+f.sha256,"稳定区域  "+f.stableSha256,"receipt.json  "+run.pin,
             "play.json  "+run.playSha256,"trace.json  "+h.trace,"stdout.log  "+h.stdout,"stderr.log  "+h.stderr,
             "Game.dll  "+i.gameDll,"hostBuild  "+i.hostBuild,"contentBuild  "+i.contentBuild);
  if (run.trialSha256) lines.push("TrialChange.cs  "+run.trialSha256);
  return lines.join("\n");
}
function panel(find,slot,key) {
  const run=games[game][slot], f=run.frames[key];
  const button=find(".shot"), link=find("a"), canvas=find("canvas");
  if (link.href) URL.revokeObjectURL(link.href);
  link.removeAttribute("href");
  link.hidden=true;
  button.disabled=true;
  button.onclick=null;
  [canvas.width,canvas.height]=run.size;
  const title = names[game]+" · "+slots[slot]+" · "+stages[key];
  button.setAttribute("aria-label",title+"，查看原尺寸");
  find(".name").textContent=slots[slot];
  find(".stamp").textContent="采样 +"+sec(f.observedNs);
  find(".source").textContent=key+".ppm　·　"+run.size.join(" × ");
  find("pre").textContent=details(run,f);
  metric(find(".metric"),f);
  showInputs(find(".events"),f.clicks);
  return unpack(f,run.size).then(({raw,image})=>()=>{
    paint(canvas,image);
    link.href=URL.createObjectURL(new Blob([raw],{type:"image/x-portable-pixmap"}));
    link.download=[game,run.profile,run.variant,key].join("-")+".ppm";
    link.hidden=false;
    button.disabled=false;
    button.onclick=()=>{
      el("zoomTitle").textContent=title+"　"+run.size.join(" × ");
      paint(el("full"),image);
      el("zoom").showModal();
    };
  });
}
async function show(n) {
  const version=++generation;
  index=Math.max(0,Math.min(n,keys.length-1));
  const key=keys[index], pair=pairs[el("compare").selectedIndex];
  const [a,b]=pair.map(i=>games[game][i].frames[key]);
  el("error").textContent="";
  el("stage").textContent=names[game]+" / "+stages[key];
  el("position").textContent=number(index+1)+" / "+number(keys.length);
  el("prev").disabled=index===0;
  el("next").disabled=index===keys.length-1;
  [...el("steps").children].forEach((btn,i)=>btn.setAttribute("aria-pressed",i===index));
  el("match").textContent="正在读取原件";
  const match=(a.colorDrift||b.colorDrift)?"首帧存在颜色漂移，独立校验":
      (a.stableSha256===b.stableSha256?"稳定区域逐像素一致":"稳定区域有差异");
  let summary;
  if (a.windowY!==undefined) {
    const delta=b.liftPx-a.liftPx;
    summary="B 相对 A 提升量 "+(delta>0?"+":"")+delta.toFixed(1)+" px";
    if (key==="landed") summary+="　·　两次落地均无残焰";
  } else if (a.accentRgb) {
    summary="强调色 "+hex(a.accentRgb)+" → "+hex(b.accentRgb);
    if (key==="frozen") summary+="　·　两组均与暂停帧全图一致";
  } else {
    summary="水晶 "+a.crystals+" → "+b.crystals+"　·　两组均保留三颗生命与护盾";
  }
  el("focus").textContent=summary;
  try {
    const ready=await Promise.all(pair.map((slot,i)=>panel(panes[i],slot,key)));
    if (version===generation) {
      ready.forEach(draw=>draw());
      el("match").textContent=match;
    }
  } catch (error) {
    if (version===generation) {
      el("match").textContent="";
      el("error").textContent="读取画面失败。"+error.message;
    }
  }
}
function choose(name) {
  game=name;
  keys=Object.keys(games[game][0].frames);
  for (const id of Object.keys(games)) el(id).setAttribute("aria-pressed",id===game);
  document.body.classList.toggle("port",game==="Starport");
  el("steps").replaceChildren();
  keys.forEach((key,i)=>{
    const button=document.createElement("button"), order=document.createElement("small");
    order.textContent=number(i+1);
    button.append(order,stages[key]);
    button.title=key+".ppm";
    button.onclick=()=>show(i);
    el("steps").append(button);
  });
  el("method").textContent=game==="Starfall"
    ?"标题强调色取自 (480, 311)。对照标题时排除色条、两颗星和悬浮飞船，战斗中对照固定 HUD。暂停后整帧保持至少 400 ms，继续后收齐八颗水晶，获胜再玩时计数归零。"
    :"舷窗 Y 自上向下计量，提升量取 367.2 px 减去 Y。原作和试改完全升空的目标分别为 144 和 129.6 px，悬浮允许 ±3 px。稳定区域避开火箭、尾焰与粒子。";
  return show(keys.indexOf(game==="Starfall"?"title":"air_zh"));
}
for (const id of Object.keys(games)) el(id).onclick=()=>choose(id);
el("compare").onchange=()=>show(index);
el("keyshot").onclick=()=>choose(game);
el("prev").onclick=()=>show(index-1);
el("next").onclick=()=>show(index+1);
el("close").onclick=()=>el("zoom").close();
document.addEventListener("keydown",event=>{
  if (event.target.tagName==="SELECT"||el("zoom").open||event.ctrlKey||event.metaKey||event.altKey) return;
  if (event.key==="ArrowLeft"||event.key==="ArrowRight") {
    event.preventDefault();
    show(index+(event.key==="ArrowLeft"?-1:1));
  }
});
choose("Starfall");
</script>
</body>
</html>"""


if __name__ == "__main__":
    raise SystemExit(main())
