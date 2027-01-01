"""Recompile the sealed game's source for a separately signed, diagnostic-only host."""
import argparse
from pathlib import Path
from runpy import run_path
import shutil

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
ROUND = run_path(str(ROOT / "tools/cli/verify/round/update.py"))
archive, application = ROUND["archive"], ROUND["application"]
read, digest, parse, require, inventory = archive.read, archive.digest, archive.parse, archive.require, archive.inventory


def insert(path, replacements):
    raw = path.read_bytes()
    newline = b"\r\n" if b"\r\n" in raw else b"\n"
    for old, new in replacements:
        require(raw.count(old.encode()) == 1, "unexpected source: " + old)
        raw = raw.replace(old.encode(), new.encode().replace(b"\n", newline))
    path.write_bytes(raw)


def instrument(host, detailed=False):
    for name in ("FrameLoop.cs", "window/Surface.cs") + (("Launcher.cs",) if detailed else ()):
        require((host / name).read_bytes().replace(b"\r\n", b"\n") ==
                (ROOT / "hosts/windows/application" / name).read_bytes().replace(b"\r\n", b"\n"),
                "SDK and current source disagree")
    if detailed:
        insert(host / "Launcher.cs", [
            ('string stage = "arguments";', 'using var meter = FrameMeter.Open();\n        string stage = "arguments";'),
            ('stage = "installation";', 'stage = "installation";\n            FrameMeter.Boot("Install");'),
            ('stage = "business";', 'stage = "business";\n            FrameMeter.Boot("Verified");'),
            ("using var game = boot.Create();", 'using var game = boot.Create();\n            FrameMeter.Boot("Created");'),
            ("game.Start(info);", 'game.Start(info);\n            FrameMeter.Boot("Started");'),
            ("var loop = new FrameLoop(", 'FrameMeter.Boot("Window");\n                var loop = new FrameLoop('),
        ])
        insert(host / "FrameLoop.cs", [
            ("held = !held;", "held = !held;\n            FrameMeter.Input(held, edge.X, edge.Y);"),
            ("game.Update(ref frame);", "FrameMeter.Update(clock, elapsed);\n        game.Update(ref frame);"),
            ("game.Presented(receipt.Completion);", "game.Presented(receipt.Completion);\n        FrameMeter.Presented();"),
        ])
    setup = 'FrameMeter.Boot("Play");' if detailed else 'using var meter = new FrameMeter();'
    end = 'FrameMeter.End(completed);' if detailed else 'meter.End(completed.Completion);'
    draw = 'FrameMeter.Draw(receipt);' if detailed else 'FrameMeter.Draw();'
    insert(host / "FrameLoop.cs", [
        ("var watch = Stopwatch.StartNew();", setup + "\n        var watch = Stopwatch.StartNew();"),
        ("ulong elapsed = window.FrameElapsed((ulong)Math.Min(", "FrameMeter.Start();\n            ulong elapsed = window.FrameElapsed((ulong)Math.Min("),
        ("var receipt = Submit();", "FrameMeter.Submit();\n        var receipt = Submit();\n        FrameMeter.SurfaceDone();"),
        ("if (Render(elapsed, watch).Presented != 1) return;",
         "var completed = Render(elapsed, watch);\n            if (completed.Presented != 1) return;\n            " + end)
    ])
    insert(host / "window/Surface.cs", [("LastGpuReceipt = receipt;", draw + "\n        LastGpuReceipt = receipt;")])
    meter = host / "FrameMeter.cs"
    require(not meter.exists(), "unexpected probe in host")
    # Preserve v1's exact instrumentation source for reproducibility.
    source = (HERE / meter.name).read_bytes().replace(b"\r\n", b"\n")
    require(source.startswith(b"#if NOVA_DETAILED_PROBE\n") and source.endswith(b"#endif\n"), "probe format")
    v2, v1 = source.split(b"\n", 1)[1].removesuffix(b"#endif\n").split(b"#else\n")
    meter.write_bytes(v2 if detailed else v1)


