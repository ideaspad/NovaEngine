"""Offline reconstruction of pinned RFPORT-04 Android Chrome events and recovery."""

from __future__ import annotations

import argparse
import copy
import itertools
import json
import re
import sys
from pathlib import Path
from uuid import UUID

sys.path.insert(0, str(Path(__file__).resolve().parent))

from page import LANDING
from shipment import (
    ARCHIVED_EVENTS,
    ARCHIVED_RESULT,
    check,
    check_tools,
    digest,
    freeze,
    sha,
    vm,
)


def stable(data):
    raw = copy.deepcopy(data)
    if "activation" in raw:
        active = raw["activation"]
        for k in ("origin", "readyMs", "clickMs", "openMs", "receivedMs", "rejectedMs"):
            del active[k]
    return vm.stable_fields(raw)


def brand(ua, platform, version):
    check(
        re.fullmatch(r"\d+(?:\.\d+){3}", version)
        and platform.startswith("Linux")
        and re.search(r"\bAndroid\b", ua)
        and len(re.findall(r"\bChrome/", ua)) == 1
        and re.search(r"\bChrome/" + version.split(".")[0] + r"\.", ua)
        and not re.search(
            r"Headless|Windows|WebView|;\s*wv\b|Edg|Opera|OPR/|SamsungBrowser|Firefox|iPhone|CriOS",
            ua,
            re.IGNORECASE,
        ),
        "physical stock Android Chrome user agent",
    )


def execution(reports, ref, oldids, device):
    check(tuple(r["event"] for r in reports) == vm.ORDER, "application order")
    check(
        [stable(r) for r in reports] == [stable(r) for r in ref],
        "changed business logic, site, host or selection",
    )
    brand(reports[0]["browser"], reports[0]["platform"], device["chrome"])
    launches = [r[k] for r in reports for k in ("receipt", "rival") if k in r]
    instances, attempts = set(), set()
    previous = 0
    for r in launches:
        instance = r["result"]["instance"]
        for v in (instance, r["attempt"]):
            if v is not None:
                check(str(UUID(v)) == v and UUID(v).version == 4 and v not in oldids, "fresh mobile identity")
        instances.add(instance)
        if r["attempt"] is not None:
            attempts.add(r["attempt"])
        check(
            type(r["heap"]) == int
            and 0 < r["heap"] <= 2**32
            and r["heap"] % 65536 == 0
            and type(r["transfer"]) == int
            and r["transfer"] >= 0
            and vm.number(r["startMs"])
            and 0 < r["startMs"] < 180000,
            "runtime metrics",
        )
        check(
            vm.number(r["navigationMs"])
            and type(r["wallMs"]) == int
            and previous <= r["navigationMs"] <= r["wallMs"],
            "frame timing",
        )
        previous = r["wallMs"]
    check(
        len(launches) == len(instances) == 9 and len(attempts) == 3 and not attempts & instances,
        "identity reuse",
    )
    check(reports[1]["second"]["instance"] == launches[0]["result"]["instance"], "A changed while running")
    frames = [r["result"] for r in launches] + [reports[1]["second"]]
    check(all(vm.number(f["frameMs"]) and 0 <= f["frameMs"] < 180000 for f in frames), "frame timing")
    return {
        "versions": [r["version"] for r in launches],
        "generation": [r["generation"] for r in launches],
        "instances": len(instances),
        "attempts": len(attempts),
        "frames": len(frames),
        "firstMs": [r["startMs"] for r in launches],
        "heap": [r["heap"] for r in launches],
        "frameMs": [f["frameMs"] for f in frames],
        "confirmed": reports[-1]["confirmed"],
        "late": reports[6]["rejection"],
    }


