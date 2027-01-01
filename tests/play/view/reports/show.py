"""Build the S3 bilingual-game highlights from sealed desktop result directories.

--roots accepts one combined parent or several parents containing case-game-profile
directories. --out must be a new external HTML file. Only the S3 data adapter is
game-specific. report.py owns the flat manifests, byte transport and viewer.
"""

import argparse
from collections import Counter
from hashlib import sha256
import importlib.util
import json
from pathlib import Path
import tempfile


SPEC = importlib.util.spec_from_file_location("view_report", Path(__file__).with_name("report.py"))
viewer = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(viewer)
require = viewer.require
CASES = (
    "flight-Starfall-preview", "source-Starfall-preview", "flight-Starfall-pack",
    "port-Starport-preview", "source-Starport-preview", "plume-Starport-preview",
    "order-Starport-preview", "text-Starport-preview", "list-Starport-preview",
    "plume-Starport-pack", "order-Starport-pack",
)
SIZES = ((1080, 1800), (393, 853), (1080, 2400), (720, 1600), (768, 1024))
SCENES = {"Hangar": "机库", "Playing": "飞行中", "Recovery": "恢复页", "Won": "胜利",
          "Paused": "暂停", "Lost": "失利"}
GAME = {"Starfall": "星潮 · Starfall", "Starport": "星港 · Starport"}
SECTIONS = {"source": "Agent · 定位、调值与撤销", "port": "升空按钮与换肤", "plume": "连续尾焰",
            "order": "标题画序与命中", "text": "中文多行与裁剪", "list": "列表末尾与复用"}


def locate(roots):
    paths = {}
    for root in roots:
        root = viewer.local(root)
        viewer.regular(root, directory=True)
        found = False
        for name in CASES:
            candidate = root / name
            if candidate.exists():
                viewer.regular(candidate, directory=True)
                require(name not in paths, f"duplicate case {name}")
                paths[name] = candidate
                found = True
        require(found, f"no S3 cases in {root.name}")
    require(set(paths) == set(CASES), f"missing cases {sorted(set(CASES)-paths.keys())}")
    return [paths[key] for key in CASES]


def json_file(path, expected=None):
    raw, pin = viewer.read(viewer.local(path), viewer.MAX_MANIFEST, expected)
    return json.loads(raw, object_pairs_hook=viewer.distinct), pin


def signature(book, name):
    pin = book["files"][name]
    require(isinstance(pin, str) and viewer.DIGEST.fullmatch(pin), f"missing {name} digest")
    return pin


def ppm(rgba, canvas, divisor=1, phase=(0, 0)):
    """Copy RGB channels only, using the sampler's exact row and column indices."""
    w, h = canvas
    x, y = phase
    require(type(divisor) is int and divisor >= 1 and w % divisor == h % divisor == 0
            and 0 <= x < divisor and 0 <= y < divisor and len(rgba) == w*h*4, "invalid GPU byte layout")
    width, height = w//divisor, h//divisor
    header = f"P6\n{width} {height}\n255\n".encode("ascii")
    result = bytearray(len(header) + width*height*3)
    result[:len(header)] = header
    for channel in range(3):
        data = rgba[channel::4]
        if divisor > 1:
            data = b"".join(data[row*w+x:(row+1)*w:divisor] for row in range(y, h, divisor))
        result[len(header)+channel::3] = data
    return bytes(result)


