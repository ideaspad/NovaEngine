"""Offline replay against a separately pinned desktop delivery. No signer or browser."""
import argparse
from collections import Counter
import json
from pathlib import Path
import re
import sys

HERE = Path(__file__).resolve().parent
WEB = HERE.parent
sys.path[:0] = [str(WEB), str(WEB / "chrome")]
import cache_probe as cache
from shipment import (ARCHIVED_EVENTS, check, digest, freeze, identities, load, sha, vm)

receiver = load("cache_receiver", WEB / "safari/replay.py")
FLAGS = [*cache.FLAGS, "--disable-sync", "--disable-component-update", "--headless=new"]
PLAN = list(cache.plan(False))
CONTROL = "/control/cache"


def drivers():
    paths = [HERE / name for name in ("capture.py", "control.js", "evidence.py")]
    paths.extend(WEB / name for name in (
        "cache_probe.py", "mobile.py", "verify_mobile.py", "build.py", "run.py", "verify.py",
        "chrome/shipment.py", "chrome/service.py", "chrome/signatures.cjs",
        "safari/replay.py", "safari/handoff.py"))
    return {p.relative_to(WEB).as_posix(): digest(p) for p in paths}


def trial(index):
    return None if index < 0 else dict(index=index, step=PLAN[index], last=index == len(PLAN) - 1)


def page(index):
    return (b'<!doctype html><meta charset=utf-8><base href="/"><link rel=icon href="data:,">'
            b'<script type="module">const trial=' + vm.canonical(trial(index)).encode() + b';\n' +
            (HERE / "control.js").read_bytes() + b'</script>')


def same(actual, expected, why):
    check(vm.canonical(actual) == vm.canonical(expected), why)


class Source:
    def __init__(self, desktop, desktop_pin, archive=None, android_events=None):
        base = freeze(desktop, desktop_pin, archive)
        self.identity = base.identity
        self.files = {path: data for path, (_, data) in base.blobs.items()}
        self.worker = "/worker.js?pin=" + base.identity["site"]
        self.frames = [item.get("receipt") for item in base.reference]
        self.excluded = {sha(uid.encode()) for uid in base.old_ids}
        check(bool(archive) == bool(android_events), "include original Android events with prod01")
        if android_events:
            raw = android_events.read_bytes()
            check(sha(raw) == ARCHIVED_EVENTS, "Android event pin")
            rows = [vm.document(line) for line in raw.splitlines()]
            same(rows[0]["identity"], self.identity, "mixed site")
            self.excluded.update(sha(uid.encode()) for uid in identities(rows))
            check(len(self.excluded) == 36, "archived execution reuse")

    def frame(self, frame, generation, seen, previous):
        # Match every deterministic field against the producer's actual A,
        # attempted B2 or confirmed B2. This shorter route never stages B.
        original = self.frames[{0: 0, 2: 3, 3: 4}[generation]] | dict(generation=generation)
        stable = lambda value: vm.stable_fields(dict(event="frame", receipt=value))
        check(stable(frame) == stable(original), "business, binding, version or generation")
        receiver.measured(frame, self, seen, previous)

    def header(self):
        return dict(identity=self.identity, excluded=len(self.excluded), drivers=drivers())


