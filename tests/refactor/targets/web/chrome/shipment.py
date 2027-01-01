"""Read an original RFPORT-04 desktop delivery, without invoking a signer."""

from __future__ import annotations

import base64
import hashlib
import importlib.util
import json
import shutil
import subprocess
import sys
from dataclasses import dataclass
from pathlib import Path
from zipfile import ZipFile

HERE = Path(__file__).resolve().parent
WEB = HERE.parent
ROOT = WEB.parents[3]
LIB = ROOT / "tests/library/platform/mobile_web"

# These digests were recorded before this driver was moved into the checkout.
# The original event pin binds the exact files in <out>/tools, including both
# verify_mobile.py files. Never import or execute copies from an evidence folder.
ARCHIVED_EVENTS = "62e7e64cb476d929d71c175832a2b884b0206d3335c74af60020306edd68660c"
ARCHIVED_RESULT = "2fde2144ab5e995c7b4d63e970d33285b05fc16954a5eb9cde9e92515457ac78"
ARCHIVED_DESKTOP = "87b9ad9da49d1c5f55e590793ff214cf312561806891d7a0d822176cbfae4d84"
ARCHIVED_ZIP = "b10cb207952dfee689f03010b37af441e6f09db6d88f3ffa4191a3b8d271ba2f"


def check(condition, message):
    if not condition:
        raise ValueError(message)


def sha(data):
    return hashlib.sha256(data).hexdigest()


def digest(path):
    with path.open("rb") as source:
        return hashlib.file_digest(source, "sha256").hexdigest()


def load(name, source):
    spec = importlib.util.spec_from_file_location(name, source)
    module = importlib.util.module_from_spec(spec)
    sys.modules[name] = module
    spec.loader.exec_module(module)
    return module


def helpers():
    # The WebView and library drivers use the same unqualified module names.
    # Restore even a caller's existing imports on failure.
    names = (
        "build",
        "verify",
        "verify_mobile",
        "shell_apk",
        "rf_chrome_web",
        "rf_chrome_desktop",
        "rf_chrome_cdp",
    )
    previous = {name: sys.modules.get(name) for name in names}
    try:
        load("build", WEB / "build.py")
        load("verify", WEB / "verify.py")
        desktop = load("rf_chrome_desktop", WEB / "run.py")
        replay = load("verify_mobile", WEB / "verify_mobile.py")
        load("shell_apk", WEB / "shell_apk.py")
        http = load("rf_chrome_web", WEB / "mobile.py")
        load("verify_mobile", LIB / "verify_mobile.py")
        cdp = load("rf_chrome_cdp", LIB / "cdp_capture.py")
        return desktop, replay, http, cdp
    finally:
        for name, module in previous.items():
            if module is None:
                sys.modules.pop(name, None)
            else:
                sys.modules[name] = module


desktop, vm, mobile, cdp = helpers()


def sources():
    local = ("shipment.py", "signatures.cjs", "service.py", "page.py", "capture.py", "evidence.py")
    shared = [
        WEB / name
        for name in ("mobile.py", "verify_mobile.py", "shell_apk.py", "run.py", "verify.py", "build.py")
    ]
    shared += [LIB / "cdp_capture.py", LIB / "verify_mobile.py", ROOT / "tests/refactor/startup/run.py"]
    return {
        **{name: HERE / name for name in local},
        **{"project/" + p.relative_to(ROOT).as_posix(): p for p in shared},
    }


def snapshot_tools(out):
    hashes = {}
    for name, src in sources().items():
        data = src.read_bytes()
        hashes[name] = sha(data)
        dst = out / "tools" / name
        dst.parent.mkdir(parents=True, exist_ok=True)
        with dst.open("xb") as target:
            target.write(data)
    return hashes


def check_tools(out, pins, historic):
    root = out / "tools"
    expected = sources()
    if historic:
        names = {
            "capture_mobile.py",
            "evidence_android.py",
            "frozen.py",
            "page_chrome.py",
            "service.py",
            "warmup.py",
        }
        names.update(
            name
            for name in expected
            if name.startswith("project/")
            and Path(name).name in ("cdp_capture.py", "verify_mobile.py", "mobile.py", "shell_apk.py")
        )
        check(set(pins) == names, "original eleven tool files required")
    else:
        check(pins == {name: digest(p) for name, p in expected.items()}, "use matching revision of the tools")
    check(not root.is_symlink() and root.resolve().is_relative_to(out.resolve()), "tool directory moved")
    actual = {p.relative_to(root).as_posix(): p for p in root.rglob("*") if p.is_file()}
    check(set(actual) == set(pins), "incomplete or unexpected tools")
    for name, path in actual.items():
        check(
            not path.is_symlink()
            and path.resolve().is_relative_to(root.resolve())
            and digest(path) == pins[name],
            "changed tool " + name,
        )