def check_pixels(directory, inventory, f, start, previous):
    """Bind the screen to a readback, or explicitly retain the previous screen."""
    name = f["name"]
    require(f["file"] == name+".ppm" and name.isascii() and name.replace("-", "").isalnum()
            and not (name.upper() in ("NUL", "CON", "AUX", "PRN")
                     or name.upper().startswith(("COM", "LPT")) and name[3:].isdigit()),
            "invalid capture filename")
    size = start["width"], start["height"]
    pixels = f["file"]
    require(signature(inventory, directory.name+"/"+pixels) == f["screen"], f"{name} screen pin")
    screen, digest = viewer.read(directory / pixels, 3*size[0]*size[1]+64, f["screen"])
    status = f.get("status", "presented")
    require(status in ("presented", "rejected", "failed"), "unexpected S3 screen state")
    require((status == "rejected") == f["reject"] and (status == "failed") == (f["op"] == "withhold"),
            f"{name} window state mismatch")
    if status != "presented":
        require(previous and (f["visible"], digest) == (previous["name"], previous["screen"]),
                f"{name} lost previous image")
    if status == "rejected":
        require(not f["filename"] and not f["sha256"], "rejected frame has new GPU bytes")
        return screen, None
    gpu = f"{f['number']:04}.rgba"
    require(f["filename"] == gpu and signature(inventory, directory.name+"/"+gpu) == f["sha256"],
            f"{name} readback pin")
    canvas = start["logicalWidth"], start["logicalHeight"]
    rgba, _ = viewer.read(directory / gpu, 4*canvas[0]*canvas[1], f["sha256"])
    client = ppm(rgba, canvas, start["divisor"], (start["phaseX"], start["phaseY"]))
    require((client == screen) == (status == "presented"), f"{name} sampling mismatch")
    return screen, rgba


def check_step(f, number, prior):
    receipt = f["receipt"]
    require(f["ok"] is True and f["number"] == number, "out-of-order input")
    if f["reject"]:
        require(prior > 0 and f["lastTicket"] == prior and not any(receipt.values()), "false submission")
    else:
        require(receipt["submitted"] == receipt["presented"] == receipt["readback"] == 1
                and receipt["completion"] == f["lastTicket"] > prior
                and 0 < receipt["records"]*10 == len(f["rows"]), "incomplete frame receipt")
    if "clientUpdated" in f:
        require(f["clientUpdated"] == (not f["reject"] and f["op"] != "withhold"), "wrong window update")
    return f["lastTicket"]


def source_details(root, book, summary, frame):
    name = frame["name"]
    stages = ("initial", "edited", "undone")
    index = stages.index(name)
    def evidence(relative):
        filename = "agent/exercise/" + relative
        return json_file(root / filename, signature(book, filename))[0]
    snap = evidence(name+"-capture.json")
    pick, live = snap["selection"], summary["captures"][index]
    view = frame["view"]
    require(pick["frame"] == frame["number"] == live["frame"] and pick["submission"] == frame["lastTicket"]
            and pick["instance"] == live["instance"] and live["label"] == name and snap["view"] == view
            and live["contentRevision"] == view["revision"] and summary["screens"][index] == frame["screen"],
            "unrelated Agent observation")
    item, = [i for i in view["items"] if i["id"] == pick["instance"]]
    require(item["value"] == live["value"] and [item["placement"]] == pick["address"]["placements"],
            "wrong Agent target")
    operation = None
    if index:
        reply = evidence(stages[index-1]+"-commit/reply.json")
        operation = reply["receipt"]["operation"]
        require(reply["committed"] is True and reply["receipt"]["state"] == "committed"
                and operation == summary["operations"][index-1] == reply["plan"]["digest"],
                "wrong Agent operation")
    if name == "undone":
        require(summary["restored"] is True and summary["screens"][0] == frame["screen"]
                and live["value"] == summary["captures"][0]["value"], "undo did not restore the selection")
    field = pick["address"]["field"]
    label = {"speed": "速度", "width": "宽度"}[field]
    action = ("从原帧定位", "确认后写入", "撤销并重读")[index]
    facts = {"当前值": f"{label} {item['value']}", "放置号": item["placement"], "选择点": pick["point"]}
    if field == "speed":
        facts["半秒位移"] = f"{item['dx']} px"
    detail = {"操作": action, "生效层": "放置覆盖" if item["layer"] == "placement" else "模板字段",
              "源文件": item["file"], "字段位置": item["path"], "装入代次": live["generation"],
              "共享实例数": live["shared"], "地址": pick["address"], "实例": pick["instance"],
              "操作号": operation, "来源版本": live["sourceRevision"], "视口": pick["viewport"]}
    note = ("由确认帧定位实例与源字段。", "修改后重读同一放置，核对目的层与新值。",
            "按另一次获准操作撤销。此帧与初始画面逐字节相同。")[index]
    return dict(title=f"{action} · {label} {item['value']}", facts=facts, agent=detail, note=note)


