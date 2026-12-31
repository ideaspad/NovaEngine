"""RFOBS-03. Exercise four private Windows development sessions, one at a time.

Reserve Windows-CoreCLR, Windows-D3D12, device:gpu-10de-24c9 and device:gpu-01 before running.
python -B tests/refactor/session/recovery/drive.py --build <build> --build-pin <report sha256>
    --dotnet <dotnet.exe> --out <fresh external directory>
"""
import argparse
import asyncio
from hashlib import sha256
import json
import os
from pathlib import Path
import re
import subprocess
import sys

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
CHECK = HERE.parent / "test_observe_request.py"
CLIENT = ROOT / "tools/qa_cli/observe_request.py"
CASES = ("readonly", "disabled", "denied", "granted")
sys.path.insert(0, str(HERE.parent))
from windows.drive import digest, inventory, require


def pinned(path, pin):
    raw = path.read_bytes()
    require(sha256(raw).hexdigest() == pin, f"changed input: {path}")
    return json.loads(raw)


def verify_build(build, pin):
    report = pinned(build / "report.json", pin)
    require(report["task"] == "RFOBS-03-BUILD" and report["variant"] == "reward", "wrong observer build")
    sources = [HERE / name for name in ("native_main.cpp", "capture.cpp", "RewardGame.cs", "RewardHost.cs",
                                         "Recovery.csproj")]
    sources.extend(ROOT / "engine/bridges/dev_session" / name for name in ("CommandHistory.cs", "LocalSession.cs"))
    sources.append(HERE.parents[1] / "fixtures/RewardCards.cs")
    for source in sources:
        require(digest(source) == report["tools"][source.relative_to(ROOT).as_posix()], f"changed {source}")
    game = pinned(build / "package/receipt.json", report["receipt"])
    require(game["target"] == "windows" and game["backend"] == "d3d12" and game["language"] == "managed"
            and game["profile"] == "development" and game["buildId"] == report["buildId"]
            and game["entry"] == "NovaGame.exe" and game["content"] == report["content"], "wrong game")
    require("Recovery.dll" in report["host"] and inventory(build / "host") == report["host"], "changed host")
    require(inventory(build / "package/app") == game["files"] == report["files"], "changed game files")
    return game


def handshake(raw, game):
    data = json.loads(raw)
    content = game["content"]["p"]
    require(data["protocol"] == 2 and re.fullmatch("[a-f0-9]{32}", data["session"])
            and data["buildId"] == content["buildId"] and data["contentRevision"] == content["contentRevision"]
            and all(type(data[k]) is int and data[k] > 0 for k in ("runtimeId", "generation", "mountGeneration")),
            "wrong session or content")
    return data


def verify_frames(folder, endpoint, game):
    frames = []
    names = set()
    for line in (folder / "stdout.log").read_bytes().splitlines():
        if not line.startswith(b"RF_FRAME "):
            continue
        frame = json.loads(line.split(b" ", 1)[1])
        require((frame["vendor"], frame["adapter"]) == (0x10de, 0x24c9)
                and frame["applicationBuild"] == game["buildId"] and frame["languageBuild"] == game["languageBuildId"]
                and frame["session"] == endpoint["session"] and frame["id"] == endpoint["runtimeId"]
                and frame["runtimeGeneration"] == endpoint["generation"]
                and frame["build"] == endpoint["buildId"] and frame["revision"] == endpoint["contentRevision"]
                and frame["mount"] == endpoint["mountGeneration"], "unrelated frame")
        require((frame["width"], frame["height"]) == (960, 540) and frame["requiredBytes"] == 960 * 540 * 4,
                "unexpected readback size")
        name = frame["file"]
        if frame["readback"] == "available":
            require(name == f"{frame['frame']}.rgba" and name not in names and frame["reason"] is None and
                    (folder / name).stat().st_size == frame["requestedBytes"] == frame["requiredBytes"],
                    "invalid readback")
            names.add(name)
        else:
            require(frame["readback"] == "failed" and name is None and frame["reason"] == "capacity"
                    and frame["requestedBytes"] == frame["requiredBytes"] - 1, "wrong capture failure")
        frames.append(frame)
    require(frames and names == {p.name for p in folder.glob("*.rgba")}, "missing or unaccounted images")
    return dict(images=len(names), submitted=len(frames), redraws=sum(f["redrawn"] for f in frames))


async def wait_exit(process, seconds):
    try:
        return await asyncio.wait_for(process.wait(), seconds)
    except asyncio.TimeoutError:
        if process.returncode is None:
            process.kill()
        await process.wait()
        raise


