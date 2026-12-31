"""RFFLOW-02 read-only witness. Reconstruct input, captures and replies from the recorded game."""
import argparse
from dataclasses import dataclass, replace
from itertools import groupby
import json
from pathlib import Path, PureWindowsPath
import re
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
try:
    import source
    from source import decode, digest, match, positive, require, same, sha, snapshot
finally:
    del sys.path[0]


# Each tuple is an expected action at the window boundary, not an action name
# supplied by the game. Never treat a frame label as evidence of a press.
KEY, DOWN, UP, F5 = 256, 513, 514, 116
ACTIONS = {
    "initial": (), "held": (DOWN,), "edited": (F5,), "released": (UP,),
    "broken": (F5,), "repaired": (F5,),
    "disabled-ready": (49,), "disabled": (DOWN, UP),
    "denied-ready": (50,), "denied-down": (DOWN,), "denied-pending": (UP,),
    "denied": (), "ready": (51,), "stale": (), "down": (DOWN,), "pending": (UP,),
    "birth": (), "duplicate": (), "sample": (), "second": (), "short": (), "retry": (),
    "fade": (), "boundary": (), "expired": (),
}
REUSE = {"short", "retry", "second"}
RELOAD = {"edited": "save", "broken": "broken", "repaired": "repair"}
TIMES = {"sample": 125000, "fade": 375000, "boundary": 500000, "expired": 501000}
POINT = (704, 262)
SCENE = source.SCENE


def _hit(view, x, y):
    """Reverse submission order, applying the actual clip and half-open bounds."""
    for n in reversed(range(len(view["rows"]))):
        row = view["rows"][n]
        if row["input"] == "Pass":
            continue
        b, c, t = row["bounds"], row["clip"], row["transform"]
        match(t, dict(m00=1, m01=0, m10=0, m11=1), "unsupported transform")
        left, top = b["x"] + t["m02"], b["y"] + t["m12"]
        if (left <= x < left + b["width"] and top <= y < top + b["height"] and
                c["x"] <= x < c["x"] + c["width"] and c["y"] <= y < c["y"] + c["height"]):
            receive = row["enabled"] and row["input"] == "Receive"
            return dict(x=x, y=y, input="Receive" if receive else "Block", row=n,
                        action=row["action"] if receive else 0, localId=str(row["localId"]))
    raise ValueError("input missed both controls")


