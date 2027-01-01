"""Independently sign one Starfall slow-flush diagnostic pair. Never sign an input tree."""
import argparse
from hashlib import sha256
import json
from pathlib import Path
from runpy import run_path
import shutil

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
PERF = HERE.parent / "performance"
BASE = run_path(str(PERF / "build_probe.py"))
SDK, ROUND = BASE["application"], BASE["ROUND"]
DRIVER = run_path(str(HERE.parents[1] / "flow/driver/update.py"))
require, digest, inventory = BASE["require"], BASE["digest"], BASE["inventory"]
ACCOUNT = "Application/Badge/BadgeAccount.cs"
SCHEMA = "nova.starfall.slow-window.build.v1"


def instrument(raw):
    """Require unique source anchors and keep actual flush, move and fallback code."""
    edits = [
        ("private bool staged;", "private bool staged;\n        internal bool Delay;"),
        ("Prepare(files);", """if (gems == 8)
            {
                BadgeDelay.Arm(draft.RequestId, Minimum);
                files[0].Delay = true;
            }
            Prepare(files);
            if (gems == 8) BadgeDelay.Prepared();"""),
        ("stream.Flush(flushToDisk: true);", """if (Delay) BadgeDelay.Wait(temp);
            stream.Flush(flushToDisk: true);
            if (Delay) BadgeDelay.Flushed();"""),
        ("var candidates = draft?.Take(this, gems);",
         "BadgeDelay.Claim(draft?.Id);\n        var candidates = draft?.Take(this, gems);"),
        ("temp = candidate.temp;", "temp = candidate.temp;\n            BadgeDelay.Adopt(temp);"),
        ("File.Move(temp, target, overwrite: true);",
         "File.Move(temp, target, overwrite: true);\n            BadgeDelay.Move(temp);"),
        ("Persist(writes, sent ? candidates : null);",
         "Persist(writes, sent ? candidates : null);\n            if (sent) BadgeDelay.Published(request);"),
    ]
    newline = b"\r\n" if b"\r\n" in raw else b"\n"
    for key, value in edits:
        require(raw.count(key.encode()) == 1, "review instrumentation: " + key)
        raw = raw.replace(key.encode(), value.encode().replace(b"\n", newline))
    return raw + newline + (HERE / "Delay.cs").read_bytes().replace(b"\r\n", b"\n").replace(b"\n", newline)


def read(path, pin):
    return BASE["parse"](BASE["read"](path, pin))


def inputs(args):
    a, b = args.original, args.update
    pub = read(args.public, args.public_pin)
    bc = read(args.release, args.release_pin)
    old = read(a / "build.json", args.build_pin)
    new = read(b / "update.json", args.update_pin)
    record = read(args.public.parent / "authors.json", pub["authors"])["Starfall-pack"]["verified"]
    matrix = read(args.public.parent / "matrix.json", pub["matrixPin"])["Starfall"]["pack"]
    require(bc["public"] == args.public_pin and bc["authors"] == pub["authors"]
            and bc["matrix"] == pub["matrixPin"] and bc["seal"] == pub["receiptPin"] == new["receiptPin"]
            and bc["updates"]["Starfall-pack"] == record and record["ok"] and record["signed"]
            and record["pin"] == args.update_pin and record["modulePin"] == new["modulePin"]
            and record["manifestPin"] == matrix["manifestPin"] == new["candidate"]["manifest.json"],
            "mismatched approved candidate")
    require(old["profile"] == new["profile"] == "pack" and old["project"] == new["project"] == "starfall"
            and old["business"] == "A" and new["version"] == "B" and old["trust"] == pub["trust"]
            and old["manifestPin"] == new["originalManifestPin"] == matrix["aManifestPin"]
            and old["modulePin"] == new["originalModulePin"] and old["hostPin"] == new["hostPin"]
            and old["sdkPin"] == new["sdkPin"] == pub["sdkPin"] == args.sdk_pin
            and old["dotnetSdk"] == new["dotnetSdk"] and args.dotnet == Path(pub["dotnet"]).resolve()
            and inventory(a / "app") == old["files"] and inventory(b / "candidate") == new["candidate"],
            "wrong signed Starfall pair")
    SDK.installation(args.sdk, args.sdk_pin)
    sources = {}
    for version, path, expected in (("A", a, old["inputs"]), ("B", b, old["inputs"] | new["overlay"])):
        project = path / "work/game"
        info = ROUND["inspect"](project)
        require(info["files"] == expected, "changed original game")
        raw = (project / ACCOUNT).read_bytes()
        require(sha256(raw).hexdigest() == expected[ACCOUNT], "changed badge source")
        sources[version] = (project, info, instrument(raw))
    require(sources["A"][2].replace(b"Minimum = 6;", b"Minimum = 8;") == sources["B"][2],
            "review threshold differences")
    return old, sources