FLIGHT = {
    "hangar": ("机库 · 出发前", None), "half-second": ("半秒后的位置", "hangar"),
    "missing": ("缺少场景，保留机库", "hangar"), "cancel": ("取消转场", "hangar"),
    "activation": ("激活失败 · 进入恢复页", "hangar"), "recover": ("恢复到新机库", "activation"),
    "launch": ("请求出战", "recover"), "complete": ("飞行场景就绪", "launch"),
    "loss-1100": ("第一局失利", "complete"), "retry": ("再次出战", "loss-1100"),
    "win-200": ("切换航道", "retry"), "pause": ("战斗暂停", "win-200"),
    "pause-redraw": ("重绘暂停页", "pause"), "resume": ("继续飞行", "pause"),
    "win-2300": ("到达最后一波", "resume"), "win-2500": ("胜利结算", "win-2300"),
    "badge-125": ("星光 · 125 ms", "win-2500"), "badge-500": ("星光 · 500 ms", "badge-125"),
    "return": ("返回机库", "hangar"), "stale": ("旧实例的迟到回包", "return"),
    "launch-again": ("开启新一局", "return"),
}


def flight(f):
    name, v, c = f["name"], f["view"], f["confirmation"]
    title = FLIGHT[name][0]
    note = ""
    facts = {"场景": SCENES.get(v["screen"], v["screen"]), "实例 / 代次": f"{v['instance']} / {v['generation']}"}
    if v["items"]:
        items = v["items"]
        if name == "half-second":
            title = f"半秒后 · {len(items)} 架飞船"
            note = "按放置号核对各架飞船离起点的距离。"
        for item in items:
            facts[f"放置 {item['placement']}"] = f"{item['speed']} px/s　位移 {item['dx']} px"
    else:
        facts.update({"水晶 / 分数": f"{v['gems']} 颗 / {v['score']} 分", "剩余生命": v["lives"],
                      "战斗时钟": f"{v['ticks']/100:g} s"})
    if name == "activation":
        note = "场景已经提交，激活阶段出错。下一次操作从恢复页返回机库。"
        facts["已提交实例"] = v["request"]["committed"]
    if name == "stale":
        facts["拒绝的旧回包"] = v["deliveries"]["rejected"]
    if name == "win-2500" or name.startswith("badge-"):
        badge = c["last"]
        if name == "win-2500":
            title = f"胜利 · {v['gems']} 颗水晶"
        note = "固定测试回执驱动星光。真实账户入账另验。"
        if name == "badge-125":
            note += " 再次送达相同事件，观察是否重复发射。"
        facts["本步请求 / 实发"] = f"{badge['requested']} / {badge['accepted']}"
        facts["存活星光"] = badge["live"]
        facts["回执处理"] = c["response"]
    return dict(title=title, note=note, facts=facts,
                fields={"请求": (v["request"] or {}).get("status"), "回合推进次数": v["advances"]})


