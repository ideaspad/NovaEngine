"""Local, one-use handoff for a reviewed APK and post-install business code."""
from __future__ import annotations

import argparse
import os
from pathlib import Path
import sys
import time

sys.path.insert(0, str(Path(__file__).resolve().parent))
from audit import ROOT, digest, document, phone, require, sealed, signed, snapshot, validate_late


def send(root, name, data):
    # The waiting collector must not see a partially written JSON message.
    # On Windows rename refuses to replace a previous handoff.
    require(os.name == "nt" and not root.is_relative_to(ROOT), "external Windows directory required")
    pending = root / (name + ".pending")
    pin = phone.save(pending, data)
    pending.rename(root / (name + ".json"))
    print(name, pin)


def permit(root, args):
    serial = os.environ.pop("NOVA_TEST_SERIAL", "")
    key = phone.serial_key(serial)
    frozen = sealed(root, args.seal_pin, True)
    require(frozen["apk"] == args.apk_pin, "different client")
    signed(root, args.sdk, args.java, frozen, True)
    phone.check_lease(serial, args.slot_owner)
    send(root, "permit", dict(owner=args.slot_owner, serialSha256=key, seal=args.seal_pin, apk=args.apk_pin))


def submit(root, installed_pin):
    ticket = document(root / "installed.json", installed_pin)
    start = document(root / "start.json")
    frozen = document(root / "sealed.json", start["seal"])
    first, = ticket["events"]
    require(ticket["apk"] == frozen["apk"] == ticket["installed"]["apk"]
            and ticket["calls"] == digest(root / "calls.jsonl")
            and first["step"] == "boot" and first["version"] == "A" and first["generation"] == 0
            and first["module"] == frozen["fixed"]["baseline/Rule.dll"]
            and phone.encode(first["allowed"]) == phone.encode([False, True, True, True]), "wrong A boundary")
    request = dict(installed=installed_pin, sources=snapshot(root / "late"), submittedNs=time.time_ns())
    validate_late(root, request, installed_pin)
    for name in request["sources"]:
        require(ticket["timeNs"] < (root / "late" / name).stat().st_mtime_ns <= request["submittedNs"],
                "expected new source after the observed A receipt")
    send(root, "accept", request)


def main():
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    modes = parser.add_subparsers(dest="mode", required=True)
    p = modes.add_parser("permit", allow_abbrev=False)
    for arg in ("root", "sdk", "java"):
        p.add_argument("--" + arg, type=Path, required=True)
    for arg in ("slot-owner", "seal-pin", "apk-pin"):
        p.add_argument("--" + arg, required=True)
    p = modes.add_parser("submit", allow_abbrev=False)
    p.add_argument("--root", type=Path, required=True)
    p.add_argument("--installed-pin", required=True)
    args = parser.parse_args()
    root = args.root.resolve(strict=True)
    if args.mode == "permit":
        permit(root, args)
    else:
        submit(root, args.installed_pin)


if __name__ == "__main__":
    main()
