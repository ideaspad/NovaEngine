"""PLVIEW-03. Verify Starport list navigation and drawing without a window or GPU."""
from argparse import ArgumentParser
from collections import Counter
from hashlib import sha256
import json
from pathlib import Path
import subprocess
import sys


HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
sys.path.insert(0, str(ROOT / "tools/binding_generator"))
from project_build import SCENE_REFS, _environment, _version
sys.path.pop(0)


def check(ok, message):
    if not ok:
        raise ValueError(message)


def digest(path):
    return sha256(path.read_bytes()).hexdigest()


def inputs(types, managed, native):
    session = (types / "session.json").is_file()
    receipt = types / ("session.json" if session else "build.json")
    declarations = types / ("project/types.json" if session else "types.json")
    folder = types / ("client" if session else "bin")
    record = json.loads(receipt.read_bytes())
    check(record["schema"] == ("nova.scene.client.v1" if session else "nova.project.types.v1")
          and record["namespace"] == "starport" and record["profile"] == "preview"
          and record["digest"] == digest(declarations), "expected Starport preview and its declarations")
    references = [folder / (name + ".dll") for name in SCENE_REFS]
    for path in references:
        pin = record["files"]["client"][path.name] if session else record["files"]["bin/" + path.name]
        check(digest(path) == pin, f"mismatched {path}")
    check(native.name == "NovaUiBinding.dll", "expected NovaUiBinding.dll")
    dependencies = [*references, native]
    sources = [HERE / name for name in ("run.py", "List.csproj", "Program.cs", "ListCase.cs")]
    sources.extend([receipt, declarations, ROOT / "tools/binding_generator/project_build.py"])
    if managed:
        manifest = managed.with_name("presentation.json")
        presentation = json.loads(manifest.read_bytes())
        check(session and presentation["schema"] == "nova.presentation.v1"
              and presentation["sessionPin"] == digest(receipt)
              and all(presentation[k] == record[k] for k in ("namespace", "profile", "digest"))
              and presentation["scenePin"] == digest(folder / "Nova.Scene.dll")
              and presentation["assetsPin"] == digest(folder / "Nova.Assets.dll")
              and managed.name == "Nova.Ui.dll" and presentation["files"][managed.name] == digest(managed),
              "mismatched presentation, scene client or UI assembly")
        sources.append(manifest)
        dependencies.append(managed)
    else:
        sources.extend(ROOT / "sdk/presentation/ui" / (stem + ext)
                       for stem in ("Nova.Ui", "Nova.Ui.Controls") for ext in (".cs", ".props"))
    return folder, declarations, sources, dependencies


def verify(report):
    check(report["profile"] == "CPU" and report["simulatedReceipts"] is True
          and report["hardwareGamepad"] is False and report["navigationFrames"] == 8192,
          "unexpected profile or incomplete traversal")
    trace = report["trace"]
    steps = {r["step"]: r for r in trace}
    check(steps["duplicate-tail"]["detail"] == "InvalidTree"
          and steps["rebound"]["detail"]["stale"] == "Stale", "missing rejection")
    check([r["Focused"] for r in trace] == [0, 0, 0, 0, 4093, 4093, 4094, 4095, 4095, 4094, 4095, 0]
          and [r["LastActivated"] for r in trace] == [-1, 0, 0, 0, 0, 0, 0, 0, 4095, 4094, 4095, 4095]
          and trace[-1]["Activations"] == 4, "unexpected focus or activation")
    tail = steps["next-4095"]["detail"]
    check(Counter((c["key"], c["LocalId"]) for c in tail)
          == {("f100000000000fff", 5): 23, ("f100000000001000", 6): 24}, "incorrect tail owners")


def main():
    parser = ArgumentParser(description=__doc__)
    for name in ("dotnet", "types", "native", "out"):
        parser.add_argument("--" + name, required=True, type=Path)
    parser.add_argument("--managed", type=Path, help="use the session's delivered Nova.Ui.dll")
    args = parser.parse_args()
    dotnet, types, native = (p.resolve(strict=True) for p in (args.dotnet, args.types, args.native))
    managed = args.managed.resolve(strict=True) if args.managed else None
    out = args.out.resolve()
    protected = [ROOT, types, native.parent, dotnet.parent] + ([managed.parent] if managed else [])
    check(not out.exists() and not any(out.is_relative_to(p) for p in protected),
          "select a new output directory outside the repository and inputs")
    folder, catalog, sources, dependencies = inputs(types, managed, native)
    before = {path: digest(path) for path in [*sources, *dependencies, dotnet]}
    out.mkdir(parents=True)
    env = _environment(out, dotnet)
    sdk = _version(out, dotnet, target=True)
    config = out / "NuGet.Config"
    config.write_bytes(b"<configuration><packageSources><clear/></packageSources></configuration>")

    def run(log, *command):
        argv = list(map(str, [dotnet, *command]))
        with (out / log).open("xb") as stdout, (out / (log + ".stderr")).open("xb") as stderr:
            proc = subprocess.run(argv, cwd=out, env=env, stdout=stdout, stderr=stderr, timeout=180)
        with (out / "commands.jsonl").open("a", encoding="utf-8", newline="\n") as fp:
            print(json.dumps(dict(command=argv, log=log, code=proc.returncode)), file=fp)
        check(proc.returncode == 0, f"see {out / log} and its .stderr file")

    app = out / "app"
    run("build.log", "build", HERE / "List.csproj", "-c", "Release", "--output", app,
        "--artifacts-path", out / "build", "--configfile", config, "--disable-build-servers",
        "-m:1", "-p:UseSharedCompilation=false", "-p:ImportDirectoryBuildProps=false",
        "-p:ImportDirectoryBuildTargets=false", "-p:ImportDirectoryPackagesProps=false",
        f"-p:TypeBin={folder}", f"-p:NovaUiNative={native}", f"-p:UiAssembly={managed or ''}")
    for path in dependencies:
        check(digest(app / path.name) == before[path], f"mixed {path.name} in test app")
    run("report.json", app / "List.dll", catalog)
    report = json.loads((out / "report.json").read_bytes())
    verify(report)
    check(all(digest(path) == pin for path, pin in before.items()), "input changed while running")
    result = dict(ok=True, dotnet=sdk, managed=bool(managed), profile=report["profile"],
                  navigationFrames=report["navigationFrames"], report=digest(out / "report.json"),
                  binary=digest(app / "List.dll"))
    print(json.dumps(result))
    result["inputs"] = {str(path): pin for path, pin in before.items()}
    (out / "result.json").write_bytes((json.dumps(result, indent=2) + "\n").encode())


if __name__ == "__main__":
    main()
