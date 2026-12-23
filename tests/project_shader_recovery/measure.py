"""Run the Windows D3D12 project-material experiment on the GPU reserved for this run."""
import argparse
import hashlib
import json
import math
from pathlib import Path
import platform
import subprocess


def distribution(samples):
    ordered = sorted(samples)
    return {
        "count": len(ordered), "min": ordered[0], "max": ordered[-1],
        **{f"p{p}": ordered[math.ceil(p * len(ordered) / 100) - 1] for p in (50, 95, 99)},
    }


def measure(exe: Path, inputs: Path, generations: int, output: Path):
    if not 2 <= generations <= 256:
        raise ValueError("use 2–256 device generations")
    if output.is_relative_to(Path(__file__).resolve().parents[2]):
        raise ValueError("keep the report and the raw log outside the repository")
    project = json.loads(inputs.read_text(encoding="utf-8"))
    stages = project["materials"]
    slots = {s["materialId"]: s["materialSlotId"] for s in stages}
    if len(stages) != 2 or slots != {"project.c08_green": 1, "project.c08_red": 2}:
        raise ValueError("expected two project materials ordered as in export.py")
    variants = {s[k] for s in stages for k in ("vsVariantKey", "fsVariantKey")}
    if len(variants) != 4 or len({s["pipelineKey"] for s in stages}) != 2:
        raise ValueError("expected distinct project stages and distinct pipelines")
    cmd = [str(exe), project["prewarm"], project["bundle"], project["sprite"],
           project["gameId"], project["buildId"], str(generations)]
    output.parent.mkdir(parents=True, exist_ok=True)
    log = output.with_suffix(".log")
    if output.exists() or log.exists():
        raise FileExistsError("use a fresh report path")
    with log.open("xb") as f:
        result = subprocess.run(cmd, stdout=f, stderr=subprocess.STDOUT, timeout=600)
    lines = log.read_text(encoding="utf-8", errors="replace").splitlines()
    if result.returncode or not lines or lines[-1] != "PASS":
        failures = [s for s in lines if "failed" in s]
        raise RuntimeError(f"probe failed, see {log}\n" + "\n".join(failures + lines[-8:]))
    rows = [line.split() for line in lines if line.startswith("generation ")]
    frames = [line.split() for line in lines if line.startswith("frame ")]
    if [int(r[1]) for r in rows] != list(range(1, generations + 2)) or len(frames) != (generations + 1) * 2 + 1:
        raise ValueError("incomplete probe output")
    measured = rows[:-1]
    pso_us = [float(r[k]) for r in measured for k in (3, 4)]
    if any(us <= 0 or not math.isfinite(us) for us in pso_us) or int(rows[-1][6]) != 2:
        raise ValueError("invalid clock sample or failed control")
    report = {
        "scope": "Instrumented external game export, two scripted atlas sprites, D3D12 hardware, no UI",
        "deviceLoss": "Runtime2DApp.OnDeviceLost and D3D12Device recreation, no forced physical reset",
        "platform": platform.platform(),
        "adapter": next(s for s in lines if s.startswith("adapter ")),
        "driver": next(s.split(" ", 1)[1] for s in lines if s.startswith("driver ")),
        "command": cmd,
        "sha256": {str(p): hashlib.sha256(Path(p).read_bytes()).hexdigest()
                   for p in [exe, inputs, *cmd[1:4]]},
        "variantKeys": sorted(variants),
        "pipelineKeys": sorted(s["pipelineKey"] for s in stages),
        "timerMeanNs": float(next(s.split()[1] for s in lines if s.startswith("timer_ns "))),
        "deviceGenerations": generations,
        "projectPsoMisses": len(pso_us),
        "projectPsoHits": sum(int(r[5]) for r in measured),
        "identicalLookupHitsInSeparateControl": int(rows[-1][6]),
        "newProjectPsosDuringFrames": 0,
        "checkedReadbacksIncludingControl": len(frames),
        "projectCreateRenderPipelineCpuUs": distribution(pso_us),
        "firstGenerationProjectCreateCpuUs": pso_us[:2],
        "recoveryProjectCreateCpuUs": distribution(pso_us[2:]),
        "initialInitializeAndMountCpuUs": float(rows[0][2]),
        "rebindCpuUs": distribution([float(r[2]) for r in measured[1:]]),
        "firstAdvanceFrameCpuUs": float(frames[0][3]),
        "recoveryFirstAdvanceFrameCpuUs": distribution(
            [float(r[3]) for r in frames if 1 < int(r[1]) <= generations and r[2] == "0"]),
        "swappedAdvanceFrameCpuUs": distribution(
            [float(r[3]) for r in frames if int(r[1]) <= generations and r[2] == "1"]),
        "notes": [
            "Nearest-rank percentiles. QPC overhead included. No GPU timing, disk cache flush or driver cache reset.",
            "PSO creation measures the CPU around IDevice.CreateRenderPipeline on precompiled Slang stages.",
            "Rebind excludes device.Open. AdvanceFrame excludes subsequent WaitIdle and readback.",
            "Separate control replays the exact project descriptors and rejects a truncated replacement.",
        ],
    }
    output.write_text(json.dumps(report, indent=2), encoding="utf-8")
    print(json.dumps(report, indent=2))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("executable", type=Path)
    parser.add_argument("inputs", type=Path)
    parser.add_argument("report", type=Path)
    parser.add_argument("--generations", type=int, default=51)
    args = parser.parse_args()
    measure(args.executable.resolve(), args.inputs.resolve(), args.generations, args.report.resolve())