PORT = {
    "language": ("切换到中文", None),
    "miss": ("加宽前 · 外侧松开", "language"),
    "refused": ("拒绝提交，沿用旧宽度", "miss"),
    "old-edge": ("拒绝后重试", "miss"),
    "withheld": ("GPU 成功，窗口未更新", "old-edge"),
    "withheld-miss": ("旧布局继续命中测试", "withheld"),
    "wider": ("确认展示宽按钮", "miss"),
    "old-up": ("释放旧捕获", "wider"),
    "outside": ("右侧边界松开", "wider"),
    "chinese": ("中文地面 · 准备起飞", "wider"),
    "launch": ("中文升空", "miss"),
    "air-language": ("升空中切换英文", "launch"),
    "land": ("点击降落", "air-language"),
    "restored-miss": ("撤销后再试原点", "launch"),
}
PLUME = {
    "ground": ("发射台待命", None), "chinese": ("切换中文", "ground"),
    "launch": ("点火", "chinese"), "flight-30": ("爬升 · 第 30 步", "launch"),
    "flight-121": ("尾焰 · 第 121 步", "flight-30"), "flight-240": ("尾焰 · 第 240 步", "flight-121"),
    "english": ("悬停时切英文", "flight-240"), "land": ("降落 · 停止新发射", "english"),
    "fall-1": ("下降中的余焰", "land"), "fall-4": ("落地 · 检查残留", "fall-1"),
}
ORDER = {
    "original": ("正常画序", None), "alternate": ("正常画序 · 换左标题", "original"),
    "wrong": ("故意延后左标题", "original"), "wrong-alt": ("错序 · 换左标题", "wrong"),
    "recovered": ("恢复画序", "wrong-alt"), "launch": ("恢复后点击右侧", "recovered"),
}
TEXT = {
    "two-lines": ("中文排成两行", None), "two-bottom": ("点击第二行", "two-lines"),
    "narrow-refused": ("窄布局未获展示", "two-bottom"), "old-up": ("在旧画面上松开", "two-bottom"),
    "three-lines": ("窄布局改为三行", "two-lines"), "three-3": ("点击第三行", "three-lines"),
    "clipped": ("裁剪文字末行", "three-lines"), "outside": ("点击裁剪区外", "clipped"),
    "last-visible": ("点击最后可见行", "outside"), "restored": ("恢复原宽", "two-lines"),
}
LIST = {
    "first": ("从首项开始", None), "press": ("按住首项", "first"),
    "duplicate-key": ("拒绝重复业务键", "press"), "jump": ("跳转到列表尾部", "first"),
    "stale-release": ("验证旧按压失效", "jump"), "failed-scroll": ("拒绝本次滚动", "stale-release"),
    "focus-4095": ("焦点移到末项", "jump"), "enter": ("键盘确认末项", "focus-4095"),
    "click-4095": ("重新点击末项", "enter"),
}


def plan(case, profile, canvas, frames):
    """Only presentation choices are fixed. All numbers come from the run."""
    lead = tuple(canvas) == SIZES[0]
    preview = profile == "preview"
    names = {f["name"] for f in frames}
    full = set()
    if case == "flight":
        picks = dict(FLIGHT) if preview else {k: FLIGHT[k] for k in (
            "hangar", "half-second", "complete", "pause", "win-2500", "badge-125", "return")}
        focus = "win-2500"
    elif case == "source":
        picks = {"initial": ("", None), "edited": ("", "initial"), "undone": ("", "edited")}
        focus = "edited"
    elif case == "port":
        picks = {}
        for skin in ("default", "custom"):
            keys = list(PORT) if lead and skin == "default" else ["language", "miss", "wider", "launch"]
            for key in keys:
                name = skin+"-"+key
                if key.startswith("withheld") and name not in names:
                    continue
                title, other = PORT[key]
                if skin == "custom" and key in ("language", "launch"):
                    pair = "default-"+key
                else:
                    pair = skin+"-"+other if other else None
                picks[name] = (("默认" if skin == "default" else "换肤")+" · "+title, pair)
        full.update(("custom-wider", "custom-launch"))
        focus = "custom-launch"
    elif case == "plume":
        keys = PLUME if lead and preview else ("flight-121", "flight-240", "fall-4")
        picks = {k: PLUME[k] for k in keys}
        full.add("flight-240")
        focus = "flight-240"
    elif case == "order":
        group = ("custom" if preview else "default")+"-overlap-"
        keys = ORDER if lead else ("wrong", "wrong-alt", "recovered")
        picks = {group+k: (ORDER[k][0], group+ORDER[k][1] if ORDER[k][1] else None) for k in keys}
        full.update((group+"wrong", group+"wrong-alt"))
        focus = group+"wrong-alt"
    elif case == "text":
        picks, focus = dict(TEXT), "three-lines"
    else:
        picks, focus = dict(LIST), "click-4095"
    require(not (picks.keys()-names), f"missing key observations {sorted(picks.keys()-names)}")
    return picks, full, focus


