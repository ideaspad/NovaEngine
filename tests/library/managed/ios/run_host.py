"""LBPORT-03 Windows x64 preflight. Build real V04 and run the shared lifecycle on desktop CoreCLR."""
from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess

import check_probe


HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
SCENARIOS = ("normal", "exhausted", "incomplete")


def verify_transcript(scenario: str, output: str) -> dict:
    lines = output.splitlines()
    if not lines or not all(line.startswith("HOST ") for line in lines):
        raise ValueError("expected a desktop-only transcript")
    messages = [line.removeprefix("HOST ") for line in lines]
    if not re.fullmatch(r"create \.NET \d+\.\d+\.\d+\S* X64 ptrBits=64", messages[0]):
        raise ValueError("unexpected desktop runtime or architecture")
    if messages[-1] != "capacity restored=64":
        raise ValueError("registry capacity not restored after termination")
    events = messages[1:-1]
    if scenario == "incomplete":
        if len(events) != 4 or events[-1] != "FAIL incomplete lifetime":
            raise ValueError("termination without resume must fail")
        transport = check_probe.parse_v04_line(events[0])
        token = events[1].removeprefix("ready V04 token=")
        if events[1] != f"ready V04 token={token}" or events[2] != f"paused token={token}":
            raise ValueError("unpaired pause before termination")
        ready = check_probe._parse_token(token, "ready")
        if list(ready) in (transport["oldToken"], transport["newToken"]):
            raise ValueError("ready instance reused a retired V04 token")
        return {"transport": transport, "rejected": events[-1]}
    if scenario == "exhausted":
        expected = "FAIL InvalidOperationException: shared transport failed (2):"
        if len(events) != 8 or events[3].rstrip() != expected:
            raise ValueError("expected one capacity failure before the successful retry")
        del events[3]
    elif scenario != "normal":
        raise ValueError(f"unknown scenario {scenario}")
    return check_probe.parse_lifecycle(events)


def run(work: Path) -> dict:
    work = work.resolve()
    if os.name != "nt" or work.is_relative_to(ROOT):
        raise ValueError("use a new directory outside the checkout on Windows x64")
    work.mkdir(parents=True, exist_ok=False)
    env = dict(os.environ, TMP=str(work), TEMP=str(work), VSLANG="1033",
               DOTNET_CLI_HOME=str(work / "home"), NUGET_PACKAGES=str(work / "packages"),
               DOTNET_CLI_TELEMETRY_OPTOUT="1", DOTNET_CLI_WORKLOAD_UPDATE_NOTIFY_DISABLE="true")

    def execute(label, *args):
        command = list(map(str, args))
        proc = subprocess.run(command, cwd=work, env=env, timeout=180,
                              stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        log = work / f"{label}.log"
        log.write_bytes(proc.stdout)
        with (work / "commands.jsonl").open("a", encoding="utf-8") as stream:
            print(json.dumps({"argv": command, "exit": proc.returncode, "log": log.name}), file=stream)
        if proc.returncode:
            raise RuntimeError(f"{label} exited {proc.returncode}, see {log}")
        return proc.stdout.decode("utf-8", errors="replace")

    contract = ROOT / "tests/library/embed/contract"
    shared = ROOT / "probes/library_managed/shared"
    runtime = ROOT / "engine/library"
    native = work / "nova_transport.dll"
    execute("native", "cl.exe", "/nologo", "/LD", "/O2", "/MD", "/W4", "/WX", "/permissive-",
            "/GR-", "/EHs-c-", "/D_HAS_EXCEPTIONS=0", "/std:c++20", "/utf-8",
            f"/I{runtime / 'public'}", f"/I{contract}", shared / "nova_transport.cpp",
            runtime / "src/runtime.cpp", contract / "v04.cpp", "/link", "/MAP", f"/OUT:{native}")
    execute("managed", "dotnet", "build", HERE / "host/HostProbe.csproj", "-c", "Release",
            "--artifacts-path", work / "managed", "--disable-build-servers", f"-p:RestoreSources={work}")
    assembly = work / "managed/bin/HostProbe/release/HostProbe.dll"
    results = {}
    for scenario in SCENARIOS:
        output = execute(scenario, "dotnet", assembly, native, scenario)
        results[scenario] = verify_transcript(scenario, output)
        try:
            check_probe.read_device_log(work / f"{scenario}.log", "org.novaengine.lbport03")
        except check_probe.IosProbeCheckError:
            pass
        else:
            raise RuntimeError("desktop transcript was accepted as device evidence")
    files = [assembly, native, *(work / f"{s}.log" for s in SCENARIOS)]
    report = {
        "task": "LBPORT-03", "status": "PASSED_HOST_ONLY", "deviceExecution": "not_run",
        "macHandoffRequired": True, "platform": "windows-x64",
        "runtime": (work / "normal.log").read_text("utf-8").splitlines()[0],
        "sha256": {p.name: hashlib.sha256(p.read_bytes()).hexdigest() for p in files},
        "scenarios": results,
    }
    (work / "report.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    return report


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--run", required=True, type=Path, help="New external build and evidence directory")
    args = parser.parse_args()
    print(json.dumps(run(args.run), indent=2))
