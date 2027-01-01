"""Verify the sealed Safari kit without starting a browser, device tool or server."""

from __future__ import annotations

import argparse
import base64
import hashlib
import json
import shutil
import subprocess
from dataclasses import dataclass
from pathlib import Path

HERE = Path(__file__).resolve().parent
CONTENT = ("README.md", "handoff.py", "receive.py", "replay.py", "control.js", "test_handoff.py")
ANCHORS = {
    "desktopZip": "b10cb207952dfee689f03010b37af441e6f09db6d88f3ffa4191a3b8d271ba2f",
    "producer": "87b9ad9da49d1c5f55e590793ff214cf312561806891d7a0d822176cbfae4d84",
    "events.jsonl": "62e7e64cb476d929d71c175832a2b884b0206d3335c74af60020306edd68660c",
    "result.json": "2fde2144ab5e995c7b4d63e970d33285b05fc16954a5eb9cde9e92515457ac78",
    "warmup.jsonl": "98dc7dfbbfdc9309aa2830211a43bcff3a77d4a23a1d28c3a3ca4c4df9794f25",
}
ORDER = ("first", "mixed", "retry", "disconnect", "offline", "lost", "late", "recovered", "complete")


def check(ok, reason):
    if not ok:
        raise ValueError(reason)


def sha(data):
    return hashlib.sha256(data).hexdigest()


def digest(p):
    with p.open("rb") as f:
        return hashlib.file_digest(f, "sha256").hexdigest()


def canonical(obj):
    return json.dumps(obj, sort_keys=True, separators=(",", ":"), allow_nan=False)


def parse(data):
    def unique(items):
        obj = dict(items)
        check(len(obj) == len(items), "duplicate field")
        return obj

    obj = json.loads(data, object_pairs_hook=unique)
    canonical(obj)
    return obj


def offered(route, phase):
    group = route.removeprefix("/packages/").split("/")[0]
    return group in {1: ("B", "Wrong", "old.dll"), 2: ("B", "B2"), 5: ("B3",), 7: ("B4",)}.get(phase, ())


def signatures(helper, blobs, client, identity):
    packets = []
    for name in ("A", "B", "B2", "B3", "B4", "Wrong"):
        prefix = "/baseline/" if name == "A" else f"/packages/{name}/"
        raw = blobs[prefix + "manifest.json"]
        signature = blobs[prefix + "manifest.sig"]
        descriptor = parse(raw)
        for key, value in client["contract"].items():
            expected = "0" * 64 if name == "Wrong" and key == "binding" else value
            check(descriptor[key] == expected, "wrong package contract")
        check(
            descriptor["version"] == name and descriptor["module"] == sha(blobs[prefix + "Rule.dll"]), "rule"
        )
        dependency = "" if name == "A" else sha(blobs[prefix + "Eligibility.dll"])
        check(descriptor["eligibility"] == dependency, "dependency")
        packets.append(
            {
                "version": name,
                "manifest": base64.b64encode(raw).decode(),
                "signature": base64.b64encode(signature).decode(),
            }
        )
    node = shutil.which("node")
    check(node, "Node.js required")
    result = subprocess.run(
        [node, helper],
        input=canonical({"key": client["key"], "packets": packets}).encode(),
        capture_output=True,
        timeout=30,
        check=False,
    )
    check(
        result.returncode == 0 and result.stdout == identity["publicKey"].encode(), "signature verification"
    )


@dataclass(frozen=True)
class Kit:
    inventory: str
    identity: dict
    files: dict
    blobs: dict
    reports: list
    excluded: set
    script: bytes

    def summary(self):
        return {
            "inventory": self.inventory,
            "originals": ANCHORS,
            "identity": self.identity,
            "androidReports": len(self.reports),
            "excludedIdentities": len(self.excluded),
            "safari": "unmeasured",
            "distribution": "unassessed",
        }


def validate(root, pin):
    check(not root.is_symlink(), "kit symlink")
    path = root / "inventory.json"
    check(not path.is_symlink(), "inventory symlink")
    raw = path.read_bytes()
    check(sha(raw) == pin, "external inventory pin")
    info = parse(raw)
    check(info["schema"] == "RFPORT-04-SAFARI/1" and info["originals"] == ANCHORS, "wrong recording")
    expect = info["files"]
    actual = {}
    for item in root.rglob("*"):
        check(not item.is_symlink() and item.resolve().is_relative_to(root.resolve()), "kit link")
        if item.is_dir():
            continue
        rel = item.relative_to(root).as_posix()
        check(item.is_file() and (rel in expect or rel == "inventory.json"), "unexpected handoff file")
        if rel != "inventory.json":
            data = item.read_bytes()
            check(sha(data) == expect[rel], "changed handoff file " + rel)
            actual[rel] = data
    check(set(actual) == set(expect), "missing handoff file")
    for name in ("events.jsonl", "result.json", "warmup.jsonl"):
        check(sha(actual["android/" + name]) == ANCHORS[name], "wrong Android proof")
    phone = parse(actual["android/result.json"])
    rows = [parse(s) for s in actual["android/events.jsonl"].splitlines()]
    check(
        phone["events"] == ANCHORS["events.jsonl"]
        and phone["warmup"] == ANCHORS["warmup.jsonl"]
        and rows[-1]["warmup"] == phone["warmup"]
        and phone["homeReturned"] is True,
        "phone lifecycle",
    )
    identity = phone["identity"]
    check(
        info["identity"] == rows[0]["identity"] == identity
        and identity["archive"] == ANCHORS["desktopZip"]
        and identity["producer"] == ANCHORS["producer"]
        and len(rows[0]["scripts"]) == 11,
        "phone origin",
    )
    reports = [r["report"] for r in rows if r["action"] == "report"]
    check(tuple(r["event"] for r in reports) == ORDER, "Android order")
    files = {r["path"]: r["sha256"] for r in rows if r["action"] == "get"}
    blobs = {}
    for route, h in files.items():
        relative = route[1:] if route.startswith("/packages/") else "install/site" + route
        data = actual["delivery/" + relative]
        check(sha(data) == h, "changed response")
        blobs[route] = data
    check(len(blobs) == 212 and len(actual) == len(CONTENT) + len(blobs) + 5, "unexpected distribution")
    site = {k[1:]: v for k, v in files.items() if not k.startswith("/packages/") and k != "/files.json"}
    check(
        files["/files.json"] == identity["site"] and site == parse(blobs["/files.json"]) and len(site) == 190,
        "service worker inventory",
    )
    client = parse(blobs["/client.json"])
    check(
        sha(actual["delivery/install/Binding.dll"]) == client["contract"]["binding"]
        and client["contract"]["host"] == identity["host"]
        and files["/scores.json"] == client["contract"]["content"],
        "host, binding or scores",
    )
    signatures(root / "signatures.cjs", blobs, client, identity)
    excluded = set(info["excludedDesktopExecutions"])
    check(len(excluded) == 24, "desktop identities missing")
    for report in reports:
        for field in ("receipt", "rival"):
            if field in report:
                launch = report[field]
                for uid in (launch["result"]["instance"], launch["attempt"]):
                    if uid:
                        excluded.add(sha(uid.encode()))
    check(len(excluded) == 36, "cross-platform identities")
    return Kit(pin, identity, files, blobs, reports, excluded, actual["control.js"])


if __name__ == "__main__":
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--inventory-pin", required=True)
    print(json.dumps(validate(HERE, p.parse_args().inventory_pin).summary(), indent=2))
