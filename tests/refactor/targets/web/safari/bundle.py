"""Sender-only assembly. Verify the originals locally and export a minimal receiver kit."""

from __future__ import annotations

import argparse
import json
import sys
from pathlib import Path
from zipfile import ZIP_STORED, ZipFile, ZipInfo

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
from handoff import ANCHORS, CONTENT, canonical, check, digest, sha

sys.path.insert(0, str(HERE.parent / "chrome"))
from evidence import verify
from shipment import ROOT, freeze


def prepare(archive, desktop, android, output):
    check(
        output.is_absolute()
        and not output.exists()
        and not any(output.resolve().is_relative_to(p.resolve()) for p in (ROOT, desktop, android)),
        "new external ZIP required",
    )
    check(digest(archive) == ANCHORS["desktopZip"], "wrong shipping ZIP")
    proof = verify(
        argparse.Namespace(
            archive=archive,
            desktop=desktop,
            desktop_pin=ANCHORS["producer"],
            out=android,
            pin=ANCHORS["events.jsonl"],
            device_tag="raphael",
            model="Redmi K20 Pro Premium Edition",
            chrome_version="151.0.7922.71",
        )
    )
    original = freeze(desktop, ANCHORS["producer"], archive)
    check(proof["identity"] == original.identity, "cross-platform delivery mismatch")
    files = {name: (HERE / name).read_bytes() for name in CONTENT}
    files["signatures.cjs"] = (HERE.parent / "chrome/signatures.cjs").read_bytes()
    # Do not export the original command lines, personal paths or any of the
    # eleven host tool snapshots. Their digests remain in the pinned recording.
    for name in ("events.jsonl", "result.json", "warmup.jsonl"):
        data = (android / name).read_bytes()
        check(sha(data) == ANCHORS[name], "changed phone receipt")
        files["android/" + name] = data
    with ZipFile(archive) as source:
        for route, (pin, _) in original.blobs.items():
            rel = route[1:] if route.startswith("/packages/") else "install/site" + route
            data = source.read("RFPORT04/first/" + rel)
            check(sha(data) == pin, "ZIP and producer disagree")
            files["delivery/" + rel] = data
        binding = source.read("RFPORT04/first/install/Binding.dll")
        check(
            sha(binding) == json.loads(original.blobs["/client.json"][1])["contract"]["binding"],
            "binding mismatch",
        )
        files["delivery/install/Binding.dll"] = binding

    inventory = {
        "schema": "RFPORT-04-SAFARI/1",
        "originals": ANCHORS,
        "identity": original.identity,
        "excludedDesktopExecutions": sorted(sha(v.encode()) for v in original.old_ids),
        "files": {name: sha(content) for name, content in sorted(files.items())},
    }
    files["inventory.json"] = (canonical(inventory) + "\n").encode()
    with ZipFile(output, "x") as out:
        for name, content in sorted(files.items()):
            entry = ZipInfo("RFPORT04-Safari/" + name, date_time=(2000, 1, 1, 0, 0, 0))
            # The archive itself is independently pinned. zlib and zlib-ng
            # otherwise produce different archives for the same signed bytes.
            entry.compress_type = ZIP_STORED
            entry.create_system = 3
            entry.external_attr = 0o100644 << 16
            out.writestr(entry, content)
    return {
        "zip": digest(output),
        "inventory": sha(files["inventory.json"]),
        "members": len(files),
        "bytes": output.stat().st_size,
        "site": original.identity["site"],
        "android": proof["events"],
        "verifiedOriginalTools": 11,
        "shippedOriginalTools": 0,
        "safari": "unmeasured",
    }


if __name__ == "__main__":
    p = argparse.ArgumentParser(description=__doc__)
    for key in ("archive", "desktop", "android", "output"):
        p.add_argument("--" + key, type=Path, required=True)
    print(json.dumps(prepare(**vars(p.parse_args())), indent=2))