async def client_run(args, settings, log):
    with log.open("xb") as output:
        proc = await asyncio.create_subprocess_exec(sys.executable, "-B", *args, **settings, stdin=subprocess.DEVNULL,
                                                    stdout=output, stderr=subprocess.STDOUT)
        return await wait_exit(proc, 150)


async def exercise(case, folder, dotnet, build, game):
    folder.mkdir()
    raw = folder / "raw"
    tmp = folder / "tmp"
    tmp.mkdir()
    env = dict(os.environ, TEMP=str(tmp), TMP=str(tmp), DOTNET_CLI_HOME=str(tmp), DOTNET_ROOT=str(dotnet.parent),
               DOTNET_NOLOGO="1", DOTNET_CLI_TELEMETRY_OPTOUT="1", PYTHONDONTWRITEBYTECODE="1")
    endpoint = folder / "endpoint.json"
    command = [dotnet, build / "host/Recovery.dll", "--dev-session", "--game", build / "package/app/NovaGame.exe",
               "--out", raw]
    if case != "readonly":
        command.append("--allow-control")
    if case == "disabled":
        command.append("--disabled")
    settings = dict(cwd=folder, env=env, creationflags=subprocess.CREATE_NO_WINDOW)
    with (folder / "host.err").open("xb") as log:
        host = await asyncio.create_subprocess_exec(*command, **settings, stdin=asyncio.subprocess.PIPE,
                                                    stdout=asyncio.subprocess.PIPE, stderr=log)
        try:
            greeting = await asyncio.wait_for(host.stdout.readline(), 75)
            endpoint.write_bytes(greeting)
            identity = handshake(greeting, game)
            args = [CHECK, "--case", case, "--endpoint", endpoint, "--raw", raw, "--out", folder / "proof"]
            result = await client_run(args, settings, folder / "client.log")
            if not result:
                # A separate CLI process may discover this same game without requesting control.
                args = [CLIENT, "--endpoint", endpoint, "--out", folder / "discovery"]
                result = await client_run(args, settings, folder / "discovery.log")
        finally:
            # The host owns the game until EOF. A dropped test connection must not restart it.
            host.stdin.close()
            closed = await wait_exit(host, 90)
        require(result == closed == 0, f"{case}: client {result}, host {closed}, see {folder}")
        require(not (await host.stdout.read()), "unexpected control output")
    require((folder / "proof/summary.json").is_file(), "missing independent verification")
    discovery = json.loads((folder / "discovery/summary.json").read_bytes())
    require(discovery["result"] == "observed" and discovery["identity"]["session"] == identity["session"]
            and discovery["capabilities"]["control"] == (case != "readonly") and not discovery["responses"],
            "unexpected discovery result")
    counts = verify_frames(raw, identity, game)
    require(counts["redraws"] == int(case == "granted"), "unexpected retry count")
    return dict(session=identity["session"], hostPid=host.pid, **counts, files=inventory(folder))


async def run(args):
    require(os.name == "nt", "requires the reserved Windows host")
    dotnet = args.dotnet.resolve(strict=True)
    build = args.build.resolve(strict=True)
    out = args.out.resolve()
    require(not any(out.is_relative_to(p) for p in (ROOT, build, dotnet.parent)), "use a fresh external output")
    game = verify_build(build, args.build_pin)
    files = [Path(__file__).resolve(), HERE.parent / "windows/drive.py", CHECK, CLIENT, CLIENT.with_name("nova_observe.py"),
             HERE.parents[1] / "fixtures/rewards.json"]
    tools = {p.relative_to(ROOT).as_posix(): digest(p) for p in files}
    out.mkdir(parents=True)
    cases = {}
    for case in CASES:
        cases[case] = await exercise(case, out / case, dotnet, build, game)
        print(case, cases[case]["session"], cases[case]["submitted"], flush=True)
    require(len({row["session"] for row in cases.values()}) == len(cases), "reused session")
    require(verify_build(build, args.build_pin) == game and
            all(digest(ROOT / name) == pin for name, pin in tools.items()), "changed build or test inputs")
    data = dict(task="RFOBS-03-WIN", build=args.build_pin, dotnet=digest(dotnet), tools=tools, cases=cases)
    manifest = out / "manifest.json"
    manifest.write_text(json.dumps(data, sort_keys=True, indent=2) + "\n", encoding="utf-8")
    print(json.dumps(dict(out=str(out), pin=digest(manifest))))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--dotnet", required=True, type=Path)
    parser.add_argument("--build", required=True, type=Path)
    parser.add_argument("--build-pin", required=True)
    parser.add_argument("--out", required=True, type=Path)
    asyncio.run(run(parser.parse_args()))