def touch(markers, reports, origin):
    send = markers["touch"]
    x, y = send["point"]
    w, h = send["size"]
    check(
        all(vm.number(t) for t in (x, y, w, h))
        and 0 < x < w
        and 0 < y < h
        and type(send["count"]) is int
        and send["count"] == 1
        and send["human"] is False
        and send["mode"] == "browser-automation",
        "bad touch",
    )
    start = markers["ready"]["report"]
    late = reports[6]
    active = late["activation"]
    check(
        start["event"] == "ready"
        and start["phase"] == "late"
        and vm.canonical(start["receipt"]) == vm.canonical(late["receipt"])
        and start["readyMs"] == active["readyMs"]
        and start["receipt"]["version"] == "B3"
        and start["receipt"]["generation"] == 8,
        "B3 not ready",
    )
    check(
        active["origin"] == origin
        and active["mode"] == "gesture"
        and all(active[k] is True for k in ("matched", "trusted", "accepted", "active", "visible")),
        "popup activation",
    )
    popup = markers["popup"]
    check(
        send["main"] == markers["allocated"]["main"] == markers["retired"]["main"] == popup["main"]
        and re.fullmatch("[0-9a-f]{64}", send["main"])
        and popup["userGesture"] is True
        and type(popup["count"]) is int
        and popup["count"] == 1
        and popup["urlSha256"] == markers["launch"]["rivalSha256"] != markers["launch"]["urlSha256"],
        "window identity",
    )
    values = [
        late["receipt"]["wallMs"],
        active["readyMs"],
        active["clickMs"],
        active["openMs"],
        late["rival"]["navigationMs"],
        late["rival"]["wallMs"],
        active["receivedMs"],
        active["rejectedMs"],
        reports[7]["receipt"]["navigationMs"],
    ]
    check(
        all(type(active[k]) is int for k in ("readyMs", "clickMs", "openMs", "receivedMs", "rejectedMs")),
        "invalid activation time",
    )
    check(
        all(vm.number(v) for v in values) and all(a <= b + 1 for a, b in itertools.pairwise(values)),
        "popup clock",
    )


