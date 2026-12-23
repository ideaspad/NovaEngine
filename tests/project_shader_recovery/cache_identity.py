"""Validate D3D12 package header compatibility on the adapter that actually opens the device."""
import argparse
import json
from pathlib import Path
import re

from measure import measure


def identities(log: Path, compatible: bool) -> tuple[int, int, str]:
    lines = log.read_text(encoding="utf-8", errors="replace").splitlines()
    records = [line.split() for line in lines if line.startswith("cache_identity ")]
    if len(records) != 3 or [r[1] for r in records] != ["1", "2", "3"]:
        raise ValueError(f"expected initialization, rebind and control in {log}")
    ids = set()
    for row in records:
        _, _, vendor, device, driver, hit, reset = row
        if not int(vendor) or not int(device) or not re.fullmatch(r"\d+\.\d+\.\d+\.\d+", driver):
            raise ValueError(f"unavailable identity in {log}")
        if hit != str(int(compatible)) or (compatible and reset != "0"):
            raise ValueError(f"inconsistent disk header verdict in {log}: {row}")
        ids.add((int(vendor), int(device), driver))
    if len(ids) != 1:
        raise ValueError(f"device changed in {log}")
    return ids.pop()


def verify(exe: Path, inputs: Path, output: Path):
    if output.is_relative_to(Path(__file__).resolve().parents[2]):
        raise ValueError("use a fresh output directory outside the repository")
    output.mkdir(parents=True, exist_ok=False)
    project = json.loads(inputs.read_text(encoding="utf-8"))
    raw = Path(project["prewarm"]).read_bytes()
    manifest = json.loads(raw)
    header = manifest["diskCacheHeader"]
    if header["backendType"] != "D3D12" or any(header[k] is not None for k in ("gpuVendorId", "deviceId", "driverVersion")):
        raise ValueError("expected the unbound D3D12 export from export.py")
    measure(exe, inputs, 2, output / "unbound.json")
    actual = identities(output / "unbound.log", False)
    vendor, device, driver = actual
    cases = {
        "same_adapter": {},
        "stale_driver": {"driverVersion": driver + "-old"},
        "other_device": {"deviceId": 2 if device == 1 else 1},
        "other_vendor": {"gpuVendorId": 2 if vendor == 1 else 1},
    }
    for name, changes in cases.items():
        path = output / f"{name}.manifest.json"
        doc = json.loads(raw)
        doc["diskCacheHeader"].update(gpuVendorId=vendor, deviceId=device, driverVersion=driver)
        doc["diskCacheHeader"].update(changes)
        path.write_bytes(json.dumps(doc, sort_keys=True, separators=(",", ":"), ensure_ascii=False).encode("utf-8"))
        spec = output / f"{name}.inputs.json"
        spec.write_text(json.dumps(dict(project, prewarm=str(path)), indent=2), encoding="utf-8")
        measure(exe, spec, 2, output / f"{name}.json")
        if identities(output / f"{name}.log", name == "same_adapter") != actual:
            raise ValueError(f"device changed between captures for {name}")
    print("PASS D3D12 disk header compatibility and stale rejection", actual)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("exe", type=Path)
    parser.add_argument("inputs", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    verify(args.exe.resolve(), args.inputs.resolve(), args.output.resolve())
