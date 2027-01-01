"""Reconcile a completed CPU run with the PLCASE inputs, emitted commands and separate badge books."""

import argparse
from hashlib import sha256
import json
from pathlib import Path
import runpy
import struct


HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]


def require(ok, reason):
    if not ok:
        raise ValueError(reason)


def read(path, pin=None):
    data = path.read_bytes()
    if pin is not None:
        require(sha256(data).hexdigest() == pin, f"digest mismatch: {path.name}")
    return json.loads(data)


def book(work, route, expected):
    raw = work / "saves" / route / "badge/ledger/ledger.json"
    doc = read(raw)
    checksum = doc["checksum"]
    doc["checksum"] = ""
    require(sha256(json.dumps(doc, separators=(",", ":")).encode()).hexdigest() == checksum,
            f"{route}: ledger integrity")
    require((doc["app"], doc["kind"], doc["activity"], doc["player"]) == ("starfall", "ledger", "flight", "local"),
            f"{route}: ledger scope")
    balance = int(expected["won"])
    data = doc["data"]
    require(data["balance"] == len(data["requests"]) == balance, f"{route}: wrong number of credits")
    if not balance:
        return None
    receipt, = data["requests"]
    require(receipt["state"] == "claimed" and receipt["won"] is True and
            receipt["crystals"] == expected["gems"] and receipt["minimum"] == 6, f"{route}: wrong qualification")
    return receipt["requestId"]


def trace(work, cases, receipts):
    groups = {}
    with (work / "observations.jsonl").open(encoding="utf8") as stream:
        for line in stream:
            item = json.loads(line)
            groups.setdefault(item["name"], []).append(item)
    names = {"LLLLLLLL", "RLRLRLRL", "LRLRLLRL", "LRLRLRRL", "LRLRLRLL", "LRLRLRLR", "midpoint"}
    require(groups.keys() == names | {"late", "activation", "reload"}, "unexpected CPU traces")
    for name in names:
        frames = groups[name]
        require(len(frames) == cases[name]["frames"], f"{name}: missing steps")
        digest = sha256()
        seen = []
        for number, item in enumerate(frames, 1):
            view = item["view"]
            state = view["state"]
            words = item["rows"]
            require(item["number"] == state["frame"] == number and len(words) == 3 + 10 * words[2],
                    f"{name}: broken frame sequence")
            digest.update(struct.pack(f"<{len(words)}I", *words))
            if not view["decision"]:
                continue
            down = frames[number - 2]
            claim = view["decision"]
            seen.append(claim["request"])
            require(number > 1 and down["edge"] == 2 and item["edge"] == 3 and
                    down["x"] == item["x"] == 757 and down["y"] == item["y"] == 366 and
                    (down["view"]["world"], down["view"]["load"]) == (view["world"], view["load"]) and
                    down["view"]["state"]["badge"]["held"] and state["screen"] == "Won",
                    f"{name}: unrelated release")
            actual = state["badge"]
            require(claim["action"] == "claim" and claim["measure"] == "balance" and claim["accepted"] and
                    claim["before"] == down["view"]["state"]["measures"]["balance"] == 0 and
                    claim["after"] == state["measures"]["balance"] == actual["balance"] == 1 and
                    actual["requestId"] == claim["request"] and actual["credit"], f"{name}: inconsistent event")
            stars = sum(3500 <= tag <= 3511 for tag in words[10::10])
            require(stars == actual["effect"]["drawn"] == 12 and claim["feedback"], f"{name}: missing burst")
        require(seen == ([receipts[name]] if receipts[name] else []), f"{name}: unrelated ledger")
        require(digest.hexdigest() == cases[name]["commands"], f"{name}: changed draw stream")
    return sum(len(groups[name]) for name in names)


def verify(path, pin, live=False):
    report = read(path / "result.json", pin)
    inputs = read(path / "inputs.json", report["inputs"])
    if live:
        for key, digest in inputs["sources"].items():
            local = (ROOT / key).resolve(strict=True)
            require(local.is_relative_to(ROOT) and sha256(local.read_bytes()).hexdigest() == digest,
                    f"source mismatch: {key}")
    require(report["ok"] is True and report["mode"] == "CPU" and report["window"] is False, "unexpected scope")
    oracle = runpy.run_path(str(HERE.parent / "oracle/freeze.py"))["table"]("starfall")
    plans = [oracle["plan"](route, pause=True) for route in (*oracle["routes"](), "midpoint")]
    runs = report["runs"]
    require(runs["preview"]["checks"] == runs["pack"]["checks"], "inconsistent command streams")
    receipt_ids = set()
    frames = 0
    for kind in ("preview", "pack"):
        work, summary = path / kind, runs[kind]
        data = read(work / "checks.json", summary["checks"])
        require(sha256((work / "app/Game.Business.dll").read_bytes()).hexdigest() == summary["module"],
                "different business module")
        require(read(work / "routes.json", summary["actions"]) == plans, "operation table changed")
        cases = {item["route"]: item for item in data["cases"]}
        require(len(cases) == len(data["cases"]) == len(plans) == 257, "wrong route count")
        receipts = {}
        for plan in plans:
            route, expected = plan["route"], plan["result"]
            result = cases[route]
            require((result["tick"], result["gems"], result["won"]) ==
                    (expected["step"], expected["gems"], expected["won"]), f"{route}: result mismatch")
            receipts[route] = book(work, route, expected)
            if receipts[route]:
                require(receipts[route] not in receipt_ids, "reused receipt across independent saves")
                receipt_ids.add(receipts[route])
        if kind == "preview":
            frames = trace(work, cases, receipts)
    return dict(ok=True, scope="CPU", runs=2, routesPerRun=len(plans), independentBooks=2 * len(plans),
                credits=len(receipt_ids), previewFramesChecked=frames)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument("run", type=Path)
    parser.add_argument("--pin", required=True)
    parser.add_argument("--live", action="store_true")
    options = parser.parse_args()
    print(json.dumps(verify(options.run, options.pin, options.live)))