def audit(rows, delivery, model, tag, version):
    blobs, ref, oldids = delivery.blobs, delivery.reference, delivery.old_ids
    init = rows[0]
    check(
        vm.canonical(init["identity"]) == vm.canonical(delivery.identity)
        and init["lease"]
        and init["tag"] == tag
        and init["model"] == model
        and type(init["ordinary"]) == bool,
        "wrong shipment, tools, or device tag",
    )
    host, phone, forward = [init[k] for k in ("host", "phone", "forward")]
    check(
        len({host, phone, forward}) == 3
        and all(type(p) == int and 20000 <= p <= 65000 for p in (host, phone, forward)),
        "ports",
    )
    route = [r["action"] for r in rows if r["action"] not in ("get", "absent", "unsupported")]
    check(
        route
        == [
            "frozen",
            "device",
            "bound",
            "reverseVacant",
            "reverseMapped",
            "forwardVacant",
            "forwardMapped",
            "allocated",
            "empty",
            "clockBefore",
            "launch",
            *["report"] * 4,
            "closed",
            "reopen",
            "bound",
            "ping",
            "report",
            "report",
            "ready",
            "touch",
            "report",
            "report",
            "report",
            "popup",
            "clockAfter",
            "retired",
            "forwardOwned",
            "forwardRemoved",
            "reverseOwned",
            "reverseRemoved",
            "released",
            "finished",
        ],
        "event or cleanup order",
    )
    markers = {r["action"]: r for r in rows}
    check(
        all(
            type(r["tickNs"]) is int and type(r["timeNs"]) is int and min(r["tickNs"], r["timeNs"]) > 0
            for r in rows
        ),
        "clock fields",
    )
    for a, b in itertools.pairwise(rows):
        check(a["tickNs"] <= b["tickNs"] and a["timeNs"] <= b["timeNs"], "host clock")
    origin = "http://127.0.0.1:" + str(phone)
    check(
        markers["empty"]["origin"] == origin
        and vm.number(markers["empty"]["usage"])
        and markers["empty"]["usage"] == 0
        and vm.number(markers["empty"]["quota"])
        and markers["empty"]["quota"] > 0,
        "occupied test origin",
    )
    profile = markers["allocated"]["profile"]
    private = profile == "temporary"
    unsupported = [(n, r) for n, r in enumerate(rows) if r["action"] == "unsupported"]
    check(
        (private and not unsupported)
        or (
            init["ordinary"]
            and profile == "new-page"
            and len(unsupported) == 1
            and unsupported[0][0] == 7
            and unsupported[0][1]["method"] in ("Target.createBrowserContext", "Target.createTarget")
        ),
        "unauthorized use of regular profile",
    )
    check(
        markers["retired"]["contextDisposed"] is private
        and markers["retired"]["mayRetainVisit"] is (not private)
        and markers["finished"]["siteClosed"] is True,
        "cleanup profile",
    )
    device = markers["device"]["identity"]
    check(
        device["model"] == model
        and device["device"] == tag
        and device["chrome"] == version
        and re.fullmatch(r"[0-9]+(?:\.[0-9]+){0,2}", device["android"])
        and device["abi"] == "arm64-v8a"
        and device["package"] == "com.android.chrome",
        "device",
    )
    for kind, port, to in [
        ("reverse", phone, "tcp:" + str(host)),
        ("forward", forward, "localabstract:chrome_devtools_remote"),
    ]:
        for op in ("Vacant", "Mapped", "Owned", "Removed"):
            mark = markers[kind + op]
            check(
                mark["port"] == port and (op not in ("Mapped", "Owned") or mark["to"] == to), "owned mapping"
            )
    for field in ("urlSha256", "rivalSha256"):
        check(re.fullmatch("[a-f0-9]{64}", markers["launch"][field]), "invalid URL digest")
    stream = []
    for row in rows:
        name = row["action"]
        if name in (
            "allocated",
            "empty",
            "unsupported",
            "ready",
            "touch",
            "popup",
            "retired",
            "finished",
        ) or name.startswith("forward"):
            continue
        if name in ("bound", "released", "reopen", "closed"):
            check(row["address"] == "127.0.0.1" and row["host"] == host, "host endpoint")
        if name.startswith("reverse"):
            row = {**row, "action": name[7:].lower()}
        stream.append(row)
    # Reuse the original phone validator only for its immutable HTTP order and
    # complete stage-specific delivery checks. Chrome needs its own UA and window validation.
    vm.check_http(stream, {p: v[0] for p, v in blobs.items()})
    reports = [r["report"] for r in rows if r["action"] == "report"]
    metrics = execution(reports, ref, oldids, device)
    touch(markers, reports, origin)
    low, high = vm.clock_bounds(markers["clockBefore"]["samples"], markers["clockAfter"]["samples"])
    for sample, start in [("clockBefore", "empty"), ("clockAfter", "popup")]:
        previous = markers[start]["timeNs"]
        for begin, _, end in markers[sample]["samples"]:
            check(previous <= begin < end <= markers[sample]["timeNs"], "calibration time")
            previous = end
    for r in rows:
        if r["action"] not in ("report", "ready"):
            continue
        for k in ("receipt", "rival"):
            if k in r["report"]:
                receipt = r["report"][k]
                check(
                    markers["launch"]["timeNs"] <= receipt["navigationMs"] * 1e6 - low
                    and receipt["wallMs"] * 1e6 - high <= r["timeNs"],
                    "stale or future receipt",
                )
    active = reports[6]["activation"]
    check(
        active["readyMs"] * 1e6 - high
        <= markers["ready"]["timeNs"]
        <= markers["touch"]["timeNs"]
        <= active["clickMs"] * 1e6 - low + 1e6,
        "input timing",
    )
    check(markers["closed"]["reserved"] is True, "outage reservation")
    metrics["outage"] = vm.check_gap(markers["closed"], markers["reopen"], reports[4], (low, high))
    return {
        "task": "RFPORT-04-ANDROID-CHROME",
        "tag": tag,
        "physical": device,
        "profile": profile,
        "siteOrigin": origin,
        "mayRetainVisit": not private,
        "identity": delivery.identity,
        "browser": reports[0]["browser"],
        "metrics": metrics,
        "activation": {
            "mode": "browser-automation",
            "human": False,
            "windows": 2,
            "touches": 1,
            "policyChanged": False,
        },
        "cleanup": {"ownedTarget": True, "mappings": True, "listener": True, "temporaryContext": private},
        "ios": "unmeasured",
        "androidSystemWebView": "separate",
        "distribution": "unassessed",
    }


