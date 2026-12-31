"""Replay a desktop result against the original event pin and installed files."""
import argparse
import json
import math
from pathlib import Path
import re
from uuid import UUID

from build import boot, digest, identity, require, snapshot


def check_frame(result, fields, frame):
    version = fields["version"]
    expected = boot.EXPECTED["A" if version == "A" else "B"]
    require(result["entry"] == fields["entry"] and result["target"] == "browser-wasm" and
            result["runtime"] == fields["runtime"], "entry or runtime")
    require(result["module"] == fields["module"] and result["dependency"] == fields["eligibility"],
            "executed assembly digest")
    require(result["points"] == boot.POINTS and result["frame"] == frame, "frame inputs")
    for key in ("allowed", "visible"):
        values = result[key]
        require(all(type(value) is bool for value in values) and values == expected, "business result")
    require(math.isfinite(result["frameMs"]) and result["frameMs"] >= 0, "frame duration")


def check_reports(events, manifests, sealed, delivered):
    reports = [row["report"] for row in events if row["action"] == "browser"]
    require([(item["event"], item["phase"]) for item in reports] == [
        ("first", "start"), ("mixed", "start"), ("retry", "mixed"), ("disconnect", "valid"),
        ("offline", "offline"), ("lost", "lost"), ("late", "late"), ("recovered", "recovered"),
        ("complete", "last")], "browser sequence")
    first, mixed, retry, valid, offline, lost, late, recovered, last = reports
    require(first["platform"].startswith("Win") and re.search(r"\bChrome/\d+", first["browser"]) and
            not re.search("Android|Mobile|Headless", first["browser"]), "desktop Chrome required")
    require(mixed["faults"] == dict(signature="signature", missing="missing_dependency", binding="binding"),
            "preflight rejections")
    require(mixed["old"] == delivered["old.dll"] != manifests["B"]["eligibility"], "old dependency")
    check_frame(mixed["second"], manifests["A"], 2)
    require(mixed["second"]["instance"] == first["receipt"]["result"]["instance"], "live A changed")
    require(retry["blocked"] == "quarantined" and late["rejection"] == "stale_health",
            "quarantine or late health")
    for report, version, generation in ((mixed, "B", 1), (retry, "B2", 3), (lost, "B3", 7),
                                        (recovered, "B4", 10)):
        require(report["stage"] == dict(generation=generation, id=identity(manifests[version])), "stage")
    require(valid["confirmed"] == 5 and last["confirmed"] == 12, "confirmation")
    starts = [(first["receipt"], "A", 0, None), (retry["receipt"], "A", 2, "dependency_digest"),
              (valid["receipt"], "B2", 4, None), (offline["receipt"], "B2", 5, None),
              (lost["receipt"], "A", 6, "missing_dependency"), (late["receipt"], "B3", 8, None),
              (late["rival"], "A", 9, "unconfirmed"), (recovered["receipt"], "A", 9, None),
              (last["receipt"], "B4", 11, None)]
    instances, attempts, bindings = set(), set(), set()
    for receipt, version, generation, reason in starts:
        fields = manifests[version]
        require(receipt["version"] == version and receipt["id"] == identity(fields) and
                receipt["generation"] == generation and receipt["reason"] == reason, "selection")
        require(receipt["site"] == sealed["site"] and receipt["host"] == sealed["host"]["host"],
                "changed client")
        result = receipt["result"]
        check_frame(result, fields, 1)
        instances.add(UUID(result["instance"]))
        bindings.add(UUID(result["binding"]))
        if generation in (4, 8, 11):
            attempts.add(UUID(receipt["attempt"]))
        else:
            require(receipt["attempt"] is None, "unexpected attempt")
        require(0 < receipt["heap"] <= 2**32 and receipt["heap"] % 65536 == 0 and
                0 <= receipt["transfer"] and 0 < receipt["startMs"] < 180000, "runtime metrics")
    require(len(instances) == len(starts) and len(attempts) == 3 and len(bindings) == 1,
            "reused execution context or changed binding")
    closed, reopen = [item for item in events if item["action"] in ("closed", "reopen")]
    frame = offline["receipt"]
    before, after = offline["failures"]
    require(frame["transfer"] == 0 and all(probe["failure"] in ("TypeError", "TimeoutError")
                                           for probe in (before, after)),
            "offline probes")
    require(closed["port"] == reopen["port"] and closed["timeNs"] / 1e6 <
            frame["navigationMs"] <= before["wallMs"] < frame["wallMs"] <= after["wallMs"] <= offline["offlineEnd"] <
            reopen["timeNs"] / 1e6, "offline execution outside listener gap")
    return dict(browser=first["browser"], instances=len(instances), frames=len(instances) + 1,
                firstMs=[r["startMs"] for r, *_ in starts], wasmHeap=[r["heap"] for r, *_ in starts],
                frameMs=[r["result"]["frameMs"] for r, *_ in starts])


