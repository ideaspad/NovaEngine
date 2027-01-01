"""Exercise the offline field verifier on an isolated, explicitly enumerated evidence copy."""
from __future__ import annotations

import argparse
from pathlib import Path
import shutil
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
from audit import ROOT, digest, mobile, phone, require

EVIDENCE = (
    "session.json", "start.json", "sealed.json", "client.apk", "calls.jsonl", "events.jsonl",
    "installed.json", "accept.json", "recovered.json", "build.json", "trace.json", "cleanup.json",
    "late/B.cs", "late/Score.cs", "build/B/Eligibility/Score.cs", "build/B/Rule/B.cs",
    "build/Host/publisher.spki", "install/Binding.dll", "install/Host.dll", "install/Host.deps.json",
    "install/Host.runtimeconfig.json", "install/scores.json", "install/baseline/Rule.dll",
    "install/baseline/manifest.json", "install/baseline/manifest.sig",
    *(f"offers/{v}/{f}" for v in ("B", "B2", "Missing")
      for f in ("Rule.dll", "Eligibility.dll", "manifest.json", "manifest.sig")),
)


def run(args):
    root = args.root.resolve(strict=True)
    out = args.out.resolve()
    require(not out.is_relative_to(root) and not out.is_relative_to(ROOT), "fresh external directory required")
    params = (args.summary_pin, args.seal_pin, args.sdk, args.java, args.accept_pin)
    initial = mobile(root, *params)
    out.mkdir(parents=True, exist_ok=False)
    copy = out / "trial"
    for name in EVIDENCE:
        source, dest = root / name, copy / name
        require(source.resolve(strict=True) == source, "unexpected redirected input")
        dest.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(source, dest)
    require(mobile(copy, *params) == initial, "detached evidence replay failed")

    rejected = {}
    for name in EVIDENCE:
        file = copy / name
        original = file.read_bytes()
        try:
            file.write_bytes(original[:-1] + bytes([original[-1] ^ 1]))
            try:
                mobile(copy, *params)
            except (ValueError, AssertionError) as error:
                rejected[name] = type(error).__name__
            else:
                raise AssertionError("accepted modified " + name)
        finally:
            file.write_bytes(original)
        require(digest(file) == digest(root / name), "restore failed")
    require(mobile(copy, *params) == initial == mobile(root, *params), "recovery failed")
    report = dict(session=args.summary_pin, rejected=rejected, restored=True, deviceExecution="not_run")
    print("rejected", len(rejected), "restored", phone.save(out / "rejections.json", report))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    for name in ("root", "out", "sdk", "java"):
        parser.add_argument("--" + name, type=Path, required=True)
    for name in ("seal-pin", "summary-pin", "accept-pin"):
        parser.add_argument("--" + name, required=True)
    run(parser.parse_args())