def startup(entries, journal):
    observed = [vm.document(s) for s in journal.splitlines()]
    check(sha(journal) == entries[-1]["warmup"], "changed startup receipt")
    steps = ["newLanding", "landingServed", "observed", "owned", "returned", "launcherRestored"]
    check([row["step"] for row in observed] == steps, "unexpected Chrome startup or cleanup")
    original, served, loaded, owned, returned, restored = observed
    check(
        original["original"] == "launcher"
        and served["sha"] == sha(LANDING)
        and loaded["foreground"] == "chrome"
        and type(loaded["served"]) is int
        and loaded["served"] == 1
        and loaded["owned"] is True
        and returned["closed"] is True,
        "Chrome startup and launcher",
    )
    marks = {row["action"]: row for row in entries}
    allocated = marks["allocated"]
    expected = allocated["profile"] == "new-page"
    check(
        all(re.fullmatch(r"[0-9a-f]{64}", v) for v in (original["url"], owned["main"], allocated["landing"])),
        "invalid page identity",
    )
    check(
        (allocated["main"] == owned["main"]) == expected
        and (allocated["landing"] == original["url"]) == expected,
        "owned tab profile",
    )
    sequence = [
        marks["forwardMapped"],
        *observed[:4],
        allocated,
        marks["retired"],
        returned,
        restored,
        marks["forwardOwned"],
    ]
    check(
        all(type(r["timeNs"]) is int for r in sequence)
        and all(a["timeNs"] <= b["timeNs"] for a, b in itertools.pairwise(sequence)),
        "startup outside mapping lease",
    )


def replay(out, pin, source, desktop_pin, tag, model, version, archive=None):
    raw = (out / "events.jsonl").read_bytes()
    check(sha(raw) == pin, "changed journal")
    entries = [vm.document(s) for s in raw.splitlines()]
    historic = pin == ARCHIVED_EVENTS
    check(not historic or archive is not None, "archived phone evidence requires --archive")
    check_tools(out, entries[0]["scripts"], historic)
    delivery = freeze(source, desktop_pin, archive)
    result = audit(entries, delivery, model, tag, version)
    journal = (out / "warmup.jsonl").read_bytes()
    startup(entries, journal)
    result.update(events=pin, warmup=sha(journal), homeReturned=True)
    if historic:
        check(digest(out / "result.json") == ARCHIVED_RESULT, "original phone result changed")
    return result


def arguments(parser):
    for key in ("out", "desktop"):
        parser.add_argument("--" + key, required=True, type=Path)
    for key in ("pin", "desktop-pin", "device-tag", "model", "chrome-version"):
        parser.add_argument("--" + key, required=True)
    parser.add_argument("--archive", type=Path, help="ZIP for the original archived desktop producer")


def verify(args):
    result = replay(
        args.out,
        args.pin,
        args.desktop,
        args.desktop_pin,
        args.device_tag,
        args.model,
        args.chrome_version,
        args.archive,
    )
    published = vm.document((args.out / "result.json").read_bytes())
    check(vm.canonical(result) == vm.canonical(published), "edited summary")
    return result


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    arguments(parser)
    print(json.dumps(verify(parser.parse_args()), indent=2))