def audit(rows, source):
    for key in ("timeNs", "tickNs"):
        ticks = [r[key] for r in rows]
        check(all(type(t) is int and t > 0 for t in ticks) and ticks == sorted(ticks), "event clocks")
    stream = iter(rows)
    latest = 0
    checking, rechecks = False, 0

    def payload(row):
        return {k: v for k, v in row.items() if k not in ("action", "timeNs", "tickNs")}

    def take(action, **fields):
        nonlocal latest, rechecks
        row = next(stream, {})
        # Chrome may check the registration on a top-level reload. This is
        # separately counted and must never authorize another site version.
        while row.get("action") == "workerCheck":
            check(checking and rechecks <= len(PLAN), "worker check outside online navigation")
            same(payload(row), dict(path=source.worker, status=200, sha=source.identity["worker"]),
                 "changed worker")
            rechecks += 1
            row = next(stream, {})
        check(row.get("action") == action, "expected " + action)
        latest = row["timeNs"] / 1e6
        data = payload(row)
        if fields:
            same(data, fields, action)
        return data

    def batch(hashes):
        wanted = [dict(path=k, sha=v, status=200) for k, v in hashes.items()]
        got = [take("get") for _ in wanted]
        check(Counter(map(vm.canonical, got)) == Counter(map(vm.canonical, wanted)), "origin inventory")

    def report(event):
        item = take("report")
        check(set(item) == {"report"} and item["report"]["event"] == event, "expected " + event)
        return item["report"]

    take("start", **source.header())
    bound = take("bound")
    port = bound["host"]
    check(type(port) is int and 1024 <= port <= 65535, "port")
    same(bound, dict(address="127.0.0.1", host=port), "loopback")
    launched = take("launch")
    check(type(launched["pid"]) is int and launched["pid"] > 0 and
          re.fullmatch("[0-9a-f]{64}", launched["chrome"]) and launched["flags"] == FLAGS, "private Chrome")
    take("page", index=-1, sha=sha(page(-1)))
    site = {p: sha(b) for p, b in source.files.items() if not p.startswith("/packages/")}
    batch({**site, source.worker: site["/worker.js"]})
    ready = report("ready")
    check("Windows" in ready["ua"] and "HeadlessChrome/" in ready["ua"] and
          ready["platform"].startswith("Win") and not re.search("Android|Mobile|WebView", ready["ua"]),
          "desktop rehearsal only")
    same(ready, dict(event="ready", ua=ready["ua"], platform=ready["platform"],
                     worker=source.worker, keys=sorted(site)), "worker or cache inventory")
    checking = True
    seen = set()
    first = report("first")["receipt"]
    source.frame(first, 0, seen, 0)
    batch({p: sha(b) for p, b in source.files.items() if p.startswith("/packages/B2/")})
    take("report", report=dict(event="stage", staged=dict(generation=1, id=source.frames[3]["id"])))
    previous = first["wallMs"]
    state = site.copy()
    blocked = repairs = hits = requests = 0
    for i, step in enumerate(PLAN):
        sent = latest
        take("page", index=i, sha=sha(page(i)))
        arrived = latest
        path, mode = step["file"], step["mode"]
        before = state[path]
        prior = {"keep": before, "delete": None, "corrupt": sha(b"damaged")}[step["edit"]]
        miss = prior != site[path]
        refused = miss and mode != "online"
        if miss:
            status, body = cache.response(source.files, path, mode)
            take("get", path=path, sha=sha(body), status=status)
            requests += 1
        item = report("trial")
        nav = item["navigationMs"]
        check(vm.number(nav) and nav > previous and sent - 1 <= nav <= arrived + 1, "fresh document")
        previous = nav
        if refused:
            blocked += 1
            scores = path == cache.SCORE
            outcome = dict(blocked=dict(at="host" if scores else "module", error="TypeError",
                                        probe="Error: not_started" if scores else None))
            read = dict(error="TypeError")
            state[path] = prior
        else:
            repairs += int(miss)
            hits += int(not miss)
            state[path] = site[path]
            frame = item["outcome"]["receipt"]
            source.frame(frame, 2 if i == 0 else 3, seen, previous)
            check(frame["navigationMs"] == nav and arrived - 1 <= frame["wallMs"] <= latest + 1,
                  "frame from another navigation")
            previous = frame["wallMs"]
            outcome = dict(receipt=frame, confirmed=3 if i == 0 else None)
            read = dict(sha=site[step["read"]], status=200)
        same(item, dict(event="trial", trial=trial(i), navigationMs=nav, before=before, prior=prior,
                        outcome=outcome, launched=state[path]), "cache trial")
        # The independent read follows the launch receipt. Only a refusal
        # leaves an unresolved cache entry requiring a second network request.
        if refused:
            take("get", path=path, sha=sha(body), status=status)
            requests += 1
        take("report", report=dict(event="read", index=i, result=read, after=state[path]))
    check(state == site, "unrestored entry")
    closed, reopen = [row for row in rows if row["action"] in ("closed", "reopen")]
    take("closed", **bound, reserved=True)
    checking = False
    take("reopen", **bound)
    take("bound", **bound)
    check(take("ping") == {}, "reconnect")
    offline = report("offline")
    check(offline["phase"] == "offline", "offline phase")
    source.frame(offline["receipt"], 3, seen, previous)
    elapsed = receiver.outage(closed, reopen, offline, (0, 0))
    take("released", **bound)
    take("end", profileRemoved=True)
    check(next(stream, None) is None and len(seen) == 14, "unexpected event or execution count")
    return dict(task="RFPORT-04-CACHE", site=source.identity["site"], browser=ready["ua"],
                desktop="headless", items=len(site), reads=len(PLAN), blocked=blocked, repairs=repairs,
                hits=hits, targetedRequests=requests, workerChecks=rechecks, instances=len(seen) - 1, attempts=1,
                offline="B2", stopNs=elapsed, transfer=0, android="unmeasured", ios="unmeasured",
                distribution="unassessed")


def replay(out, pin, source):
    raw = (out / "events.jsonl").read_bytes()
    check(sha(raw) == pin, "external event pin")
    rows = [vm.document(line) for line in raw.splitlines()]
    return rows, dict(events=pin, **audit(rows, source))


def arguments(parser):
    for key in ("desktop", "out", "archive", "android-events"):
        parser.add_argument("--" + key, required=key in ("desktop", "out"),
                            type=lambda p: Path(p).resolve())
    parser.add_argument("--desktop-pin", required=True)


def inputs(args):
    return Source(args.desktop, args.desktop_pin, args.archive, args.android_events)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    arguments(parser)
    parser.add_argument("--pin", required=True)
    opts = parser.parse_args()
    print(json.dumps(replay(opts.out, opts.pin, inputs(opts))[1], indent=2))
