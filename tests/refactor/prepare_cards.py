"""Build the REF declarations once and create an editable, source-only test project."""

from __future__ import annotations

import argparse
from hashlib import sha256
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
TOOLS = Path("tools/binding_generator")
TYPES = Path("tests/refactor/types")
NATIVE = Path("tests/library/metadata/halo.json")
EXPORT = TOOLS / "managed/ExportDeclarations.csproj"
INPUTS = (
    NATIVE, NATIVE.with_name("history.json"), TYPES / "Sprite.cs", TYPES / "Health.cs",
    EXPORT, EXPORT.with_suffix(".cs"), Path("engine/reflection/managed/Nova.Declarations.cs"),
    Path("engine/bridges/registration/generate.py"),
    *(TOOLS / (module + ".py") for module in ("selected_types", "type_catalog", "type_schema",
                                             "declared_types", "library_metadata", "declaration_bindings")),
)
BINDINGS = "6811948e3e7294e2634c0ac461cf9d78bf6b40cc3a375123f58bf7bb3a9bd45d"


def digest(path: Path) -> str:
    return sha256(path.read_bytes()).hexdigest()


def prepare(out: Path, dotnet: str = "dotnet") -> Path:
    """Use the same project inputs as run_selection. Do not build a runtime or start the game."""
    out = out.resolve()
    if out.is_relative_to(ROOT) or ROOT.is_relative_to(out) or os.path.lexists(out):
        raise ValueError("use a new output directory outside the repository")
    sdk = shutil.which(dotnet)
    if not sdk:
        raise FileNotFoundError(f"missing .NET SDK 11 command: {dotnet}")
    sdk = str(Path(sdk).resolve())
    out.mkdir(parents=True)
    stage = out / "inputs"
    tmp = out / "temp"
    tmp.mkdir()
    for rel in INPUTS:
        target = stage / rel
        target.parent.mkdir(exist_ok=True, parents=True)
        shutil.copyfile(ROOT / rel, target)
    pins = {key.as_posix(): digest(stage / key) for key in INPUTS}

    env = dict(os.environ, TMP=str(tmp), TEMP=str(tmp), TMPDIR=str(tmp), DOTNET_CLI_HOME=str(tmp),
               DOTNET_ROOT=str(Path(sdk).parent), DOTNET_CLI_TELEMETRY_OPTOUT="1",
               DOTNET_CLI_WORKLOAD_UPDATE_NOTIFY_DISABLE="true", DOTNET_GENERATE_ASPNET_CERTIFICATE="false",
               DOTNET_ADD_GLOBAL_TOOLS_TO_PATH="false", DOTNET_NOLOGO="1", NUGET_PACKAGES=str(tmp / "packages"),
               NUGET_HTTP_CACHE_PATH=str(tmp / "http"), PYTHONUTF8="1", PYTHONDONTWRITEBYTECODE="1")
    commands = []

    def run(name: str, *args) -> Path:
        commands.append([str(value) for value in args])
        log = out / name
        with log.open("xb") as output, (out / (name + ".err")).open("xb") as err:
            subprocess.run(commands[-1], check=True, cwd=stage, env=env, stdout=output, stderr=err, timeout=180)
        return log

    version = run("sdk.txt", sdk, "--version").read_text(encoding="utf-8").strip()
    if not version.startswith("11."):
        raise ValueError(f"expected the .NET 11 SDK, got {version}")
    compiler = out / "compiler"
    run("build.log", sdk, "build", EXPORT, "-c", "Release", "--disable-build-servers",
        "--artifacts-path", tmp / "build", "-o", compiler, "--source", tmp, "-p:NuGetAudit=false",
        "-p:ImportDirectoryBuildProps=false", "-p:ImportDirectoryBuildTargets=false")
    declarations = run("declarations.json", sdk, compiler / "ExportDeclarations.dll",
                       TYPES / "Sprite.cs", TYPES / "Health.cs")
    full = out / "full"
    # Load only the staged CLI and its siblings, independent of the caller's Python search path.
    run("selection.log", sys.executable, "-E", "-s", "-B", "-X", "utf8", TOOLS / "selected_types.py", "--native", NATIVE,
        "--managed", declarations, "--platform", "windows", "--history", NATIVE.with_name("history.json"),
        "--version", "1", "--assembly", "ProjectComponents", "--out", full,
        "--module", "Glow", "--module", "Gameplay", "--module", "Display", "--require", "d100000000000001")

    # Only the declaration phase needs a compiler. The editable folder contains no derived cache.
    sys.path.insert(0, str(HERE / "data"))
    try:
        import card_fixture
    finally:
        del sys.path[0]
    catalog = full / "types.json"
    if digest(full / "Nova.Types.g.cs") != BINDINGS or digest(catalog) != card_fixture.TYPES_SHA256:
        raise ValueError("the compiler did not reproduce the RFTYPE-03 declaration fixture")
    if any(digest(ROOT / key) != value or digest(stage / key) != value for key, value in pins.items()):
        raise ValueError("declaration inputs changed during preparation")
    project = out / "project"
    card_fixture.make_project(project, catalog)
    summary = dict(sdk=version, commands=commands, inputs=pins, bindings=BINDINGS, types=digest(catalog),
                   project={p.relative_to(project).as_posix(): digest(p)
                            for p in sorted(project.rglob("*")) if p.is_file()})
    with (out / "prepared.json").open("x", encoding="utf-8", newline="\n") as stream:
        json.dump(summary, stream, indent=2, ensure_ascii=False)
        stream.write("\n")
    return catalog


def main(args=None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", required=True, type=Path, help="new output outside the repository")
    parser.add_argument("--dotnet", default="dotnet", help="local .NET SDK 11 executable")
    options = parser.parse_args(args)
    try:
        print(prepare(options.out, options.dotnet))
    except (ValueError, OSError, subprocess.SubprocessError) as error:
        parser.error(f"{error} (logs under {options.out})")
    return 0


if __name__ == "__main__":
    sys.exit(main())
