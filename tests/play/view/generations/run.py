"""PLVIEW-04. Reproduce E4 with the original adapter, then exercise the candidate on the same CPU library."""
import argparse
from hashlib import sha256
import json
from pathlib import Path
import shutil
import subprocess
import sys

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
sys.path.insert(0, str(ROOT / "tools/binding_generator"))
try:
    from project_build import _environment
finally:
    del sys.path[0]

SDK = ROOT / "sdk/presentation/vfx"
PROBE = ROOT / "reports/architecture-639675f/probes/EffectProbe.cs"
BASE = "1dcaa0d6ac3a3a33dbe3c6c2b8cea1e5b75a9eaf"
ORIGINAL = "f4272da322b26382372c003efd23f4c266f326c5e5942afcbb01c11c3b10734a"
TYPES = ("Nova.Assets.dll", "Nova.Scene.dll", "Game.Types.dll", "Nova.Language.dll")


def check(condition, reason):
    if not condition:
        raise ValueError(reason)


def digest(path):
    return sha256(path.read_bytes()).hexdigest()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for key in ("out", "dotnet", "types", "native"):
        parser.add_argument("--" + key, type=Path, required=True)
    parser.add_argument("--managed", type=Path, help="test a deployed Nova.Effects.dll instead of installing sources")
    parser.add_argument("--legacy", type=Path, help="archived Nova.Effects.cs from 1dcaa0d for a shallow checkout")
    args = parser.parse_args()
    dotnet = args.dotnet.resolve(strict=True)
    native = (args.native / "bin/NovaEffects.dll").resolve(strict=True)
    typed = args.types.resolve(strict=True)
    candidates = [p for p in (typed / "bin", typed / "client") if all((p / f).is_file() for f in TYPES)]
    check(len(candidates) == 1, "expected one matching bin/ or client/ directory")
    refs = candidates[0]
    managed = args.managed.resolve(strict=True) if args.managed else None
    out = args.out.resolve()
    roots = [ROOT, dotnet.parent, native.parents[1], typed]
    if managed:
        roots.append(managed.parent)
        manifest, session = managed.with_name("presentation.json"), typed / "session.json"
        receipt = json.loads(manifest.read_bytes())
        check(managed.name == "Nova.Effects.dll" and receipt["files"][managed.name] == digest(managed)
              and receipt["assetsPin"] == digest(refs / "Nova.Assets.dll")
              and receipt["scenePin"] == digest(refs / "Nova.Scene.dll")
              and receipt["sessionPin"] == digest(session), "managed effect and project do not match")
    check(not out.exists() and not any(out.is_relative_to(p) for p in roots), "expected a new external directory")
    out.mkdir(parents=True)
    env = _environment(out, dotnet)
    (out / "NuGet.Config").write_text("<configuration><packageSources><clear/></packageSources></configuration>")

    def run(label, *cmd, cwd=out):
        argv = list(map(str, cmd))
        result = subprocess.run(argv, cwd=cwd, env=env, stdout=subprocess.PIPE,
                                stderr=subprocess.STDOUT, timeout=180)
        log = out / (label + ".log")
        log.write_bytes(result.stdout)
        with (out / "commands.jsonl").open("a", encoding="utf-8") as file:
            print(json.dumps(dict(command=argv, cwd=str(cwd), log=log.name, code=result.returncode)), file=file)
        check(result.returncode == 0, f"see {log}")
        return result.stdout.decode("utf-8-sig").strip()

    version = run("dotnet", dotnet, "--version")
    check(version.startswith("10."), "use the .NET 10 SDK")
    original = args.legacy.read_bytes() if args.legacy else subprocess.check_output(
        ["git", "-C", ROOT, "show", f"{BASE}:sdk/presentation/vfx/Nova.Effects.cs"])
    original = original.replace(b"\r\n", b"\n")
    check(sha256(original).hexdigest() == ORIGINAL, "wrong historical adapter")
    sdk = out / "sdk"
    if not managed:
        run("install", sys.executable, "-I", "-B", "-S", "-X", "utf8", SDK / "install.py", "--prefix", sdk)
        sdk = sdk / "share/NovaEffects"
        check(digest(sdk / "Nova.Effects.cs") == digest(SDK / "Nova.Effects.cs"), "installation drift")
    inputs = [native, PROBE, HERE / "Generations.csproj", HERE / "Program.cs", HERE / "run.py",
              *(refs / f for f in TYPES), managed or sdk / "Nova.Effects.cs"]
    if managed:
        inputs.extend((manifest, session))
    pins = {str(p): digest(p) for p in inputs}
    summary = dict(base=BASE, original=ORIGINAL, dotnet=version, inputs=pins)
    for label in ("before", "after"):
        src, app = out / label / "src", out / label / "app"
        src.mkdir(parents=True)
        shutil.copyfile(HERE / "Generations.csproj", src / "Generations.csproj")
        shutil.copyfile(PROBE if label == "before" else HERE / "Program.cs", src / "Program.cs")
        options = []
        if label == "before":
            (src / "Nova.Effects.cs").write_bytes(original)
        elif managed:
            options.append(f"-p:EffectsAssembly={managed}")
        else:
            options.append(f"-p:EffectsProps={sdk / 'Nova.Effects.props'}")
        run(label + "-build", dotnet, "build", src / "Generations.csproj", "-c", "Release", "-o", app,
            "--disable-build-servers", "-m:1", "--configfile", out / "NuGet.Config", "-p:UseSharedCompilation=false",
            "-p:ImportDirectoryBuildProps=false", "-p:ImportDirectoryBuildTargets=false", "-p:NuGetAudit=false",
            f"-p:TypeBin={refs}", *options)
        shutil.copyfile(native, app / native.name)
        for path in [native, *(refs / f for f in TYPES)]:
            check(digest(app / path.name) == pins[str(path)], f"wrong library {path}")
        if managed and label == "after":
            check(digest(app / managed.name) == pins[str(managed)], "wrong managed assembly")
        summary[label] = json.loads(run(label, dotnet, "Generations.dll", "17", "42", "43", cwd=app))

    before, after = summary["before"], summary["after"]
    check(before["collision"] == "Accepted" and before["sameArray"] and before["matchesReplacement"]
          and not before["matchesOld"], "E4 did not reproduce")
    for mode in ("reused", "automatic"):
        check(all(after[mode][key] == before[key] for key in ("oldFirst", "newFirst")), "trajectory changed")
    check(before["old"] == after["reused"]["old"] == after["reused"]["current"], "changed public timeline")
    check(all(after["reused"][key] == after["automatic"][key] for key in ("oldDigest", "newDigest")),
          "generation changed simulation")
    current_app = out / "after/app"
    expected = managed.name if managed else "Generations.dll"
    check(Path(after["managed"]) == current_app / expected and Path(after["native"]) == current_app / native.name,
          "unexpected module location")
    check(all(digest(p) == pins[str(p)] for p in inputs), "input changed during test")
    (out / "summary.json").write_text(json.dumps(summary, indent=2) + "\n", encoding="utf-8")
    print(json.dumps(dict(summary=str(out / "summary.json"), sha256=digest(out / "summary.json"))))


if __name__ == "__main__":
    main()
