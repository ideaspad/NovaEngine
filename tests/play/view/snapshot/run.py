"""PLVIEW-02. Exercise the public UI skin and input API on a CPU-only project."""
from argparse import ArgumentParser
from hashlib import sha256
import json
from pathlib import Path
import shutil
import subprocess
import sys


HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
sys.path.insert(0, str(ROOT / "tools/binding_generator"))
from project_build import _environment
sys.path.pop(0)


def check(ok, reason):
    if not ok:
        raise ValueError(reason)


def digest(path):
    return sha256(path.read_bytes()).hexdigest()


def main():
    parser = ArgumentParser(description=__doc__)
    for name in ("dotnet", "types", "out"):
        parser.add_argument("--" + name, type=Path, required=True)
    parser.add_argument("--managed", type=Path, help="use a compiled Nova.Ui.dll instead of installing the UI source")
    parser.add_argument("--native", type=Path, help="also exercise a CPU NovaUiBinding.dll with preview declarations")
    args = parser.parse_args()
    dotnet = args.dotnet.resolve(strict=True)
    types = args.types.resolve(strict=True)
    assets, = [p for folder in ("bin", "client") if (p := types / folder / "Nova.Assets.dll").is_file()]
    refs = [assets, *(assets.parent / name for name in ("Nova.Language.dll", "Nova.Scene.dll", "Game.Types.dll"))]
    managed = args.managed.resolve(strict=True) if args.managed else None
    native = args.native.resolve(strict=True) if args.native else None
    out = args.out.resolve()
    protected = [ROOT, types, dotnet.parent] + [p.parent for p in (managed, native) if p]
    check(not out.exists() and not any(out.is_relative_to(p) for p in protected), "select a new external directory")
    out.mkdir(parents=True)
    env = _environment(out, dotnet)
    (out / "NuGet.Config").write_text("<configuration><packageSources><clear/></packageSources></configuration>",
                                      encoding="utf-8")

    def run(label, *cmd):
        argv = list(map(str, cmd))
        result = subprocess.run(argv, cwd=out, env=env, stdout=subprocess.PIPE,
                                stderr=subprocess.STDOUT, timeout=180)
        log = out / (label + ".log")
        log.write_bytes(result.stdout)
        with (out / "commands.jsonl").open("a", encoding="utf-8") as fp:
            print(json.dumps(dict(command=argv, log=log.name, code=result.returncode)), file=fp)
        check(result.returncode == 0, f"see {log}")
        return result.stdout.decode("utf-8-sig").strip()

    version = run("version", dotnet, "--version")
    check(version.startswith("10."), "use .NET 10")
    ui = ROOT / "sdk/presentation/ui"
    inputs = [HERE / f for f in ("run.py", "Snapshot.csproj", "Program.cs")] + refs
    extra = []
    if native:
        catalog = (types / "project/types.json").resolve(strict=True)
        inputs.extend((native, catalog))
        extra.append(catalog)
    if managed:
        inputs.append(managed)
        receipt = managed.with_name("presentation.json")
        if receipt.is_file():
            presentation = json.loads(receipt.read_bytes())
            check(presentation["files"]["Nova.Ui.dll"] == digest(managed) and
                  presentation["assetsPin"] == digest(assets), "mismatched presentation receipt")
            inputs.append(receipt)
        option = f"-p:UiAssembly={managed}"
    else:
        sources = [ui / name for name in ("Nova.Ui.cs", "Nova.Ui.props")]
        inputs.extend(sources)
        prefix = out / "sdk"
        run("install", sys.executable, "-I", "-B", "-S", "-X", "utf8", ui / "install.py", "--prefix", prefix)
        installed = prefix / "share/NovaUi"
        for path in sources:
            check(digest(path) == digest(installed / path.name), f"installed source differs: {path.name}")
        option = f"-p:UiProps={installed / 'Nova.Ui.props'}"
    hashes = {str(path): digest(path) for path in inputs}
    src, app = out / "src", out / "app"
    src.mkdir()
    for name in ("Snapshot.csproj", "Program.cs"):
        shutil.copyfile(HERE / name, src / name)
    run("build", dotnet, "build", src / "Snapshot.csproj", "-c", "Release", "-o", app, "--disable-build-servers",
        "-p:UseSharedCompilation=false", f"-p:TypeBin={assets.parent}", option)
    for ref in refs:
        check(digest(app / ref.name) == digest(ref), f"assembly mismatch: {ref.name}")
    if managed:
        check(digest(app / "Nova.Ui.dll") == digest(managed), "UI assembly mismatch")
    if native:
        bridge = app / "NovaUiBinding.dll"
        shutil.copyfile(native, bridge)
        check(digest(bridge) == digest(native), "UI native library mismatch")
    report = json.loads(run("cpu", dotnet, app / "Snapshot.dll", *extra))
    check(report["jointLayout"] == bool(native), "missing native layout result")
    check(all(digest(path) == hashes[str(path)] for path in inputs), "input changed during verification")
    result = dict(target="CPU", devicePresentation=False, dotnet=version, inputs=hashes,
                  binary=digest(app / "Snapshot.dll"), **report)
    (out / "result.json").write_text(json.dumps(result, indent=2) + "\n", encoding="utf-8")
    print(json.dumps(report))


if __name__ == "__main__":
    main()