def port(frame):
    view, shown = frame["view"], frame["confirmation"]
    before = view.get("active")
    current = shown["active"]
    facts = {"语言": "中文" if view["chinese"] else "英文", "本次候选宽度": view["drawn"]["width"],
             "确认宽度": current["width"], "实际触发": {0: "无", 1: "切换语言", 2: "起降"}[view["clicked"]],
             "升空进度": f"{view['height']:.0%}", "确认版本": shown["presentedVersion"]}
    note = ""
    if frame.get("status") == "failed":
        note = "测试让新帧完成 GPU 提交与读回，暂不更新客户区。下面是窗口实拍，旧布局仍负责命中。"
    elif frame.get("status") == "rejected":
        note = "此次候选在提交前被拒，实拍仍保留前一布局。"
    elif frame["name"].endswith("-launch"):
        note = f"释放时按上次确认的宽度 {before['width']} 判断。升空后右侧改为降落按钮。"
    elif frame["name"].endswith("-old-up"):
        note = "本次释放沿用了换绑前的按压，按新布局复核捕获。"
    elif frame["name"].endswith("-wider"):
        note = "核对右侧按钮的可见宽度。只有本次展示确认后，后续输入才使用该布局。"
    return dict(note=note, facts=facts,
                fields={"当前放置": current["placement"], "按键依据版本": view["inputVersion"]})


def plume(frame, result):
    view = frame["view"]
    state = view["plume"]
    facts = {"升空进度": f"{view['height']:.0%}", "存活 / 容量": f"{state['live']} / {state['capacity']}",
             "累计发射": state["emitted"], "累计丢弃": state["dropped"]}
    sample = next((s for s in result["samples"] if "flight-"+str(s["step"]) == frame["name"]), None)
    if sample:
        require(sample["live"] == state["live"] and sample["step"] == state["steps"], "tail sample mismatch")
        facts["喷嘴左 / 右"] = f"{sample['left']} / {sample['right']} 颗"
        facts["可见粒子"] = sample["visible"]
    if frame["name"].startswith("fall-"):
        note = "降落后停止发射，旧粒子会持续到各自寿命结束。"
    else:
        note = (f"飞行共 {result['atHeight']['steps']} 个模拟步。后半段逐步核对喷嘴两侧，"
                f"左侧最少 {result['minimum'][0]} 颗，右侧最少 {result['minimum'][1]} 颗。")
    return dict(note=note, facts=facts)


def order(frame, result):
    view = frame["view"]
    group = next(g for g in result["groups"] if frame["name"].startswith(g["group"]+"-"))
    wrong = view["wrongOrder"]
    overlay = group["wrong" if wrong else "correct"]
    facts = {"皮肤": "默认" if view["skin"] == "Default" else "自定义",
             "左标题画序": "故意后绘" if wrong else "跟随按钮", "成对变化像素": overlay["changed"]}
    if overlay.get("first"):
        facts["首个冲突点"] = overlay["first"]
        facts["画面 / 命中编号"] = f"{overlay['paintTag']} / {overlay['inputTag']}"
    return dict(facts=facts, note="保持按钮位置，只替换左标题。变化数来自同组两张全幅读回中右侧按钮的覆盖区。")


def control(case, frame):
    view, confirmed = frame["view"], frame["confirmation"]
    if case == "text":
        facts = {"候选行数": view["lines"], "排版区域": f"{view['width']} × {view['height']}",
                 "文字覆盖": f"{view['coverage']} px", "累计点击": view["clicks"]}
    else:
        facts = {"展示首项": confirmed["first"], "焦点业务键": confirmed["focused"],
                 "最近激活": confirmed["lastActivated"], "累计触发": confirmed["activations"]}
    facts["确认结果"] = confirmed["status"]
    note = "保留上一画面。候选数据和当前可见内容分开核对。" if frame["reject"] else ""
    return dict(facts=facts, note=note)


