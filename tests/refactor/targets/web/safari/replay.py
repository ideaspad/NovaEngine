"""Replay a receiver's real Safari journal. Offline preparation alone cannot create a receipt."""

from __future__ import annotations

import argparse
import copy
import itertools
import json
import math
import re
import sys
from pathlib import Path
from urllib.parse import urlsplit
from uuid import UUID

sys.path.insert(0, str(Path(__file__).resolve().parent))
from handoff import HERE, ORDER, canonical, check, offered, parse, sha, validate


def origin(value):
    parsed = urlsplit(value)
    check(
        not parsed.username
        and not parsed.password
        and not parsed.path
        and not parsed.query
        and not parsed.fragment
        and value == parsed.scheme + "://" + parsed.netloc
        and value.isascii()
        and value.isprintable(),
        "dedicated origin only",
    )
    port = parsed.port
    check((port is None or 1024 <= port <= 65535) and parsed.hostname, "invalid authority")
    local = parsed.scheme == "http" and parsed.hostname == "127.0.0.1" and port is not None
    private = parsed.scheme == "https" and re.fullmatch(
        r"[a-z0-9][a-z0-9.-]*\.(?:test|local|internal)", parsed.hostname
    )
    check(
        (local or private) and parsed.netloc == parsed.hostname + (":" + str(port) if port else ""),
        "private test origin required",
    )
    return parsed.netloc


def hardware(info):
    check(
        set(info) == {"family", "model", "version"}
        and info["family"] in ("iPhone", "iPad")
        and re.fullmatch(info["family"] + r"[1-9]\d*,[1-9]\d*", info["model"])
        and re.fullmatch(r"[0-9]+(?:\.[0-9]+){1,2}", info["version"]),
        "paired physical device metadata",
    )


def browser(meta, device, pre, site):
    required = {
        "agent",
        "platform",
        "secure",
        "controlledBy",
        "locks",
        "storage",
        "crypto",
        "cacheCount",
        "databases",
        "workers",
    }
    check(set(meta) == required, "unexpected browser metadata")
    ua = meta["agent"]
    check(
        type(ua) == str
        and 1 < len(ua) < 512
        and ua.isascii()
        and ua.isprintable()
        and device["family"] in ua
        and meta["platform"] == device["family"]
        and re.search(r"\bVersion/[\d.]+", ua)
        and "Safari/" in ua
        and "AppleWebKit/" in ua
        and "Mobile/" in ua
        and not re.search(
            r"Headless|WebDriver|WebView|Simulator|Macintosh|Android|Windows|CriOS|FxiOS|EdgiOS|OPiOS|Chrome/|Firefox/|GSA/|DuckDuckGo|Brave/|YaBrowser",
            ua,
            re.IGNORECASE,
        ),
        "recognizable physical iPhone/iPad Safari required",
    )
    check(
        all(meta[k] is True for k in ("secure", "locks", "storage", "crypto")), "required browser API missing"
    )
    for k in ("cacheCount", "databases", "workers"):
        check(
            type(meta[k]) is int and (meta[k] == 0 if pre else meta[k] > 0),
            "fresh identifiable storage and service worker required",
        )
    check(meta["controlledBy"] == (None if pre else site), "wrong service worker before or after")


def bounds(before, after):
    offsets = []
    for group in (before, after):
        check(len(group) == 3, "three clock samples required")
        prev = 0
        for start, wall, end in group:
            check(
                all(type(t) == int and t > 0 for t in (start, wall, end))
                and prev <= start
                and 0 < end - start < 750_000_000,
                "invalid device clock response",
            )
            prev = end
            offsets.extend((wall - end, wall - start))
    lo, hi = min(offsets) - 25_000_000, max(offsets) + 25_000_000
    check(hi - lo < 1_000_000_000, "clock drift")
    return lo, hi


def outage(closed, reopen, report, offset):
    elapsed = reopen["tickNs"] - closed["tickNs"]
    check(
        elapsed >= 20_000_000_000
        and abs(reopen["timeNs"] - closed["timeNs"] - elapsed) < 100_000_000
        and closed["reserved"] is True,
        "outage not established",
    )
    frame = report["receipt"]
    prior, later = report["failures"]
    check(
        frame["transfer"] == 0
        and frame["version"] == "B2"
        and all(
            set(item) == {"failure", "wallMs"} and item["failure"] in ("TypeError", "TimeoutError")
            for item in (prior, later)
        ),
        "offline boot must have two network failures and no transfer",
    )
    start, end = frame["navigationMs"], report["offlineEnd"]
    check(start <= prior["wallMs"] < frame["wallMs"] <= later["wallMs"] <= end, "offline operation order")
    low, high = offset
    check(
        closed["timeNs"] < start * 1e6 - high and end * 1e6 - low < reopen["timeNs"],
        "offline boot outside calibrated outage",
    )
    return elapsed