def compile_pair(args, old, sources):
    out = args.out
    require(not out.exists() and not any(out.is_relative_to(p) for p in
            (ROOT, args.original, args.update, args.sdk, args.dotnet.parent)), "choose a fresh external output")
    work, app = out / "work", out / "app"
    work.mkdir(parents=True)
    for name in ("host", "signing"):
        shutil.copytree(args.sdk / name, work / name)
    BASE["instrument"](work / "host", detailed=True)
    compiler = SDK.Compiler(work, args.dotnet)
    require(compiler.version == old["dotnetSdk"], "different toolchain")
    compiler.compile("issuer", work / "signing/Issuer.csproj")
    key = out / "private/issuer.bin"
    key.parent.mkdir()
    trust = compiler.issue(key, "init")["trust"]
    require(trust != old["trust"], "test identity must be new")
    for name, pin in old["files"].items():
        if not name.startswith("business/") and name != "Nova.Desktop.dll":
            target = app / name
            target.parent.mkdir(exist_ok=True, parents=True)
            shutil.copyfile(args.original / "app" / name, target)
            require(digest(target) == pin, "original changed while copying")
    props = ["-p:TypeBin=" + str(app), "-p:Presentation=" + str(app), "-p:NovaProject=starfall"]
    host = compiler.compile("host", work / "host/Nova.Desktop.csproj", *props,
                            "-p:NovaTrust=" + trust, profile="pack")
    shutil.copyfile(host / "Nova.Desktop.dll", app / "Nova.Desktop.dll")
    hp = digest(app / "Nova.Desktop.dll")
    require(hp != old["hostPin"], "missing diagnostic host")
    for version, (project, info, raw) in sources.items():
        game = work / "game"
        SDK.stage_project(project, game, info, ROUND["inspect"])
        (game / ACCOUNT).write_bytes(raw)
        staged = ROUND["inspect"](game)
        require(staged["files"] == info["files"] | {ACCOUNT: sha256(raw).hexdigest()}
                and staged["sources"] == info["sources"], "unexpected instrumentation")
        module = compiler.compile("module" + version, game / "Application/Business.csproj", *props,
                                  "-p:HostBin=" + str(host), "-p:NovaHostPin=" + hp,
                                  profile="pack", expected=info["sources"]) / SDK.MODULE
        game.rename(work / ("sources" + version))
        options = ["--app", app, "--module", module, "--sdk", args.sdk_pin]
        if version == "A":
            compiler.issue(key, "sign", *options)
        else:
            compiler.issue(key, "candidate", *options, "--version", "B", "--out", out / "candidate")
    return trust


def verify(args, old, sources, trust):
    out, work = args.out, args.out / "work"
    issuer = work / "compiled/issuer/Nova.Issuer.dll"
    require(trust != old["trust"] and inventory(work / "signing") == inventory(args.sdk / "signing"),
            "original trust or changed issuer source")
    live = DRIVER["Live"](out / "app", out / "candidate", args.dotnet, issuer, trust, args.sdk_pin)
    live.check()
    test_files = inventory(out / "app")
    unchanged = lambda files: {k: v for k, v in files.items()
                               if k != "Nova.Desktop.dll" and not k.startswith("business/")}
    require(unchanged(test_files) == unchanged(old["files"]) and live.inputs["hostPin"] != old["hostPin"]
            and old["files"] == inventory(args.original / "app")
            and read(args.update / "update.json", args.update_pin)["candidate"] == inventory(args.update / "candidate"),
            "unexpected app changes")
    originals, observed = {}, {}
    for version, (_, info, raw) in sources.items():
        originals[version] = info["files"][ACCOUNT]
        observed[version] = sha256(raw).hexdigest()
        require(inventory(work / ("sources" + version)) == info["files"] | {ACCOUNT: observed[version]}
                and live.inputs[version]["modulePin"] == digest(work / ("compiled/module" + version) / SDK.MODULE),
                "different diagnostic source or module")
    tools = [HERE / "build.py", HERE / "Delay.cs", PERF / "build_probe.py", PERF / "FrameMeter.cs",
             PERF / "pair.py", PERF / "summarize.py"]
    return dict(schema=SCHEMA, delayMs=3800, crystals=8, diagnosticOnly=True, trust=trust, inputs=live.inputs,
                issuer=digest(issuer), host=inventory(work / "host"), original=args.build_pin, update=args.update_pin,
                public=args.public_pin, release=args.release_pin, sdk=args.sdk_pin, before=originals, after=observed,
                tools={path.name: digest(path) for path in tools})


def main():
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    for name in ("public", "release", "original", "update", "sdk", "dotnet", "out"):
        parser.add_argument("--" + name, type=lambda s: Path(s).resolve(), required=True)
    for name in ("public-pin", "release-pin", "build-pin", "update-pin", "sdk-pin"):
        parser.add_argument("--" + name, required=True)
    parser.add_argument("--verify")
    args = parser.parse_args()
    old, sources = inputs(args)
    path = args.out / "diagnostic.json"
    trust = read(path, args.verify)["trust"] if args.verify else compile_pair(args, old, sources)
    result = verify(args, old, sources, trust)
    if args.verify:
        require(read(path, args.verify) == result, "diagnostic inputs or outputs changed")
    else:
        SDK.save(path, result)
    print(json.dumps(dict(ok=True, pin=digest(path), schema=SCHEMA, delayMs=3800)))


if __name__ == "__main__":
    main()