def build(args):
    out, dotnet, sdk, a, b = (getattr(args, name).resolve() for name in ("out", "dotnet", "sdk", "original", "update"))
    require(not out.exists() and not any(out.is_relative_to(p) for p in (ROOT, sdk, a, b, dotnet.parent)),
            "choose a fresh independent output")
    record = parse(read(a / "build.json", args.build_pin))
    update = parse(read(b / "update.json", args.update_pin))
    require(record["profile"] == update["profile"] == "pack" and
            record["sdkPin"] == update["sdkPin"] == args.sdk_pin and
            record["project"] == update["project"] and record["hostPin"] == update["hostPin"] and
            record["manifestPin"] == update["originalManifestPin"] and
            update["version"] == "B" and update["candidate"] == inventory(b / "candidate"), "wrong pair")
    require(record["files"] == inventory(a / "app"), "changed original installation")
    application.installation(sdk, args.sdk_pin)
    out.mkdir()
    work = out / "work"
    work.mkdir()
    for name in ("host", "signing"):
        shutil.copytree(sdk / name, work / name)
    instrument(work / "host", args.detailed)
    compiler = application.Compiler(work, dotnet)
    require(compiler.version == record["dotnetSdk"] == update["dotnetSdk"], "mismatched SDK")
    compiler.compile("issuer", work / "signing/Issuer.csproj")
    key = out / "private/issuer.bin"
    key.parent.mkdir()
    trust = compiler.issue(key, "init")["trust"]
    require(trust != record["trust"], "diagnostic trust must be independent")

    app = out / "app"
    app.mkdir()
    for name, pin in record["files"].items():
        if not name.startswith("business/") and name != "Nova.Desktop.dll":
            path = app / name
            path.parent.mkdir(exist_ok=True, parents=True)
            shutil.copyfile(a / "app" / name, path)
            require(digest(path) == pin, "input changed while copying")
    props = ["-p:TypeBin=" + str(app), "-p:Presentation=" + str(app), "-p:NovaProject=" + record["project"]]
    host = compiler.compile("host", work / "host/Nova.Desktop.csproj", *props,
                            "-p:NovaTrust=" + trust, profile="pack")
    shutil.copyfile(host / "Nova.Desktop.dll", app / "Nova.Desktop.dll")
    hp = digest(app / "Nova.Desktop.dll")
    require(hp != record["hostPin"], "missing diagnostic host")
    for version, source, expected in (("A", a, record["inputs"]), ("B", b, record["inputs"] | update["overlay"])):
        project = source / "work/game"
        info = ROUND["inspect"](project)
        require(info["files"] == expected, "unrelated game source")
        game = work / "game"
        application.stage_project(project, game, info, ROUND["inspect"])
        module = compiler.compile("module" + version, game / "Application/Business.csproj", *props,
                                  "-p:HostBin=" + str(host), "-p:NovaHostPin=" + hp,
                                  profile="pack", expected=info["sources"]) / application.MODULE
        game.rename(work / ("sources" + version))
        options = ["--app", app, "--module", module, "--sdk", args.sdk_pin]
        if version == "A":
            compiler.issue(key, "sign", *options)
        else:
            compiler.issue(key, "candidate", *options, "--version", "B", "--out", out / "candidate")
    from importlib.util import module_from_spec, spec_from_file_location
    spec = spec_from_file_location("driver_update", HERE.parents[1] / "flow/driver/update.py")
    driver = module_from_spec(spec)
    spec.loader.exec_module(driver)
    issuer = work / "compiled/issuer/Nova.Issuer.dll"
    live = driver.Live(app, out / "candidate", dotnet, issuer, trust, args.sdk_pin)
    live.check()
    require(inventory(a / "app") == record["files"], "modified original")
    application.save(out / "diagnostic.json", dict(schema="nova.frameprobe.build.v1", trust=trust,
        inputs=live.inputs, issuer=digest(issuer), host=inventory(work / "host"), original=args.build_pin,
        update=args.update_pin, sourcesA=inventory(work / "sourcesA"), sourcesB=inventory(work / "sourcesB")))
    return digest(out / "diagnostic.json")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument("--detailed", action="store_true", help="v2 phase counters and input receipts")
    for opt in ("original", "update", "out", "dotnet", "sdk"):
        parser.add_argument("--" + opt, type=Path, required=True)
    for opt in ("build-pin", "update-pin", "sdk-pin"):
        parser.add_argument("--" + opt, required=True)
    print(build(parser.parse_args()))