def stable(report):
    data = copy.deepcopy(report)
    if data["event"] == "first":
        del data["platform"], data["browser"]
    if data["event"] == "offline":
        del data["offlineEnd"], data["failures"]
    if data["event"] == "late":
        for name in ("origin", "readyMs", "clickMs", "openMs", "receivedMs", "rejectedMs"):
            del data["activation"][name]
    for key in ("receipt", "rival"):
        if key in data:
            frame = data[key]
            for k in ("heap", "transfer", "wallMs", "navigationMs", "startMs"):
                del frame[k]
            del frame["result"]["instance"], frame["result"]["frameMs"]
            frame["attempt"] = frame["attempt"] is not None
    if "second" in data:
        del data["second"]["instance"], data["second"]["frameMs"]
    return canonical(data)


def timing(v):
    return type(v) in (int, float) and math.isfinite(v) and 0 <= v < 180000


def measured(frame, kit, seen, previous):
    check(
        timing(frame["startMs"])
        and timing(frame["result"]["frameMs"])
        and type(frame["heap"]) is int
        and 0 < frame["heap"] <= 2**32
        and frame["heap"] % 65536 == 0
        and type(frame["transfer"]) is int
        and frame["transfer"] >= 0,
        "runtime measurements",
    )
    check(
        type(frame["navigationMs"]) in (int, float)
        and type(frame["wallMs"]) is int
        and 0 < frame["navigationMs"] <= frame["wallMs"]
        and previous <= frame["navigationMs"],
        "non-monotone launches",
    )
    instance = frame["result"]["instance"]
    check(isinstance(instance, str), "missing instance")
    for uid in (instance, frame["attempt"]):
        if uid is not None:
            check(
                isinstance(uid, str)
                and str(UUID(uid)) == uid
                and UUID(uid).version == 4
                and uid not in seen
                and sha(uid.encode()) not in kit.excluded,
                "fresh executions required",
            )
            seen.add(uid)


def business(reports, kit):
    check(
        [stable(r) for r in reports] == [stable(r) for r in kit.reports],
        "changed business, site, host or generation",
    )
    seen = set()
    launches = [r[k] for r in reports for k in ("receipt", "rival") if k in r]
    previous = 0
    for frame in launches:
        measured(frame, kit, seen, previous)
        previous = frame["wallMs"]
    second = reports[1]["second"]
    check(
        len(seen) == 12
        and len(launches) == 9
        and second["instance"] == launches[0]["result"]["instance"]
        and timing(second["frameMs"]),
        "original A must remain active until reload",
    )
    return launches


def activation(ready, late, site):
    stage = late["receipt"]
    active = late["activation"]
    rival = late["rival"]
    check(
        ready["event"] == "ready"
        and ready["phase"] == "late"
        and canonical(ready["receipt"]) == canonical(stage)
        and ready["readyMs"] == active["readyMs"]
        and stage["version"] == "B3"
        and stage["generation"] == 8,
        "B3 readiness",
    )
    check(
        active["origin"] == site
        and active["mode"] == "gesture"
        and all(active[k] is True for k in ("trusted", "visible", "active", "accepted", "matched")),
        "unverified popup or wrong origin",
    )
    seq = [
        stage["wallMs"],
        active["readyMs"],
        active["clickMs"],
        active["openMs"],
        rival["navigationMs"],
        rival["wallMs"],
        active["receivedMs"],
        active["rejectedMs"],
    ]
    check(
        all(type(active[key]) is int for key in ("readyMs", "clickMs", "openMs", "receivedMs", "rejectedMs"))
        and all(a <= b + 1 for a, b in itertools.pairwise(seq))
        and rival["reason"] == "unconfirmed"
        and late["rejection"] == "stale_health",
        "late confirmation or timing",
    )


def delivery(rows, kit):
    check(rows and rows[0].get("action") == "prepared", "Safari session header required")
    initial = set()
    packages = set()
    phase = 0
    serving = False
    actions = []
    reports = []
    for row in rows:
        act = row["action"]
        if act == "launch" or (act == "bound" and phase == 4):
            serving = True
        if act in ("closed", "after", "released"):
            serving = False
        if act == "get":
            path = row["path"]
            check(serving and path in kit.files and row["sha256"] == kit.files[path], "wrong response")
            if path.startswith("/packages/"):
                check(offered(path, phase), "premature package")
                packages.add((phase, path))
            elif phase == 0:
                initial.add(path)
            continue
        if act == "report":
            check(isinstance(row.get("data"), dict), "Safari application report required")
            phase += 1
            reports.append(row["data"])
        actions.append(act)
    expected = [
        "prepared",
        "bound",
        "before",
        "clockBefore",
        "launch",
        *["report"] * 4,
        "closed",
        "reopen",
        "bound",
        "probe",
        "report",
        "report",
        "ready",
        "report",
        "report",
        "report",
        "after",
        "clockAfter",
        "released",
        "returned",
    ]
    check(actions == expected and tuple(r["event"] for r in reports) == ORDER, "incomplete lifecycle")
    check(initial == {p for p in kit.files if not p.startswith("/packages/")}, "incomplete initial site")
    check(
        packages
        == {(n, p) for p in kit.files if p.startswith("/packages/") for n in (1, 2, 5, 7) if offered(p, n)},
        "incomplete updates",
    )
    return reports