def signatures(blobs, version_order):
    # Check exact received bytes, without re-serializing signed descriptors.
    packets = []
    for name in version_order:
        prefix = "/baseline/" if name == "A" else f"/packages/{name}/"
        message = blobs[prefix + "manifest.json"][1]
        sig = blobs[prefix + "manifest.sig"][1]
        packets.append(
            {
                "version": name,
                "manifest": base64.b64encode(message).decode("ascii"),
                "signature": base64.b64encode(sig).decode("ascii"),
            }
        )
    key = vm.document(blobs["/client.json"][1])["key"]
    data = json.dumps({"key": key, "packets": packets}).encode()
    node = shutil.which("node")
    check(node, "Node.js required to verify the six signatures")
    proc = subprocess.run(
        [node, HERE / "signatures.cjs"], input=data, capture_output=True, timeout=30, check=False
    )
    expected = sha(base64.b64decode(key, validate=True))
    check(proc.returncode == 0 and proc.stdout == expected.encode(), "signed package mismatch")
    return expected


def identities(rows):
    seen = set()
    for event in rows:
        for role in ("receipt", "rival"):
            frame = event.get("report", {}).get(role)
            if frame:
                seen.add(frame["result"]["instance"])
                if frame["attempt"] is not None:
                    seen.add(frame["attempt"])
    check(len(seen) == 12, "expected nine desktop launches and three attempts")
    return seen


def archived_ids(path, desktop_pin):
    check(
        path is not None and digest(path) == ARCHIVED_ZIP and desktop_pin == ARCHIVED_DESKTOP,
        "original desktop shipping ZIP and first run required",
    )
    with ZipFile(path) as bundle:
        prefix = "RFPORT04/"
        index = vm.document(bundle.read(prefix + "checks.json"))
        check(len(bundle.infolist()) == len(index["files"]) + 1, "archive inventory")
        for name, expected in index["files"].items():
            check(sha(bundle.read(prefix + name)) == expected, "archive member")
        for run in ("first", "repeat", "cache"):
            check(
                sha(bundle.read(prefix + run + "/events.jsonl")) == index["events"][run],
                "archived event identity",
            )
        check(index["events"]["first"] == desktop_pin, "wrong desktop archive")
        return identities(
            vm.document(line) for line in bundle.read(prefix + "repeat/events.jsonl").splitlines()
        )


@dataclass(frozen=True)
class Delivery:
    identity: dict
    blobs: dict
    reference: list
    old_ids: set


def freeze(source, pin, archive=None):
    check(
        (pin == ARCHIVED_DESKTOP) == (archive is not None),
        "supply --archive exactly for the original archived desktop producer",
    )
    source = source.resolve(strict=True)
    accepted = desktop.verify_run(source, pin)
    check(
        accepted["task"] == "RFPORT-04-GESTURE" and "replayOf" not in accepted,
        "original desktop gesture run required",
    )
    raw = (source / "events.jsonl").read_bytes()
    check(sha(raw) == pin, "desktop events changed")
    rows = [vm.document(line) for line in raw.splitlines()]
    sealed, delivered = rows[2], rows[10]
    names = [e["manifest"]["version"] for e in rows if e["action"] == "issued"]
    check(names == ["A", "B", "B2", "B3", "B4", "Wrong"], "unexpected package set")
    blobs = {}
    for base, files, prefix in [
        (source / "install", sealed["files"], ""),
        (source / "packages", delivered["files"], "/packages"),
    ]:
        for name, expected in files.items():
            p = base / name
            check(not p.is_symlink() and p.resolve().is_relative_to(base.resolve()), "unsafe resource")
            data = p.read_bytes()
            check(sha(data) == expected, "resource changed")
            if prefix or name.startswith("site/"):
                route = prefix + "/" + (name if prefix else name[5:])
                check(route not in blobs and "?" not in route and "#" not in route, "ambiguous route")
                blobs[route] = (expected, data)
    check(blobs["/files.json"][0] == accepted["site"] == sealed["site"], "site index changed")
    old_ids = identities(rows)
    if archive is not None:
        old_ids.update(archived_ids(archive, pin))
        check(len(old_ids) == 24, "reused desktop identities")
    info = {
        "producer": pin,
        "site": accepted["site"],
        "publicKey": signatures(blobs, names),
        "host": accepted["host"]["host"],
        "archive": ARCHIVED_ZIP if archive else None,
        "wasm": accepted["wasm"],
        "store": blobs["/store.js"][0],
        "boot": blobs["/boot.js"][0],
        "worker": blobs["/worker.js"][0],
        "signers": 1,
        "manifests": len(names),
        "installationFiles": len(sealed["files"]),
        "servedFiles": len(blobs) - len(delivered["files"]),
        "updateFiles": len(delivered["files"]),
    }
    reports = [row["report"] for row in rows if row["action"] == "browser"]
    return Delivery(info, blobs, reports, old_ids)