def description(root, book, result, f):
    case = book["case"]
    if case == "source":
        return source_details(root, book, result, f)
    if case == "flight":
        return flight(f)
    if case == "port":
        return port(f)
    if case == "plume":
        return plume(f, result)
    if case == "order":
        return order(f, result)
    return control(case, f)


def tile(folder, frame, pixels, size, name, title, pair, details, *, gpu=False):
    status = "readback" if gpu else frame.get("status", "presented")
    key = name+"-gpu" if gpu else name
    original = key+".ppm"
    with (folder / original).open("xb") as stream:
        stream.write(pixels)
    note = details.get("note", "")
    if gpu:
        title = "全幅 · "+title
        note = "这是 GPU 原尺寸 RGB。可对照同一步的窗口实拍。"+note
    receipt = frame["receipt"]
    ordered = {k: receipt[k] for k in ("frame", "submitted", "presented", "readback", "completion")}
    event = dict(details, name=key, file=original, screen=sha256(pixels).hexdigest(),
                 title=title, size=size, status=status, note=note,
                 receipt={**ordered, **receipt}, mouse=frame["mouse"],
                 step=dict(number=frame["number"], elapsed=frame["elapsed"], ticket=frame["lastTicket"],
                           clientMouse=frame["clientMouse"], screen=frame["screen"],
                           gpuSha256=frame["sha256"], op=frame["op"],
                           windowUpdated=frame.get("clientUpdated", status not in ("failed","rejected"))))
    if pair:
        event["compare"] = pair
    if status in ("failed", "rejected"):
        event["visible"] = frame["visible"]
    return event


def collect_run(root, book, root_hash, directory, result, temp, totals):
    source = root / directory
    obs, observed_hash = json_file(source/"observed.json", signature(book, directory+"/observed.json"))
    host = {"source": "Select", "order": "Port", "plume": "Port"}.get(book["case"], book["case"].title())
    require(obs["closed"] is True and obs["exit"] == 0 and obs["case"] == host and
            all(obs[k] == book[k] for k in ("game", "profile", "buildPin", "sessionPin")),
            "unrelated or unclosed run")
    start, frames = obs["start"], obs["frames"]
    size, canvas = viewer.dimensions(obs["size"]), viewer.dimensions(obs["canvas"])
    scale = start["divisor"]
    require(size == [start["width"], start["height"]] and canvas == [start["logicalWidth"], start["logicalHeight"]]
            and [n*scale for n in size] == canvas, "unexpected canvas")
    if book["case"] == "source":
        require({c["runtimeId"] for c in result["captures"]} == {start["pid"]}, "wrong Agent process")
    else:
        require(start["pid"] == result["pid"] and len(frames) == result["frames"], "unexpected run identity")
    if directory != "client":
        require(canvas == [result["w"], result["h"]] and result["divisor"] == scale
                and result["phase"] == [start["phaseX"], start["phaseY"]], "sampling phase changed")
    profile, case = book["profile"], book["case"]
    picks, full, focus = plan(case, profile, canvas, frames)
    temp.mkdir()
    entries, names = [], set()
    previous, ticket = None, 0
    counts = Counter()
    for index, f in enumerate(frames, 1):
        name = f["name"]
        require(name not in names, "duplicate observation")
        names.add(name)
        ticket = check_step(f, index, ticket)
        counts["steps"] += 1
        counts["device"] += f["receipt"]["readback"]
        if not f["sample"]:
            require(not f.get("file") and not f["filename"], "unrecorded frame has files")
            if not f["reject"]:
                previous = None
            continue
        screen, gpu = check_pixels(source, book, f, start, previous)
        counts["samples"] += 1
        status = f.get("status", "presented")
        if status == "presented":
            previous = f
        else:
            counts[status] += 1
        if name not in picks:
            continue
        title, pair = picks[name]
        details = description(root, book, result, f)
        if f["mouse"]:
            details["facts"]["窗口坐标"] = f["clientMouse"][1:]
        if status != "presented":
            pair = f["visible"]
        entry = tile(temp, f, screen, size, name, details.get("title", title),
                     pair if pair in picks else None, details)
        entries.append(entry)
        if scale > 1 and status == "presented" and name in full:
            # The primary item always stays the actual on-screen PPM. Expose
            # a separate, clearly marked 1:1 RGB readback for a few details.
            other = pair+"-gpu" if pair in full else name
            entries.append(tile(temp, f, ppm(gpu, canvas), canvas, name, title, other, details, gpu=True))
    require({e["name"] for e in entries if e["status"] != "readback"} == set(picks),
            "an expected screen sample is unavailable")
    resolution = f"{canvas[0]} × {canvas[1]}"
    section = f"机库出战 · {result['won']} 颗水晶" if case == "flight" else SECTIONS[case]
    if directory != "client":
        section += " · "+resolution
    mode = "源工程" if profile == "preview" else "脱源包"
    run = dict(game=GAME[book["game"]], title=section, profile=mode, focus=focus, pid=start["pid"],
               facts={"画布 / 窗口": f"{resolution} / {size[0]} × {size[1]}",
                      "设备读回 / 步数": f"{counts['device']} / {counts['steps']}",
                      "窗口采样": f"{counts['samples']} 次，精选 {len(picks)} 帧",
                      "采样间距": f"{scale} px　起点 ({start['phaseX']}, {start['phaseY']})"},
               fields={"result.json": root_hash, "observed.json": observed_hash,
                       "buildPin": book["buildPin"], "sessionPin": book["sessionPin"]}, frames=entries)
    totals.update(counts)
    path = temp / "show.json"
    path.write_text(json.dumps(run, ensure_ascii=False, allow_nan=False, separators=(",", ":")),
                    encoding="utf-8", newline="\n")
    return path