def review(rows, kit):
    reports = delivery(rows, kit)
    m = {r["action"]: r for r in rows}
    initial = m["prepared"]
    check(
        initial["inventory"] == kit.inventory
        and initial["identity"] == kit.identity
        and initial["mac"] == "darwin"
        and initial["pairedSingleDevice"] is True,
        "test receipt identity",
    )
    origin(initial["origin"])
    check(re.fullmatch(r"[a-f0-9]{64}", m["launch"]["urlSha256"]), "missing launch identity")
    check(type(initial["port"]) is int and 1024 <= initial["port"] <= 65535, "host listener")
    device = initial["device"]
    hardware(device)
    check(m["returned"]["device"] == device and m["returned"]["listenerClosed"] is True, "equipment changed")
    check(
        all(a["tickNs"] <= b["tickNs"] and a["timeNs"] <= b["timeNs"] for a, b in itertools.pairwise(rows)),
        "host time",
    )
    for row in rows:
        if row["action"] in ("bound", "closed", "reopen", "released"):
            check(row["address"] == "127.0.0.1" and row["port"] == initial["port"], "changed listener")
    before, after = m["before"]["description"], m["after"]["description"]
    browser(before, device, True, kit.identity["site"])
    browser(after, device, False, kit.identity["site"])
    check(
        before["agent"] == reports[0]["browser"] == after["agent"]
        and before["platform"] == reports[0]["platform"] == after["platform"],
        "changed Safari environment",
    )
    pre, post = m["clockBefore"]["samples"], m["clockAfter"]["samples"]
    for group, left, right in ((pre, "before", "clockBefore"), (post, "after", "clockAfter")):
        check(
            m[left]["timeNs"] <= group[0][0] and group[-1][2] <= m[right]["timeNs"], "clock record misplaced"
        )
    offset = bounds(pre, post)
    for row in rows:
        if row["action"] not in ("report", "ready"):
            continue
        for k in ("receipt", "rival"):
            if k not in row["data"]:
                continue
            frame = row["data"][k]
            check(
                m["launch"]["timeNs"] <= frame["navigationMs"] * 1e6 - offset[0]
                and frame["wallMs"] * 1e6 - offset[1] <= row["timeNs"],
                "stale or future frame",
            )
    launches = business(reports, kit)
    activation(m["ready"]["data"], reports[6], initial["origin"])
    duration = outage(m["closed"], m["reopen"], reports[4], offset)
    return {
        "scope": "RFPORT-04 Safari site replay",
        "identity": kit.identity,
        "inventory": kit.inventory,
        "device": device,
        "browser": before["agent"],
        "origin": initial["origin"],
        "stopNs": duration,
        "offsetNs": list(offset),
        "instances": len(launches),
        "frames": len(launches) + 1,
        "versions": [r["version"] for r in launches],
        "firstMs": [r["startMs"] for r in launches],
        "heap": [r["heap"] for r in launches],
        "frameMs": [r["result"]["frameMs"] for r in launches] + [reports[1]["second"]["frameMs"]],
        "late": reports[6]["rejection"],
        "confirmed": reports[-1]["confirmed"],
        "gesture": "trusted browser event",
        "pairing": "operator confirmed single USB device, model checked twice",
        "reviewRequired": ["matching handset and Safari", "operator input", "route isolation and cleanup"],
        "distribution": "unassessed",
        "separateCacheDamageProbe": "not run",
    }


def journal(out, pin, kit):
    raw = (out / "events.jsonl").read_bytes()
    check(sha(raw) == pin, "external journal pin")
    result = review([parse(line) for line in raw.splitlines()], kit)
    result["events"] = pin
    return result


def replay(out, pin, kit):
    check(
        out.is_dir()
        and not out.is_symlink()
        and {p.name for p in out.iterdir()} == {"events.jsonl", "result.json"}
        and all(p.is_file() and not p.is_symlink() for p in out.iterdir()),
        "incomplete or failed capture",
    )
    confirmed = journal(out, pin, kit)
    check(canonical(confirmed) == canonical(parse((out / "result.json").read_bytes())), "result changed")
    return confirmed


if __name__ == "__main__":
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--inventory-pin", required=True)
    p.add_argument("--out", required=True, type=Path)
    p.add_argument("--pin", required=True)
    args = p.parse_args()
    confirmed = replay(args.out, args.pin, validate(HERE, args.inventory_pin))
    print(json.dumps(confirmed, indent=2))
