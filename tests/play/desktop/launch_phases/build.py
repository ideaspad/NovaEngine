"""Instrument only disposable Starfall copies, using an independent v2 diagnostic identity."""
import argparse
import importlib.util
import json
from pathlib import Path

HERE = Path(__file__).resolve().parent
SOURCE = "Application/Game/StarfallGame.cs"
SCHEMA = "nova.starfall.launch-phases.build.v1"


def instrument(raw):
    edits = [
        ("prepared = ReadHangar();", "LaunchClock.Open();\n            prepared = ReadHangar();"),
        ("        BeginFrame();", "        LaunchClock.Begin();\n        BeginFrame();"),
        ("launching = hangar != null;", "launching = hangar != null;\n        if (launching) LaunchClock.Navigate();"),
        ("change = world.Scenes.RequestLoadScene(", "LaunchClock.Stamp(2);\n            change = world.Scenes.RequestLoadScene("),
        ("token.ThrowIfCancellationRequested();", "LaunchClock.Stamp(3);\n        token.ThrowIfCancellationRequested();"),
        ("world.Advance(0);", "world.Advance(0);\n        LaunchClock.Stamp(4);"),
        ("finally { world.EndFrame(); }",
         "finally { LaunchClock.Stamp(5); world.EndFrame(); LaunchClock.Stamp(11); }"),
        ('builder => builder.Create("Flight").AddComponent<Mission>(), () =>',
         'builder => { LaunchClock.Stamp(6); builder.Create("Flight").AddComponent<Mission>(); }, () =>'),
        ("// The player launches", "LaunchClock.Stamp(7);\n                // The player launches"),
        ('private PreparedScene ReadHangar() =>', """private PreparedScene ReadHangar()
    {
        LaunchClock.Stamp(8);
        var candidate ="""),
        ('info.BuildId);', """info.BuildId);
        LaunchClock.Stamp(9);
        return candidate;
    }"""),
        ('throw new InvalidDataException("Hangar changed since it was displayed.");',
         'throw new InvalidDataException("Hangar changed since it was displayed.");\n                LaunchClock.Stamp(10);'),
        ("Handoff();", "Handoff();\n        LaunchClock.Stamp(12);"),
        ("else if (mission != null) mission.Draw(ref frame);",
         "else if (mission != null) { LaunchClock.Stamp(13); mission.Draw(ref frame); LaunchClock.Stamp(14); }"),
        ("DrawNavigation(ref frame);", "DrawNavigation(ref frame);\n        LaunchClock.Stamp(15);"),
        ("awaitingPresentation = true;", "awaitingPresentation = true;\n        LaunchClock.Stamp(16);"),
        ("this.submission = submission;", "this.submission = submission;\n        LaunchClock.Presented(submission);"),
    ]
    newline = b"\r\n" if b"\r\n" in raw else b"\n"
    for key, value in edits:
        if raw.count(key.encode()) != 1:
            raise ValueError("review source anchor: " + key)
        raw = raw.replace(key.encode(), value.encode().replace(b"\n", newline))
    return raw + newline + (HERE / "LaunchClock.cs").read_bytes().replace(b"\r\n", b"\n").replace(b"\n", newline)


def main():
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    for key in ("public", "release", "original", "update", "sdk", "dotnet", "out"):
        parser.add_argument("--" + key, type=lambda p: Path(p).resolve(), required=True)
    for key in ("public-pin", "release-pin", "build-pin", "update-pin", "sdk-pin"):
        parser.add_argument("--" + key, required=True)
    parser.add_argument("--verify")
    args = parser.parse_args()
    # Use a private import so the existing single-file pair compiler and all of its
    # capture checks stay intact. Do not change the original slow-flush suite.
    adapter = HERE.parent / "badge_slow_window/build.py"
    spec = importlib.util.spec_from_file_location("launch_pair_builder", adapter)
    pair = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(pair)
    pair.ACCOUNT, pair.instrument = SOURCE, instrument
    old, sources = pair.inputs(args)
    pair.require(sources["A"][2] == sources["B"][2], "different Starfall handoffs")
    path = args.out / "diagnostic.json"
    trust = pair.read(path, args.verify)["trust"] if args.verify else pair.compile_pair(args, old, sources)
    record = pair.verify(args, old, sources, trust)
    for unused in ("delayMs", "crystals"):
        del record[unused]
    record["schema"] = SCHEMA
    record["tools"] = {p.name: pair.digest(p) for p in
                       (HERE / "build.py", HERE / "LaunchClock.cs", pair.PERF / "build_probe.py",
                        pair.PERF / "FrameMeter.cs", pair.PERF / "summarize.py")}
    record["pairCompiler"] = pair.digest(adapter)
    if args.verify:
        pair.require(pair.read(path, args.verify) == record, "changed diagnostic artifacts")
    else:
        pair.SDK.save(path, record)
    print(json.dumps(dict(pin=pair.digest(path), schema=SCHEMA)))


if __name__ == "__main__":
    main()