def generate(roots, out):
    cases = locate(roots)
    out = viewer.local(out)
    require(out.suffix.lower() == ".html" and not out.exists() and not out.is_symlink()
            and not any(out.is_relative_to(p) for p in cases), "choose a new external .html file")
    out.parent.mkdir(parents=True, exist_ok=True)
    totals = Counter()
    pins, manifests = {}, []
    with tempfile.TemporaryDirectory(dir=out.parent) as temp:
        for root in cases:
            book, pin = json_file(root/"result.json")
            require(book["ok"] is True and root.name == "-".join(book[k] for k in ("case","game","profile")),
                    f"unexpected case {root.name}")
            pins[root.name] = pin
            if book["case"] in ("plume", "order", "port"):
                parts = {(v["w"], v["h"]): v for v in book["result"]}
                require(len(parts) == len(book["result"]) and set(parts) == set(SIZES), "incomplete viewport set")
                inputs = [(f"{w}x{h}", parts[w, h]) for w, h in SIZES]
            else:
                inputs = [("client", book["result"])]
            for directory, result in inputs:
                try:
                    manifests.append(collect_run(root, book, pin, directory, result,
                                                 Path(temp)/str(len(manifests)), totals))
                except (OSError, ValueError, KeyError, IndexError, TypeError) as error:
                    raise ValueError(f"{root.name}/{directory}: {error}") from error
        page = viewer.generate(manifests, out)
    return dict(page, inputs=pins, recorded=totals)


def main():
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument("--roots", nargs="+", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()
    try:
        result = generate(args.roots, args.out)
    except (OSError, ValueError, TypeError, KeyError, IndexError, RecursionError, OverflowError, StopIteration) as exc:
        print(json.dumps(dict(ok=False, stage="show", error=str(exc))))
        return 2
    print(json.dumps(dict(ok=True, stage="show", result=result), ensure_ascii=False))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