def _layout(view, reference, version, enabled):
    match(view, dict(version=version, submission=version), "wrong published layout")
    expected = [dict(r, enabled=enabled[i // 5], enabledFlag=int(enabled[i // 5]))
                for i, r in enumerate(reference["rows"])]
    same(view["rows"], expected, "wrong bounds, control state or card")
    for k in ("bindings", "origins", "pick"):
        same(view[k], reference[k], "wrong submitted " + k)
    probes = [_hit(view, x, y) for x, y in ((680, 258), (224, 262), POINT)]
    same(view["hits"], probes, "hit record differs from displayed controls")
    require(probes[2]["localId"] == "17", "wrong right card")


@dataclass
class Player:
    mode: int = 3
    pressed: int = 0
    hover: int = 0
    request: int = 0
    pending: int = 0
    claimed: bool = False
    issued: int = 0
    attempts: int = 0
    requesting_card: int = 0
    denied_card: int = 0
    feedback: str = ""

    @property
    def enabled(self):
        return self.mode != 1, self.mode != 1 and not self.pending and not self.claimed

    def press(self, event, action, serial, shown, rejected):
        mouse = action in (DOWN, UP)
        x, y = POINT if mouse else (0, 0)
        same(event, dict(message=action if mouse else KEY, x=x, y=y, key=0 if mouse else action,
                         serial=serial, injected=1), "wrong raw input")
        if not mouse:
            self.hover = self.pressed = 0
            if action == F5:
                self.feedback = "重载失败，继续使用原画面" if rejected else "已重载工程，领取进度已保留"
                return
            self.mode = action - 48
            self.feedback = ""
            self.claimed = False
            self.request = self.pending = self.attempts = 0
            self.requesting_card = self.denied_card = 0
            return
        hit = _hit(shown, x, y)
        self.hover = int(hit["localId"]) if hit["input"] == "Receive" else 0
        if action == DOWN:
            self.pressed = self.hover
            return
        if self.pressed and self.hover == self.pressed:
            require(self.hover == 17 and self.enabled[1] and hit["action"] == 1, "unbound claim")
            self.issued += 1
            self.attempts += 1
            self.request = self.pending = self.issued
            self.requesting_card, self.denied_card = self.hover, 0
            self.feedback = "正在领取，请稍候"
            self.hover = 0
        self.pressed = 0

    def respond(self, request, accepted):
        if not request or request != self.pending:
            return False
        self.denied_card = 0 if accepted else self.requesting_card
        self.requesting_card = 0
        self.pending = 0
        self.claimed = accepted
        self.feedback = "领取成功，再选另一张卡吧" if accepted else "领取失败，点击卡片可重试"
        return accepted


def _actions(frame, player, inputs, events, shown, counts, previous):
    name = frame["name"]
    i, j = counts
    emitted = []

    def witness(kind, request, accepted, applied, reason=""):
        emitted.append(dict(frame=name, kind=kind, request=request, accepted=accepted, applied=applied, reason=reason))

    for step in ACTIONS[name]:
        issued = player.issued
        player.press(inputs[i], step, i+1, shown, name == "broken")
        i += 1
        if step == F5:
            success = name != "broken"
            witness("reload", 0, success, success, "" if success else "missing_target")
        if player.issued != issued:
            witness("request", player.pending, True, True)
    # One late response while idle, another while a different claim is pending.
    # No request number may be recycled when a mode resets the visible counters.
    if name in ("denied", "stale", "pending", "birth", "duplicate"):
        request = 2 if name in ("birth", "duplicate") else 1
        accepted = name != "denied"
        reason = {"denied": "denied", "stale": "stale", "pending": "stale", "duplicate": "duplicate"}
        witness("response", request, accepted, player.respond(request, accepted), reason.get(name, ""))
    for expected in emitted:
        event, j = events[j], j + 1
        same(event, dict(expected, qpc=event["qpc"]), name + " event")
        require(positive(event["qpc"]) and previous <= event["qpc"] <= frame["waitStartQpc"], name + " event time")
        previous = event["qpc"]
    match(frame, dict(inputCount=i, eventCount=j, pressed=player.pressed, hover=player.hover,
                      mode=player.mode, feedback=player.feedback, pending=bool(player.pending),
                      claimed=player.claimed, request=player.request), name + " state")
    return i, j


# CPU profiles of Microsoft YaHei UI, zh-CN. Two independent glyph providers
# (09 and 01) rendered the same A8 masks. For font size s, render to
# (len(text)+1)*s by 2*s, centre on the ink, and hash ordered [dx,dy,width,A]
# runs of nonzero coverage. No font service or host DLL is loaded on replay.
INK = {
    "1": (35, "8fc7ffc4dc74ee84fe1d19ac7abbf89e1043b4cd475ea4cb24caafbaf6cd0e20"),
    "2": (55, "9e71702db948462e9d507c9add2bfbb25d0d8f5a0e502447c133f7881dc09fc5"),
    "3": (57, "35cfb4147786a1cbdd7833477fd9ef90167e3a412fe9273ee715cc8eb9a493a2"),
    "F5": (84, "de93844325bb4ef795736a7aeee04042e961a458185268f52cc91e838c8dc100"),
    "R": (74, "1c9f5311cdf3e72e094fa100f5284e5cdcc792aed43d68b54b0481317e754771"),
    "右卡": (149, "0c7259fe850c0e0eddbd5a4624254951c51a2fdc65f4507fb052fba8ecdbf1ae"),
    "失败": (230, "8a403f9d479a1e7ede474691879ec53b7fd5c825688d18b2e754e6d230fdd08b"),
    "左卡": (137, "8f68e4c1cd4b619ea091503bf21a5549e0645a2bf7af1c0b498d77409a65d155"),
    "已重载工程，领取进度已保留": (1393, "334c09ea012b322bc5174ec9e501e4759d94f42d29e1504eb06264ca8ae137f4"),
    "已领取": (335, "84b1579ac40cc0c854f3a17284e93c30b89224429307bb817f9e269e3115af88"),
    "已领取   0 / 2": (503, "8dae1217e6bc9b57a8d88382d982a4006cfbcd1392e622aeda814e9a6c44511d"),
    "已领取   1 / 2": (483, "471205991d6c09d23cc6d0eafc1251386a3ed320c14718704c300f1477d6374b"),
    "当前模拟领取失败，点击任一卡片试试": (1763, "ec343ce00f59f45a8a34756867c4923cd11e2511955a5e7b6b4b64346677417c"),
    "成功": (238, "f88a0dd991465c2f07a14915692919c685876b403459ef72fe318cf7decc9794"),
    "星 辉 商 店": (883, "22ae1ace328db30235c46cb68e11f7edbab6c8407d96d092da1bb1f02a6718c1"),
    "暂不可领取": (519, "d426cc2c48cc66f1357b783fb9351836d29291f5f0df60a2816a4fa89aa1c68c"),
    "朝霞之刃": (463, "27901576de75e5cd8c170d9d5bf2225ecdbbdedc57d0658ead45115ba045f993"),
    "松开领取": (462, "6a8f0aef27ccd8e37a468d82e69617238ce1efa50d98e07944102ca635839b6c"),
    "正在领取，请稍候": (893, "1ef40ade2243aabcd42d9d601b82b28be1234b0895904889501f997250dbecff"),
    "点击宝石按钮，每张卡可领取一次": (1373, "f307428d6e8ef89b80ac9513af75f314cfd8db343fe2ef81e7cfe293e093ff03"),
    "点击重试": (325, "23537d39a4fc937dc893da0a83ba7e141f149ca92e3eb8ff2392f7643ab00990"),
    "点击领取": (412, "ac66008f56e8db269990cad34a9d8cc61352353fb131604ea439cdf8ad567517"),
    "禁用": (206, "16ce11fd1135cad0ec4a0dc909f6ffe7fd9efc7d6d6eb751ca8429c5d59aff57"),
    "重置": (148, "d8cc0fc20e36108cd14be95addf7d505db87c5f2859f58ec334d41a516c361a5"),
    "重载": (203, "6b0d4468dde0288a9977b30099537ff5a83416c6fecdff7805b049e756a6d1e9"),
    "重载失败，继续使用原画面": (1426, "eb68212f7592ad1b6c4b8f0c3263a0caee134d8906a541088053aebb3cfae9af"),
    "霜月之刃": (399, "334976b06d012350d314d1fc2f3a92685a613c0e377ece4c0536877a66bde66c"),
    "领取中": (317, "327ae4c938b188c6e6024c14599d264876c3a9a3a537e85238bceefaa1eb6e1c"),
    "领取失败，点击卡片可重试": (1146, "08ea300883cf9b53ed75614da472a12277c8b454a83cbe39526730766c58b2cc"),
    "领取已禁用，按 3 开启领取": (1313, "83775433f5d7900f9f15102c19570fda00284fee9ccd4136fe86e59fc57d1125"),
    "领取成功，再选另一张卡吧": (1245, "97a85a3f402b1bf4733b7f6faef86936fb58f5e4761873ec11df29daec717d14"),
}
CREAM, GOLD, MINT, CORAL, MUTED = 0xffedc5ff, 0xffcd79ff, 0x78eadcff, 0xff9b86ff, 0xb7bfd0ff
NONE = 0xffffffff


class Stage:
    """Check what the player was shown, independently of game.feedback.

    Only fixed art (landscape, card frame, swords, button skins) uses prechecked
    geometry from r01. Input and business state choose palette, offsets, text,
    glyph positions and order; the original RGBA must contain the opaque strokes.
    """

    def __init__(self, render, pixels):
        self.render = render
        self.pixels = pixels
        self.at = 0

    def take(self, n):
        i = self.at
        self.at += n
        part = self.render["quads"][i:self.at]
        require(len(part) == n, "missing screen commands")
        return part

    def fixed(self, n, digest, title, dy=0):
        part = self.take(n)
        if dy:
            part = [dict(q, y=q["y"]-dy) for q in part]
        require(sha(source.pkg.canonical(part)) == digest, "wrong " + title)

    def box(self, x, y, w, h, color):
        match(self.take(1)[0], dict(guid=0, slice=0, x=x, y=y, width=w, height=h,
                                    rgba=color, row=NONE), "wrong UI rectangle")

    def star(self, x, y, color):
        self.box(x-5, y-1, 10, 2, color)
        self.box(x-1, y-5, 2, 10, color)
        self.box(x-2, y-2, 4, 4, color)

    def label(self, text, x, y, color, row=NONE):
        length, fingerprint = INK[text]
        runs = []
        for q in self.take(length):
            a, b, w = q["x"], q["y"], q["width"]
            ink = q["rgba"]
            require(q["row"] == row and q["guid"] == q["slice"] == 0 and q["height"] == 1
                    and ink >> 8 == color >> 8, "wrong lettering or tint for " + text)
            runs.append((a-x, b-y, w, ink & 255))
            if self.pixels and (ink & 255) == 255:
                # The magnified inset can cover the left sword's title.
                if self.render["viewport"] is not None and 8 <= b < 232 and a < 264:
                    continue
                pos = (960*b+a)*4
                require(self.pixels[pos:pos+4*w] == ink.to_bytes(4, "big") * w,
                        "unreadable or wrong on-screen text: " + text)
        require(sha(source.pkg.canonical(runs)) == fingerprint, "wrong glyphs or position for " + text)

    def card(self, right, state, applied):
        active = state.enabled[right]
        hover, held = state.hover == 16+right, state.pressed == 16+right
        denied = state.denied_card == 16+right
        accent = GOLD if right else MINT
        edge = 0x99715aff if right else 0x417489ff
        outline = CORAL if denied else accent if hover else edge
        frame = self.take(79)
        for q in frame[19:36]:
            require(q["rgba"] == outline, f"wrong card {16+right} edge after request {state.request}")
        neutral = frame[:19] + [dict(q, rgba=edge) for q in frame[19:36]] + frame[36:]
        expected = ("2e128d970a1f3a3d37af78c552f74005b9b438d933f4f7da4607e722dfc1a94e",
                    "79b8f6add92a034fdfd32f2ba0da1db38e1238b5eb8ea957849dc7770c286c31")
        require(sha(source.pkg.canonical(neutral)) == expected[right], "wrong card frame")
        cx = 700 if right else 240
        self.label("朝霞之刃" if right else "霜月之刃", cx, 126, accent)
        blade = ("554a8ce17cec45d48c2375b6d38a3c78572a2565e229e69beb7f3fdcea8ae911",
                 "4c497e5d0f20a08e5df50ebb2ac01d9c2eadd953b3d469abc85c9c80d7751823",
                 "bd455880228781ad8944cc51edf96cdae368e92eac0ddfe2dfb32f0e6e3bd266")
        self.fixed(205 if right else 187, blade[right*(1+applied)], "sword appearance",
                   dy=187 if held else 180 if hover else 184)
        side = 40 if right else 60
        rim = 4 if held else 3 if hover else 1
        ink = 0x5c6378ff if not active else CREAM if held else CORAL if denied else accent
        self.box(cx-side-rim, 238-rim, (side+rim)*2, 64+2*rim, ink)
        if hover:
            for sign in (-1, 1):
                self.star(cx + sign*(side+13), 270, accent)
        if right and state.claimed:
            title, color = "已领取", MINT
        elif not active:
            title, color = ("领取中" if right and state.pending else "暂不可领取"), MUTED
        else:
            title = "松开领取" if held else "点击重试" if denied else "点击领取"
            color = CORAL if denied else CREAM
        self.label(title, cx, 330, color)

    def key(self, x, symbol, title, color):
        def badge(d, ink):
            for k in (0, 2):
                w = 38-2*d-2*(4-k)
                for y in (480+d+k, 508-d-k):
                    self.box(x+d+4-k, y, w, 2, ink)
            self.box(x+d, 484+d, 38-2*d, 22-2*d, ink)

        badge(0, color or 0x526180ff)
        if not color:
            badge(1, 0x182640ff)
        self.label(symbol, x+19, 495, 0x291f35ff if color else CREAM)
        self.label(title, x+66, 495, color or 0xcedaeeff)

    def verify(self, player, applied, name):
        self.fixed(2614, "28487d74ee56d2826feae4c7f225ddfd60d27c2e8726be23167e86ac4d7fd7e9", "landscape")
        self.label("星 辉 商 店", 470, 50, CREAM)
        self.card(False, player, applied)
        self.card(True, player, applied)
        self.box(754, 49, 12, 2, GOLD)
        self.box(759, 44, 2, 12, GOLD)
        self.box(758, 48, 4, 4, GOLD)
        self.label(f"已领取   {int(player.claimed)} / 2", 829, 50, CREAM)
        prompts = ("领取已禁用，按 3 开启领取", "当前模拟领取失败，点击任一卡片试试", "点击宝石按钮，每张卡可领取一次")
        palette = (MUTED, CORAL, MINT if player.claimed else CREAM)
        self.label(player.feedback or prompts[player.mode-1], 470, 425, palette[player.mode-1])
        self.box(104, 456, 732, 1, 0x394361ff)
        for i, (text, color) in enumerate(zip(("禁用", "失败", "成功"), (MUTED, CORAL, GOLD))):
            self.key(120 + 126*i, str(i+1), text, color if player.mode == i+1 else None)
        self.box(497, 484, 1, 22, 0x4e5e7eff)
        self.key(566, "R", "重置", None)
        self.key(722, "F5", "重载", None)
        self.fixed(63, "b577e6f72160c9be360cf36da8f293421ef22d92f24e03b754df28e6d98019b1", "left crystal")
        self.fixed(63, ("c9aefa0467ba4359a3b10c43ee6ad2af6e160fe2ef5a1c5cc4f4d7476a542ad4",
                        "61b664becff64fa97c885857e4f040c961cd1dae944f235c9d8b41b913b8a467")[applied], "right crystal")
        # Stars are independently recomputed in stars.py. A burst may never
        # replace or cover the panel instructions, counter or status labels.
        for star in self.render["stars"]:
            match(star, dict(firstQuad=self.at), "misplaced stars")
            n = star["quadCount"]
            require(type(n) is int and 0 <= n <= 32, "invalid star")
            for q in self.take(n):
                require(q["row"] == 8 and q["width"] == q["height"] == 1
                        and 664 <= q["x"] < 740 and 242 <= q["y"] < 294, "star outside reward")
        require(len(self.render["labels"]) == 2, "wrong captions")
        for i, text in enumerate(("左卡", "右卡")):
            row = (4, 9)[i]
            color = CREAM if player.enabled[i] else MUTED
            match(self.render["labels"][i], dict(text=text, row=row, rgba=color, firstQuad=self.at,
                                                  quadCount=INK[text][0]), "caption")
            self.label(text, (254, 714)[i], 270, color, row)
        viewport = self.render["viewport"]
        if name == "second":
            match(viewport, dict(original=self.at), "secondary view replaced content")
        else:
            require(viewport is None and self.at == len(self.render["quads"]), "unexpected overlay")


def _presentation(frame, seq, prior, sample, evidence):
    name, draw = frame["name"], frame["render"]
    receipt = draw["receipt"]
    short = name == "short"
    runs = sum(1 for _ in groupby(draw["quads"], lambda q: q["guid"]))
    match(receipt, dict(frame=seq, records=len(draw["quads"]), drawCalls=runs, submitted=1, presented=1, mount=0,
                        status=3 if short else 0, readback=0 if short else 1), name + " submission")
    require(all(positive(receipt[k]) for k in ("device", "epoch", "texture", "drawCalls", "completion"))
            and positive(draw["beginQpc"]) and positive(draw["endQpc"])
            and frame["qpc"] <= draw["beginQpc"] <= receipt["beginQpc"]
            <= receipt["endQpc"] <= draw["endQpc"], name + " timing")
    if prior:
        match(receipt, {k: prior[k] for k in ("device", "epoch", "texture", "vendor", "adapter")}, "device")
        require(receipt["completion"] > prior["completion"], name + " reused completion")
    match(draw, dict(capacity=2073600-int(short), source="sample" if name in REUSE else name,
                     leftEvent=0, rightEvent=2 if name == "birth" else 0), name + " render")
    if short:
        match(draw, dict(file=None, sha256=None), "failed readback published")
    else:
        data = (evidence / (name + ".rgba")).read_bytes()
        require(len(data) == 2073600, "truncated " + name)
        match(draw, dict(file=name + ".rgba", sha256=sha(data)), name + " image")
    if name in REUSE:
        for k in ("view", "left", "right", "labels", "stars"):
            same(draw[k], sample[k], "resubmission changed " + k)
        if name != "second":
            same(draw["quads"], sample["quads"], "resubmission changed draw list")
        if name == "retry":
            require(draw["sha256"] == sample["sha256"], "different image on retry")
    return receipt


def _qpc_in(qpc, frequency, first_ns, last_ns):
    # Python perf_counter_ns and Stopwatch both use Windows QPC. Permit at most
    # one tick for division to ns. Do not compare system time to QPC.
    require(positive(qpc) and positive(first_ns) and positive(last_ns)
            and first_ns <= last_ns
            and first_ns * frequency <= (qpc+1) * 10**9
            and (qpc-1) * 10**9 <= last_ns * frequency, "time outside parent operation")


def _record(folder, name):
    return decode((folder / name).read_bytes())


def _lines(folder, name):
    return [decode(row) for row in (folder / name).read_bytes().splitlines()]


def _exchange(folder, trace, raw, projects):
    ident = dict(pid=trace["pid"], session=trace["session"])
    proc = _record(folder, "process.json")
    match(proc, dict(ident, exit=0), "capture process")
    home = PureWindowsPath(proc["cwd"])
    base = home.parent.parent.parent
    app = base / "regression/source"
    args = [str(app / "runtime/dotnet.exe"), "Counter.dll", "--exercise",
            "--input", str(base / "exercise/work"), "--out", str(base / "exercise/evidence")]
    require(base.is_absolute() and home == app / "app" and proc["argv"] == args, "wrong launch")
    commands = _lines(folder, "commands.jsonl")
    saves = _lines(folder, "saves.jsonl")
    require(len(commands) == 4 and len(saves) == 3, "expected three saves and completion")
    same(_lines(folder, "stdout.log"), [row["request"] for row in commands], "different game output")
    same(_lines(folder, "stdin.log"), [row["reply"] for row in commands[:3]], "different driver input")
    require(not (folder / "stderr.log").read_bytes(), "unexpected game error")
    hz = trace["frequency"]
    begin = proc["startedNs"]
    frames = {r["name"]: r for r in trace["frames"]}
    events = {e["frame"]: e for e in trace["events"] if e["kind"] == "reload"}
    _qpc_in(frames["initial"]["qpc"], hz, begin, proc["finishedNs"])
    first, final, broken = projects
    transitions = ((first, final), (final, broken), (broken, final))
    for i, (name, phase) in enumerate(RELOAD.items()):
        old, new = transitions[i]
        active = final if i else first
        prev = ("held", "released", "broken")[i]
        start = frames[prev]["render"]["endQpc"]
        finish = events[name]["qpc"]
        command, save = commands[i], saves[i]
        stamp = command["request"]["qpc"]
        request = dict(ident, phase=phase, qpc=stamp, revision=digest(active))
        reply = dict(phase=phase, session=trace["session"], sha256=sha(new[SCENE]))
        same(command["request"], request, phase + " request")
        same(command["reply"], reply, phase + " reply")
        begin_qpc, end_qpc = save["beginQpc"], save["endQpc"]
        same(save, dict(request=request, reply=reply, before=source.pkg.hashes(old),
                        after=source.pkg.hashes(new), revisionBefore=digest(old), revisionAfter=digest(new),
                        beginQpc=begin_qpc, endQpc=end_qpc, writeSet={SCENE: reply["sha256"]}),
             phase + " disk transition")
        require(start <= stamp <= begin_qpc <= end_qpc <= finish, phase + " save order")
        _qpc_in(stamp, hz, begin, command["receivedNs"])
        for point in begin_qpc, end_qpc:
            _qpc_in(point, hz, command["receivedNs"], command["sentNs"])
        begin = command["sentNs"]
    done = dict(ident, phase="done", file="interaction.json", sha256=sha(raw))
    match(commands[3], dict(request=done, sentNs=None, reply=None), "final acknowledgement")
    require(commands[3]["receivedNs"] <= proc["finishedNs"], "late acknowledgement")
    _qpc_in(frames["expired"]["render"]["endQpc"], hz, begin, commands[3]["receivedNs"])
    ticket = folder.parent / "regression/normal/edit.json"
    same(_record(folder, "save.json"),
         dict(ident, schema=1, ticketId=decode(ticket.read_bytes())["ticket"]["ticketId"],
              editPin=sha(ticket.read_bytes()), logPin=sha((folder / "saves.jsonl").read_bytes()),
              finalRevision=digest(final), hashes=source.pkg.hashes(final), steps=3, done=done),
         "missing or different approval")
    require(snapshot(folder / "work") == final, "post-repair files changed")


def _simulate(trace, directory, projects, references, fault):
    player = Player()
    inputs, events = trace["inputs"], trace["events"]
    first, final, _ = projects
    counts = (0, 0)
    prior = sample = shown = None
    previous = version = origin = age = 0
    times = {}
    stages = []
    frames = trace["frames"]
    same([r["name"] for r in frames], list(ACTIONS), "wrong schedule")
    for seq, item in enumerate(frames, 1):
        name, draw = item["name"], item["render"]
        require(positive(item["qpc"]) and positive(item["waitStartQpc"])
                and previous <= item["waitStartQpc"] <= item["qpc"], "nonmonotonic " + name)
        counts = _actions(item, player, inputs, events, shown, counts, previous)
        applied = name not in ("initial", "held")
        files = final if applied else first
        read = dict(item, sequence=seq, action="reload" if name in RELOAD else "frame")
        source._reads(read, files, fault if name == "broken" else None, None)
        game = dict(references[applied]["game"], requests=player.attempts,
                    grants=int(player.claimed), bursts=int(player.claimed))
        same(item["game"], game, "wrong actor, source or counters at " + name)
        version += name not in REUSE
        shown = draw["view"]
        _layout(shown, references[applied]["view"], version, player.enabled)
        prior = _presentation(item, seq, prior, sample, directory)
        stages.append((draw, replace(player), applied, name))
        if name == "sample":
            sample = draw
        if name == "birth":
            origin = item["originQpc"]
            require(positive(origin) and previous <= origin <= events[counts[1]-1]["qpc"], "invalid birth time")
        if origin:
            target = TIMES.get(name, age)
            elapsed = 1000 if name == "birth" else target - age
            age = target
            measured = (item["qpc"] - origin) * 1000000 // trace["frequency"]
            require(measured >= target, name + " before scheduled deadline")
            times[name] = dict(actualUs=measured, targetUs=target,
                               waitingUs=(item["qpc"]-item["waitStartQpc"])*1000000//trace["frequency"])
        else:
            elapsed = 0
        live = 12 if player.claimed and age < 500000 else 0
        match(item, dict(elapsedUs=elapsed, originQpc=origin, targetUs=age, live=live), name + " clock")
        match(draw, dict(deltaUs=elapsed), name + " effect tick")
        for key, count in (("left", 0), ("right", live)):
            match(draw[key]["report"], dict(live=count), name + " " + key + " particles")
        previous = draw["endQpc"]
    require(counts == (len(inputs), len(events)) and player.issued == 2 and player.claimed
            and player.attempts == 1, "wrong terminal state")
    other_card = None
    for draw, state, applied, name in stages:
        pixels = None if name == "short" else (directory / draw["file"]).read_bytes()
        Stage(draw, pixels).verify(state, applied, name)
        if name.startswith("denied"):
            # The active claim belongs to placement 17 only. Compare the full
            # left card including its rim, button, caption and drop shadow.
            area = b"".join(pixels[4*(960*y+100):4*(960*y+380)] for y in range(90, 390))
            if name == "denied-ready":
                other_card = area
            require(area == other_card, "a right-hand request altered the left card")
    return dict(inputs=counts[0], events=counts[1], frames=len(frames), layouts=version,
                issued=player.issued, grants=int(player.claimed), timed=times)


def verify(record: Path, *, pin: str | None = None) -> dict:
    """The CLI requires an external pin. The parent verifier can already have checked it."""
    try:
        root = Path(record)
        folder = root / "exercise"
        evidence = folder / "evidence"
        path = root / "summary.json"
        manifest = source.pkg.pinned(path, pin) if pin is not None else _record(root, "summary.json")
        match(manifest, dict(schema=1, task="RFFLOW-02"), "capture manifest")
        files = source.inventory(root)
        files.pop("summary.json")
        require(manifest["files"] == files, "altered exercise files")
        base = root / "regression"
        baseline = source.verify(base, pin=manifest["regressionPin"])
        match(_record(base, "summary.json"), {k: manifest[k] for k in ("buildId", "buildPin")}, "wrong build")
        projects = tuple(snapshot(base / name) for name in
                         ("normal/initial", "normal/work", "project/broken/project"))
        references = [_record(base / "normal/evidence", k + ".json") for k in ("initial", "applied")]
        outputs = {"interaction.json"} | {n + ".rgba" for n in ACTIONS if n != "short"}
        require(set(source.inventory(evidence)) == outputs, "missing or extra readback")
        raw = (evidence / "interaction.json").read_bytes()
        trace = decode(raw)
        match(trace, dict(schema=1, width=960, height=540), "exercise")
        require(positive(trace["pid"]) and positive(trace["frequency"])
                and re.fullmatch("[0-9a-f]{8}(?:-[0-9a-f]{4}){3}-[0-9a-f]{12}", trace["session"])
                and trace["session"] not in baseline["trials"]["normal"]["sessions"],
                "missing or reused process identity")
        results = _simulate(trace, evidence, projects, references, baseline["faults"]["broken"])
        _exchange(folder, trace, raw, projects)
        match(manifest, dict(tracePin=sha(raw), pid=trace["pid"], session=trace["session"],
                             frames=len(ACTIONS), images=len(ACTIONS)-1, events=results["events"],
                             inputs=results["inputs"]), "wrong outer interaction receipt")
        return dict(task="RFFLOW-02-TRACE", session=trace["session"], pid=trace["pid"], trace=sha(raw),
                    revisions=[digest(f) for f in projects], **results)
    except (AttributeError, LookupError, TypeError, ArithmeticError, OSError, RecursionError) as exc:
        raise ValueError("bad exercise evidence: " + str(exc)) from exc


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("record", type=Path)
    parser.add_argument("--pin", required=True)
    args = parser.parse_args()
    print(json.dumps(verify(args.record, pin=args.pin), sort_keys=True, allow_nan=False))
