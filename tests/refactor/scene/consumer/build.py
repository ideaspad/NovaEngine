"""Compile the public SDK assemblies separately from the three RFSDK-03 consumers."""
from hashlib import file_digest
import json
from pathlib import Path


def _sha(path):
    with path.open("rb") as file:
        return file_digest(file, "sha256").hexdigest()


def build(run, app: Path, scene: Path) -> dict:
    work = run.work.resolve(strict=True)
    language = work / "sdk/language/share/NovaLanguage"
    runtime = json.loads((work / "runtime.json").read_bytes())
    hostfxr = Path(runtime["hostfxr"]).resolve(strict=True)
    if _sha(hostfxr) != runtime["hostfxrSha256"]:
        raise ValueError("hostfxr differs from the recorded runtime")
    sources = [app / name for name in ("Managed.csproj", "Entry.cs", "Game.cs", "Actors.cs")]
    sources.extend(language / name for name in (
        "manifest.json", "Nova.Language.cs", "Nova.Language.g.cs", "Nova.Game.cs", "Nova.Spatial.cs"))
    sources.extend(scene / name for name in ("Nova.Scene.props", "Nova.Scene.cs", "Nova.Transform.cs"))
    pins = {path.name: _sha(path) for path in sources}
    bins = work / "variants-bin"
    objects = work / "variants-obj"
    bins.mkdir()
    objects.mkdir()
    rejected = {}

    def compile_part(label, assembly, *properties, errors=()):
        output = bins / label
        log = run("variants-" + label, runtime["dotnet"], "build", app / "Managed.csproj",
                  "-c", "Release", "--output", output, "--disable-build-servers", "-m:1",
                  f"-p:RestoreConfigFile={work / 'NuGet.Config'}", "-p:UseSharedCompilation=false",
                  "-p:ImportDirectoryBuildProps=false", "-p:ImportDirectoryBuildTargets=false",
                  f"-p:BaseIntermediateOutputPath={(objects / label).as_posix()}/",
                  f"-p:NovaRuntimeVersion={runtime['version']}", f"-p:AssemblyName={assembly}",
                  f"-p:PackagesDir={bins.as_posix()}", *properties,
                  expected_error=errors[0] if errors else None)
        if errors:
            if any(item not in log for item in errors) or (output / (assembly + ".dll")).exists():
                raise ValueError(f"unexpected negative result for {label}")
            rejected[label] = errors

    # No scene assembly exists during the entire batch build.
    compile_part("missing-language", "Managed", "-p:Variant=batch", errors=("CS0246", "NovaLangGame", "Game2D"))
    compile_part("language", "Nova.Language", f"-p:NovaLanguageDir={language.as_posix()}")
    compile_part("batch", "Managed", "-p:Variant=batch")
    compile_part("missing-scene", "Managed", "-p:Variant=components", errors=("CS0246", "SceneGame2D", "World"))
    compile_part("scene", "Nova.Scene", f"-p:NovaSceneDir={scene.as_posix()}")

    # This extra file is compiled solely in the failure case. Neither package's
    # internal members should be visible to application code.
    negative = objects / "Forbidden.cs"
    negative.write_text("""using Nova.Gameplay;
class Forbidden {
    int Words() => GameFrame.HeaderWords;
    void Boundary(World world) => world.RequireBoundary();
}
""", encoding="utf-8")
    compile_part("private", "Managed", "-p:Variant=components", f"-p:NegativeCase={negative.as_posix()}",
                 errors=("CS0117", "HeaderWords", "CS1061", "RequireBoundary"))
    for variant in ("components", "mixed"):
        compile_part(variant, "Managed", f"-p:Variant={variant}")

    entries = {}
    artifacts = {}
    libraries = {"Nova.Language.dll": _sha(bins / "language/Nova.Language.dll"),
                 "Nova.Scene.dll": _sha(bins / "scene/Nova.Scene.dll")}
    for variant in ("batch", "components", "mixed"):
        output = bins / variant
        dll = output / "Managed.dll"
        config = output / "Managed.runtimeconfig.json"
        options = json.loads(config.read_bytes())["runtimeOptions"]
        if options["rollForward"] != "Disable" or options["framework"] != {
                "name": "Microsoft.NETCore.App", "version": runtime["version"]}:
            raise ValueError(f"{variant} runtime version mismatch")
        deps = output / "Managed.deps.json"
        dependencies = {key.split("/")[0] + ".dll" for key in json.loads(deps.read_bytes())["libraries"]}
        expected = {"Managed.dll", "Nova.Language.dll"}
        if variant != "batch":
            expected.add("Nova.Scene.dll")
        if dependencies != expected or {p.name for p in output.glob("*.dll")} != expected:
            raise ValueError(f"{variant} unexpected application dependency set: {dependencies}")
        files = {name: _sha(output / name) for name in expected | {deps.name, config.name}}
        if any(files[name] != libraries[name] for name in expected - {"Managed.dll"}):
            raise ValueError(f"{variant} uses a different SDK assembly")
        artifacts[variant] = files
        entries[variant] = (hostfxr, config, dll)
    if len({files["Managed.dll"] for files in artifacts.values()}) != 3:
        raise ValueError("expected three distinct managed consumers")
    if any(_sha(path) != pins[path.name] for path in sources):
        raise ValueError("inputs changed during variant compilation")
    record = dict(inputs=pins, libraries=libraries, artifacts=artifacts, rejected=rejected,
                  hostfxr=runtime["hostfxrSha256"], runtime=runtime["version"])
    (work / "variants-build.json").write_text(json.dumps(record, indent=2, sort_keys=True) + "\n", encoding="utf-8")
    return entries
