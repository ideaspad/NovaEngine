"""Opt-in Android SurfaceFlinger measurements for the same external game on two backends.

One explicitly selected phone per run. No overwrite, global rotation change,
screen wake, trace reset, or device-side temporary files. See game_smoke.py for
APK checks and cleanup. Run the two backends in alternating order.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import math
from pathlib import Path
import re
import shlex
import statistics
import subprocess
import sys
import time

if __package__:
    from . import game_smoke
else:
    import game_smoke

require = game_smoke.require


MODES = {"probe": (5, 10), "timing": (30, 120), "soak": (30, 1830)}


def identity(apk: Path, manifest: Path) -> dict:
    audit = json.loads((apk.parent / "audit.json").read_bytes())
    raw = manifest.read_bytes()
    require(hashlib.sha256(raw).hexdigest() == audit["manifestSha256"], "manifest differs from package audit")
    meta = json.loads(raw)
    require(meta["buildId"] == audit["buildId"] and meta["target"] == "android", "wrong manifest")
    require(meta["capabilityTable"]["gpuBackend"] == audit["backend"], "backend mismatch")
    require(re.fullmatch("[0-9a-f]{64}", meta["logicContentDigest"]), "missing game digest")
    return {"backend": audit["backend"], "build": audit["buildId"], "game": meta["logicContentDigest"],
            "manifest": audit["manifestSha256"], "apk": audit["archives"][apk.name],
            "native": audit["nativePackageSha256"], "shell": audit["shellSha256"]}


def memory_sample(raw: str) -> dict:
    def integer(label):
        m = re.search(r"^\s*" + label + r"\s*:\s*(-?\d+)", raw, re.M)
        return int(m[1]) if m else None

    pss = integer("TOTAL PSS")
    if pss is None:
        total = re.search(r"^\s*TOTAL\s+(\d+)", raw, re.M)
        pss = int(total[1]) if total else None
    temp = integer("temperature")
    return {"pssKiB": pss, "javaKiB": integer("Java Heap"), "nativeKiB": integer("Native Heap"),
            "graphicsKiB": integer("Graphics"), "batteryC": temp / 10 if temp is not None else None,
            "thermalStatus": integer("Thermal Status")}


def read_sampling(raw: str, seconds: int) -> dict:
    # SurfaceFlinger reports rolling history. Only use adjacent actual
    # present timestamps from ONE dump. Never create a synthetic interval
    # between two nonoverlapping windows or count a duplicate frame twice.
    require(raw.strip().endswith("NOVA_END"), "incomplete sample stream")
    windows = re.split(r"(?m)^NOVA_WINDOW (\d+)\s*$", raw)
    require(len(windows) >= 5, "no continuous window")
    memory, refresh, intervals = [], set(), {}
    baseline = None
    previous_last = 0
    gaps = 0
    for i in range(1, len(windows), 2):
        elapsed = int(windows[i])
        timing, _, telemetry = windows[i + 1].partition("NOVA_MEMORY")
        if telemetry:
            memory.append({"second": elapsed, **memory_sample(telemetry)})
        lines = timing.strip().splitlines()
        require(lines and lines[0].isdigit() and int(lines[0]) > 0, "SurfaceFlinger timestamps unavailable")
        refresh.add(int(lines[0]))
        pts = []
        for line in lines[1:]:
            row = line.split()
            if len(row) == 3 and all(v.isdigit() for v in row):
                presented = int(row[1])
                if 0 < presented < (1 << 63) - 1:
                    pts.append(presented)
        require(len(pts) >= 2 and all(b >= a for a, b in zip(pts, pts[1:])), "invalid present timestamp order")
        require(pts[-1] > previous_last, "presentation stopped")
        if baseline is None:
            baseline = pts[-1]
        elif pts[0] > previous_last:
            gaps += 1
        previous_last = pts[-1]
        for a, b in zip(pts, pts[1:]):
            if a >= baseline and b > a:
                intervals[b] = b - a
    require(len(refresh) == 1, "refresh rate changed")
    require(baseline is not None and previous_last - baseline >= seconds * 1_000_000_000,
            "insufficient active presentation time")
    require(len(memory) >= 2, "missing start or end memory samples")
    duration = (previous_last - baseline) / 1e9
    period = refresh.pop()
    ns = sorted(intervals.values())
    require(ns, "no observed frames")
    percentiles = {f"p{n}Ms": ns[math.ceil(n * len(ns) / 100) - 1] / 1e6 for n in (50, 95, 99, 100)}
    summaries = {}
    for key in ("pssKiB", "javaKiB", "nativeKiB", "graphicsKiB", "batteryC", "thermalStatus"):
        values = [row[key] for row in memory]
        if None in values:
            summaries[key] = None
            continue
        trend = statistics.linear_regression([row["second"] for row in memory], values)
        summaries[key] = {"first": values[0], "last": values[-1], "delta": values[-1] - values[0],
                          "min": min(values), "max": max(values), "slopePerMinute": trend.slope * 60}
    return {"activeSpanS": duration, "actualPresentIntervals": len(ns), "refreshPeriodNs": period,
            "sampledSpanFraction": sum(ns) / (previous_last - baseline), "windowGaps": gaps,
            "over1_5Refresh": sum(2 * dt > 3 * period for dt in ns), **percentiles,
            "telemetry": summaries, "samples": memory, "cpuSubmitMs": None, "gpuMs": None}


def script(layer: str, pid: str, app: str, warmup: int, seconds: int) -> str:
    require(pid.isdecimal() and app in layer and "\n" not in layer, "invalid SurfaceView identity")
    # Measure against device uptime and keep adb out of the per-window loop.
    # One second between dumps fits the 127-entry SF history on the 60 Hz test phone.
    return f"""