def verify(out, pin):
    path = out / "events.jsonl"
    require(digest(path) == pin, "event pin")
    events = [json.loads(line) for line in path.read_text(encoding="utf-8").splitlines()]
    require([row["action"] for row in events] == [
        "environment", "issued", "sealed", "launched", "browser", "issued", "issued", "issued", "issued",
        "issued", "delivered", "browser", "browser", "browser", "closed", "reopen", "ping", "browser", "browser",
        "browser", "browser", "browser"], "build order")
    sealed = events[2]
    delivered = events[10]["files"]
    site = out / "install/site"
    require(snapshot(out / "install") == sealed["files"] and snapshot(out / "packages") == delivered,
            "changed package or client")
    files = snapshot(site)
    require(files.pop("files.json") == sealed["site"] == identity(files), "site seal")
    host = {k: v for k, v in files.items() if k != "client.json" and not k.startswith("baseline/")}
    require(identity(host) == sealed["host"]["host"] and files["scores.json"] == sealed["host"]["content"]
            and digest(out / "install/Binding.dll") == sealed["host"]["binding"], "host seal")
    require([v for k, v in files.items() if k.endswith(".wasm")] == [sealed["wasm"]]
            and [v for k, v in files.items() if k.startswith("_framework/Binding.")
                 and k.endswith(".dll")] == [sealed["host"]["binding"]], "runtime or binding mismatch")
    manifests = {}
    for issued in (item for item in events if item["action"] == "issued"):
        fields = issued["manifest"]
        name = fields["version"]
        require(name in {"A", "B", "B2", "B3", "B4", "Wrong"} and name not in manifests, "delivery")
        folder = site / "baseline" if name == "A" else out / "packages" / name
        require(snapshot(folder) == issued["files"] and identity(fields) == digest(folder / "manifest.json")
                and digest(folder / "Rule.dll") == fields["module"], "manifest or module")
        if name != "A":
            require(digest(folder / "Eligibility.dll") == fields["eligibility"], "dependency")
        else:
            require(fields["eligibility"] == "", "unexpected baseline helper")
        for key, value in sealed["host"].items():
            expected = "0" * 64 if name == "Wrong" and key == "binding" else value
            require(fields[key] == expected, "package baseline")
        manifests[name] = fields
    require(manifests["A"]["module"] != manifests["B"]["module"] and all(
        manifests[name]["module"] == manifests["B"]["module"] and
        manifests[name]["eligibility"] == manifests["B"]["eligibility"] for name in ("B2", "B3", "B4")),
        "unexpected rule substitution")
    metrics = check_reports(events, manifests, sealed, delivered)
    return dict(task="RFPORT-04-DESKTOP", events=pin, host=sealed["host"], site=sealed["site"], wasm=sealed["wasm"],
                modules={name: fields["module"] for name, fields in manifests.items() if name in ("A", "B")},
                siteBytes=sum(p.stat().st_size for p in site.rglob("*") if p.is_file()),
                updateBytes=sum(p.stat().st_size for p in (out / "packages/B").iterdir()),
                android="unmeasured", ios="unmeasured", distribution="unassessed", **metrics)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--pin", required=True)
    print(json.dumps(verify(**vars(parser.parse_args())), indent=2))
