"""Replay a frozen V04 desktop receipt. Does not launch the browser or accept a mobile result."""
import argparse
import hashlib
import json
import math
from pathlib import Path
import re
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "web"))
from run_web import manifest, validate


def checked(path, pin=None):
    def integer(text):
        value = int(text)
        if abs(value) > (1 << 53) - 1:
            raise ValueError("browser integer outside exact JavaScript range")
        return value

    def unique(pairs):
        obj = dict(pairs)
        if len(obj) != len(pairs):
            raise ValueError("duplicate receipt key")
        return obj

    data = path.read_bytes()
    if pin is not None and hashlib.sha256(data).hexdigest() != pin:
        raise ValueError(f"wrong input digest for {path.name}")
    return json.loads(data.decode("utf-8"), object_pairs_hook=unique, parse_int=integer)


def replay(deployment, manifest_pin, receipt, receipt_pin):
    if not all(isinstance(pin, str) and re.fullmatch(r"[0-9a-f]{64}", pin)
               for pin in (manifest_pin, receipt_pin)):
        raise ValueError("expected independent SHA-256 pins for deployment and desktop receipt")
    files = checked(deployment / "manifest.json", manifest_pin)
    if not files or files != manifest(deployment / "publish/wwwroot"):
        raise ValueError("deployed files do not match the frozen browser sample")
    report = checked(receipt, receipt_pin)
    response = checked(receipt.with_name("response.json"))
    fields = {"browser", "frames", "results", "diagnostics", "ok", "startupMs",
              "before", "after", "detached", "readback"}
    if not isinstance(response, dict) or response.keys() != fields:
        raise ValueError("wrong browser response")
    expected = dict(response, target="desktop", manifest=manifest_pin)
    if json.dumps(expected, sort_keys=True, allow_nan=False) != json.dumps(report, sort_keys=True, allow_nan=False):
        raise ValueError("desktop receipt does not match the response and manifest")
    validate(report, android=False)
    agent = report["browser"]
    elapsed = report.get("startupMs")
    if type(elapsed) not in (int, float) or not math.isfinite(elapsed) or elapsed < 0:
        raise ValueError("invalid startup duration")
    if (not isinstance(agent, str) or not re.search(r"\b(?:Headless)?Chrome/\d+", agent)
            or not re.search(r"\b(?:Windows NT|Macintosh|X11|CrOS)\b", agent)
            or re.search(r"Mobi|iPhone|iPad|iPod|Android", agent, re.IGNORECASE)
            or report.get("diagnostics") != [] or type(report["readback"]) is not int):
        raise ValueError("expected a clean desktop Chrome sample")
    return {"desktop": True, "browser": agent, "files": len(files), "manifest": manifest_pin,
            "receipt": receipt_pin, "frames": report["frames"], "capacity": [report["before"], report["after"]]}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--deployment", type=Path, required=True)
    parser.add_argument("--manifest-pin", required=True, help="SHA-256 saved when the sample was published")
    parser.add_argument("--receipt", type=Path, required=True)
    parser.add_argument("--receipt-pin", required=True, help="SHA-256 saved at capture")
    args = parser.parse_args()
    if args.receipt.name != "receipt.json":
        parser.error("pass the receipt.json next to the captured response.json")
    print(json.dumps(replay(**vars(args)), sort_keys=True))


if __name__ == "__main__":
    main()