set -e
sleep {warmup}
read t unused </proc/uptime
start=${{t%.*}}
next=0
while true; do
  read t unused </proc/uptime
  now=$((${{t%.*}}-start))
  echo NOVA_WINDOW $now
  dumpsys SurfaceFlinger --latency {shlex.quote(layer)}
  if [ "$now" -ge "$next" ] || [ "$now" -ge {seconds + 2} ]; then
    echo NOVA_MEMORY
    [ "$(pidof {shlex.quote(app)})" = "{pid}" ] || exit 41
    dumpsys window | grep mCurrentFocus= | grep -F {shlex.quote(app)} >/dev/null || exit 42
    dumpsys meminfo {pid}
    dumpsys battery | grep temperature:
    status=$(dumpsys thermalservice | grep 'Thermal Status:' | head -1)
    echo "$status"
    case "$status" in *'Thermal Status: '[3-6]*) exit 43;; esac
    next=$((now+30))
  fi
  [ "$now" -lt {seconds + 2} ] || break
  sleep 1
done
echo NOVA_END
"""


def measure(args, adb, report, out):
    meta = identity(args.apk, args.manifest)
    app = report["applicationId"]
    surfaces = [s for s in adb("shell", "dumpsys", "SurfaceFlinger", "--list").splitlines()
                if s.startswith("SurfaceView") and app in s]
    require(len(surfaces) == 1, "ambiguous game SurfaceView")
    warmup, seconds = MODES[args.mode]
    pid = adb("shell", "pidof", app)
    cmd = script(surfaces[0], pid, app, warmup, seconds)
    evidence = {**meta, "mode": args.mode, "serial": args.serial, "warmupS": warmup, "requestedS": seconds,
                "surface": surfaces[0], "pid": pid, "input": args.tap, "collectedAt": time.time(),
                "model": adb("shell", "getprop", "ro.product.model"),
                "fingerprint": adb("shell", "getprop", "ro.build.fingerprint")}
    (out / "identity.json").write_text(json.dumps(evidence, indent=2), encoding="utf8")
    raw = out / "measurement.txt"
    with raw.open("wb") as stream:
        subprocess.run([str(args.adb), "-s", args.serial, "shell", cmd], stdout=stream,
                       stderr=subprocess.STDOUT, check=True, timeout=warmup + seconds + 120)
    evidence.update(read_sampling(raw.read_text(encoding="utf8", errors="replace"), seconds))
    (out / "measurement.json").write_text(json.dumps(evidence, indent=2, allow_nan=False), encoding="utf8")


def _presentation_workload(base: Path, backend: str, bootstrap: dict, content: dict) -> None:
    """Replace verified target labels on private comparison copies only."""
    def digest(fields, *, index=False):
        raw = json.dumps(fields, sort_keys=True, separators=(",", ":"), allow_nan=False,
                         ensure_ascii=not index).encode()
        if index:
            raw += b"\n"
        return hashlib.sha256(raw).hexdigest()

    profile = "android_" + backend.lower()
    if "presentationProfile" in bootstrap:
        summary = dict(bootstrap["presentationProfile"])
        declared = summary.pop("summarySha256")
        require(summary["target"] == "android" and summary["gpuBackend"] == backend
                and digest(summary) == declared, "presentation profile mismatch")
        summary["gpuBackend"] = "verified-android-backend"
        bootstrap["presentationProfile"] = dict(summary, summarySha256=digest(summary))
    if "presentationCatalog" not in bootstrap:
        return
    desc = dict(bootstrap["presentationCatalog"])
    name = desc["manifestPath"]
    require(name == "content/presentation/presentation_manifest.json" and name in content
            and content[name] == desc["manifestSha256"], "unverified presentation index")
    index = json.loads((base / name).read_bytes())
    require(desc["profile"] == index["profile"] == profile and digest(index, index=True) == content[name],
            "presentation index mismatch")
    require(all(desc[k] == index[k] for k in ("roots", "buildId", "qualityTier", "minReaderVersion"))
            and desc["protocolVersion"] == index["catalogProtocolVersion"], "presentation metadata mismatch")
    for role in ("catalog", "payload"):
        path = desc[role + "Path"]
        require(path == "content/presentation/" + index[role]["path"]
                and desc[role + "Sha256"] == index[role]["sha256"] == content.get(path)
                and desc[role + "Bytes"] == index[role]["bytes"], "presentation " + role + " mismatch")
    index["profile"] = desc["profile"] = "verified-android-profile"
    content[name] = desc["manifestSha256"] = digest(index, index=True)
    bootstrap["presentationCatalog"] = desc


def verified_workload(record: dict, manifest: Path) -> str:
    """Compare game inputs across exports without treating backend-specific .pak headers as gameplay.

    Keep the actual logicContentDigest in each report. Only normalize the build ID,
    backend prewarm reference, cooked profile, per-asset cook keys and verified
    presentation backend labels after checking the measured export. Retain
    every cooked payload hash, size and dependency.
    """
    raw = manifest.read_bytes()
    require(hashlib.sha256(raw).hexdigest() == record["manifest"], "unmeasured manifest")
    meta = json.loads(raw)
    backend = record["backend"]
    require(meta["buildId"] == record["build"] and meta["logicContentDigest"] == record["game"] and
            meta["capabilityTable"]["gpuBackend"] == backend, "measurement does not match export")
    profile = "android_" + backend.lower()
    base = manifest.resolve().parent
    workload = {key: meta[key] for key in ("gameId", "target", "profile", "runtimeMode", "scriptBackend",
                                          "apiSchemaSha256", "schemaHash", "staticProgramManifest")}
    cooked = meta["cookedBundle"]
    packages = {item["root"]: item for item in meta["subpackages"].values()}
    content = {}
    for entry in meta["artifacts"]:
        if entry["role"] != "logic_content":
            continue
        name = entry["path"]
        path = (base / name).resolve()
        require(path.is_relative_to(base) and name not in content, "invalid or duplicate content path")
        data = path.read_bytes()
        digest = hashlib.sha256(data).hexdigest()
        require(len(data) == entry["sizeBytes"] and digest == entry["sha256"], "export drift: " + name)
        if name in packages:
            bundle = json.loads(data)
            require(packages[name]["sha256"] == digest and bundle.pop("buildId") == record["build"],
                    "wrong subpackage: " + name)
            if name == meta["subpackages"]["bootstrap"]["root"]:
                prewarm = bundle["prewarmManifest"]
                require(prewarm == meta["prewarmManifest"] and prewarm["backendType"] == backend,
                        "prewarm mismatch")
                for key in ("backendType", "path", "sha256"):
                    del prewarm[key]
                desc = bundle["cookedBundle"]
                metadata = {k: v for k, v in cooked.items() if k not in ("assets", "cacheHitCount", "rebuiltCount")}
                require(desc == metadata and desc.pop("profile") == profile, "cooked bundle mismatch")
                del desc["manifestSha256"]
            content[name] = bundle
        elif name == cooked["manifestPath"]:
            index = json.loads(data)
            require(digest == cooked["manifestSha256"] and index.pop("profile") == profile, "cook profile mismatch")
            for asset in index["assets"]:
                require(re.fullmatch("[0-9a-f]{64}", asset.pop("key")), "missing cook key")
            content[name] = index
        else:
            content[name] = digest
    require(set(packages) <= content.keys() and cooked["manifestPath"] in content, "missing workload files")
    bootstrap = content[meta["subpackages"]["bootstrap"]["root"]]
    if any(k in obj for obj in (meta, bootstrap) for k in ("presentationProfile", "presentationCatalog")):
        # The APK audit pins this manifest. Separately check the signed export, bootstrap
        # parity, profile digest, catalog and dependencies before normalizing any labels.
        sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools/project_builder"))
        try:
            from nova_builder.manifest import validate_manifest
        finally:
            sys.path.pop(0)
        result = validate_manifest(manifest, strict_licenses=True)
        require(result["ok"] and result["signatureVerified"] and manifest.read_bytes() == raw,
                "unverified presentation export: " + str(result["errors"]))
        _presentation_workload(base, backend, bootstrap, content)
    workload["content"] = content
    workload["assets"] = cooked["assets"]
    return hashlib.sha256(json.dumps(workload, sort_keys=True, separators=(",", ":")).encode()).hexdigest()


def compare(left: dict, right: dict, *, manifests: tuple[Path, Path] | None = None) -> dict:
    require(left["backend"] == "GLES3" and right["backend"] == "Vulkan", "one run per backend required")
    if manifests is None:
        require(left["game"] == right["game"], "comparison needs verified workload manifests")
    else:
        require(verified_workload(left, manifests[0]) == verified_workload(right, manifests[1]),
                "different game workloads")
    for key in ("serial", "model", "fingerprint", "input", "mode", "refreshPeriodNs",
                "requestedS", "warmupS"):
        require(left[key] == right[key], "comparison mismatch: " + key)
    for record in (left, right):
        require(record["mode"] != "probe", "probe is not a timing run")
        require(record["windowGaps"] == 0 and record["sampledSpanFraction"] >= 0.999,
                "surface history did not cover the entire interval")
        require(all(item is not None for item in record["telemetry"].values()), "missing memory or thermal samples")
    return {key: right[key] - left[key] for key in ("p50Ms", "p95Ms", "p99Ms", "p100Ms")}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--serial", required=True)
    for name in ("apk", "manifest", "adb", "output"):
        parser.add_argument("--" + name, type=Path, required=True)
    parser.add_argument("--tap", nargs=2, type=int, action="append", required=True)
    parser.add_argument("--mode", choices=MODES, required=True)
    parser.add_argument("--resume", action="store_true")
    parser.set_defaults(rotate=False, require_vfx=False, capture=True, expect_old_vulkan_loader=False,
                        idle_launcher=True)
    args = parser.parse_args()
    identity(args.apk, args.manifest)
    game_smoke.run(args, measure=lambda adb, report, out: measure(args, adb, report, out))
    (args.output / "completed.txt").write_text("activity, log and cleanup verified\n", encoding="utf8")


if __name__ == "__main__":
    main()
