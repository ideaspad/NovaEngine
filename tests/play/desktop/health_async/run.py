"""Exercise BusinessBoot on a private .NET fixture, without signing or a window."""
import argparse
from hashlib import sha256
import json
import os
from pathlib import Path
import sys

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
HOST = ROOT / "hosts/windows/application"
sys.path.insert(0, str(ROOT / "tests/play/flow/badge"))
try:
    from run import TARGET_SDK, digest, execute, files, require, write
finally:
    del sys.path[0]

CASES = {"command": None, "live": None, "close": None, "command-move": "confirm",
         "poll-move": "poll", "close-move": "dispose", "store-failure": "confirm", "abort-startup": None}


def instrument(source):
    order = []
    for token, name in (("output.Write(receipt);", "write"), ("output.Flush(flushToDisk: true);", "flushed"),
                        ("File.Move(temp, file, overwrite: true);", "moved"),
                        ("writer.Flush(flushToDisk: true);", "cursor")):
        raw = token.encode()
        require(source.count(raw) == 1, "unexpected Record source")
        source = source.replace(raw, raw + f' Probe.Mark("{name}");'.encode())
        order.append(source.index(raw))
    require(order == sorted(order), "changed health publication order")
    return source


def sources():
    launcher = (HOST / "Launcher.cs").read_text(encoding="utf-8")
    boundaries = ["using var boot = BusinessBoot.Open(Config.Root, saveRoot);",
                  "#if !NOVA_PACK_ONLY\n            if (session == null)\n#endif\n                boot.PrepareRealtime();",
                  "using var game = boot.Create();", "game.Start(info);", "boot.FinishPreparation();",
                  "using (var window = new Surface("]
    require(all(launcher.count(token) == 1 for token in boundaries)
            and sorted(boundaries, key=launcher.index) == boundaries, "review preparation boundary")
    loop = (HOST / "FrameLoop.cs").read_text(encoding="utf-8")
    sequence = ["game.Presented(receipt.Completion);", "if (++Frames == 1)",
                "if (realtime == null) boot.Confirm(receipt.Completion);",
                "else boot.ConfirmRealtime(receipt.Completion);"]
    require(all(loop.count(token) == 1 for token in sequence) and sorted(sequence, key=loop.index) == sequence
            and "boot.CheckDiagnostic();" in loop.split("private bool Pump()", 1)[1].split("window.Pump()", 1)[0],
            "review FrameLoop integration")
    boot = (HOST / "boot/BusinessBoot.cs").read_bytes()
    return {"BusinessBoot.original": boot, "BusinessBoot.cs": instrument(boot),
            "Launcher.original": (HOST / "Launcher.cs").read_bytes(),
            "FrameLoop.original": (HOST / "FrameLoop.cs").read_bytes(),
            "BusinessFormat.cs": (HOST / "boot/BusinessFormat.cs").read_bytes(),
            **{name: (HERE / name).read_bytes() for name in ("Probe.cs", "Health.csproj", "run.py")}}


def verify(out, name):
    row = json.loads((out / (name + ".log")).read_bytes())
    root = out / "cases" / name / "business"
    if name == "abort-startup":
        require(row["mode"] == name and row["commits"] == 0 and row["discarded"] == 1
                and row["preparer"] > 0 and row["preparer"] != row["caller"] and row["blockedMs"] >= 200
                and not any(root.iterdir()) and not row["writes"] and row["surfaced"] is None,
                "startup cleanup missing or premature")
        return row
    require(row["mode"] == name and row["surfaced"] == CASES[name] and row["commits"] == 1,
            "missing or repeated confirmation")
    require(row["preparer"] == 0 if name.startswith("command") else
            row["preparer"] > 0 and row["preparer"] != row["caller"], "wrong preparation thread")
    if name == "store-failure":
        require(not row["writes"] and not any(root.iterdir()) and row["returnedMs"] is None, "late store")
        return row
    move = name.endswith("-move")
    sync = name.startswith("command")
    require(row["blockedMs"] >= 990 and (row["caller"] == row["recorder"]) == sync
            and row["polls"] == (0 if sync else 100)
            and row["writes"] == ["write", "flushed"] + ([] if move else ["moved", "cursor"]), "wrong sequence")
    expected = {"health-00.json", "health.lock"}
    if move:
        expected.add("health-00.next")
        require(row["error"] & 65535 in (5, 32) and not (root / "health-00.json").read_bytes(), "wrong fault")
    require({p.name for p in root.iterdir()} == expected
            and (root / "health.lock").read_bytes() == (b"" if move else b"\0"), "unexpected slot")
    h = json.loads((root / ("health-00.next" if move else "health-00.json")).read_bytes())
    require(h == dict(schema="nova.business.health.v1", pid=row["pid"], startUtc=h["startUtc"],
                      confirmUtc=h["confirmUtc"], application="fixture", profile="pack",
                      moduleSha256=sha256(bytes([1])).hexdigest(), manifestSha256=sha256(bytes([3])).hexdigest(),
                      baselineSha256=sha256(bytes([2])).hexdigest(), version="B", submission=17,
                      entry="Project.Game", generation=2, attempt=row["attempt"], recovery=None),
            "wrong receipt")
    return row


def build(out, net):
    src = out / "src"
    src.mkdir(parents=True)
    for name, data in sources().items():
        (src / name).write_bytes(data)
    write(out / "global.json", dict(sdk=dict(version=TARGET_SDK, rollForward="disable")))
    config = out / "NuGet.Config"
    config.write_bytes(b"<configuration><packageSources><clear/></packageSources></configuration>")
    require(execute(out, "version", net, net, "--version") == TARGET_SDK, "unexpected SDK")
    execute(out, "build", net, net, "build", src / "Health.csproj", "-c", "Release",
            "--output", out / "app", "--configfile", config, "-m:1", "--disable-build-servers",
            "-p:UseSharedCompilation=false", "-p:ImportDirectoryBuildProps=false", "-p:NuGetAudit=false",
            "-p:ImportDirectoryBuildTargets=false", "-p:ImportDirectoryPackagesProps=false")
    for name in CASES:
        execute(out, name, net, net, out / "app/Health.dll", name, out / "cases" / name)


def main():
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument("--out", type=Path, required=True)
    group = parser.add_mutually_exclusive_group(required=True)
    group.add_argument("--dotnet", type=Path)
    group.add_argument("--verify")
    args = parser.parse_args()
    out = args.out.resolve()
    report = out / "summary.json"
    if args.dotnet:
        net = args.dotnet.resolve(strict=True)
        require(os.name == "nt" and not out.exists() and not out.is_relative_to(ROOT)
                and not out.is_relative_to(net.parent), "choose new external directory on Windows")
        build(out, net)
    else:
        require(digest(report) == args.verify, "wrong summary pin")
    inputs = {}
    for name, data in sources().items():
        require((out / "src" / name).read_bytes() == data, "source mismatch " + name)
        inputs[name] = sha256(data).hexdigest()
    rows = [verify(out, name) for name in CASES]
    result = dict(cpuOnly=True, inputs=inputs, rows=rows, app=files(out / "app"), saves=files(out / "cases"),
                  logs={p.name: digest(p) for p in sorted(out.glob("*.log"))}, commands=digest(out / "commands.jsonl"))
    if args.dotnet:
        write(report, result)
    else:
        require(result == json.loads(report.read_bytes()), "changed observations")
    print(json.dumps(dict(cpuOnly=True, pin=digest(report), cases=len(rows))))


if __name__ == "__main__":
    main()
