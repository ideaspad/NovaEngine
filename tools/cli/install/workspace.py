"""Create a local VS Code workspace against one installed SDK and one existing game."""
from __future__ import annotations

import json
from pathlib import Path
import sys
from tempfile import TemporaryDirectory
from xml.sax.saxutils import escape

from build_game import plain_path
from nova_builder import managed_game
from nova_game import _describe, _destination


def _msbuild_path(path):
    # XML escaping alone does not protect item separators or MSBuild expressions.
    return escape("".join(f"%{ord(c):02X}" if c in "%$@();'?!*" else c for c in path.as_posix()))


def _project(game, language):
    # Project v1 has a fixed compiler contract. Project-relative globs and targets
    # cannot be imported verbatim from a different MSBuildProjectDirectory.
    sdk = "\n".join(f'    <Compile Include="$(NovaLanguageDir)/{name}" Link="Nova/{name}" />'
                    for name in managed_game._IDE)
    return f"""<Project>
  <PropertyGroup>
    <ImportDirectoryBuildProps>false</ImportDirectoryBuildProps>
    <ImportDirectoryBuildTargets>false</ImportDirectoryBuildTargets>
    <BaseIntermediateOutputPath>obj/</BaseIntermediateOutputPath>
    <BaseOutputPath>bin/</BaseOutputPath>
  </PropertyGroup>
  <Import Project="Sdk.props" Sdk="Microsoft.NET.Sdk" />
  <PropertyGroup>
    <TargetFramework>net10.0</TargetFramework>
    <AllowUnsafeBlocks>true</AllowUnsafeBlocks>
    <Nullable>enable</Nullable>
    <TreatWarningsAsErrors>true</TreatWarningsAsErrors>
    <EnableDefaultItems>false</EnableDefaultItems>
    <NovaLanguageDir>{_msbuild_path(language)}</NovaLanguageDir>
    <NovaScripts>{_msbuild_path(game.entry.parent)}</NovaScripts>
  </PropertyGroup>
  <ItemGroup>
    <Compile Include="$(NovaScripts)/**/*.cs" Link="Scripts/%(RecursiveDir)%(Filename)%(Extension)" />
{sdk}
  </ItemGroup>
  <Target Name="RequireGame" BeforeTargets="PrepareForBuild">
    <Error Condition="!Exists('$(NovaScripts)/{game.entry.name}')" Text="Missing game entry {game.entry.name}." />
  </Target>
  <Import Project="Sdk.targets" Sdk="Microsoft.NET.Sdk" />
</Project>
"""


def _workspace(game, cli, out, csproj, dotnet, debugger):
    inputs = []

    def prompt(key, description, default=None):
        item = dict(id=key, type="promptString", description=description)
        if default is not None:
            item["default"] = str(default)
        inputs.append(item)
        return "${input:" + key + "}"

    def nova(label, *args):
        return dict(label="Nova: " + label, type="process", command=sys.executable, problemMatcher=[],
                    args=["-I", "-B", "-S", "-X", "utf8", str(cli), *args])

    project = ["--project", str(game.root)]
    tasks = [
        nova("Inspect", "inspect", *project),
        dict(label="Nova: Check C#", type="process", command=str(dotnet), problemMatcher="$msCompile",
             args=["build", str(csproj), "--nologo"]),
    ]
    for profile in ("development", "shipping"):
        dest = prompt(profile, f"New {profile} output directory (use a new name for each build)", out / profile)
        task = nova("Build " + profile, "build", *project, "--profile", profile,
                    "--out", dest, "--dotnet", str(dotnet))
        task["group"] = dict(kind="build", isDefault=profile == "development")
        tasks.append(task)

    package = prompt("package", "Package directory from build (result.package)", out / "development/package")
    pin = prompt("receipt", "Receipt SHA-256 from build (result.receipt)")
    verified = ["--package", package, "--pin", pin]
    tasks.extend([nova("Verify package", "verify", *verified), nova("Run", "run", *verified)])
    adapter = str(debugger) if debugger else prompt("debugger", "Full path to netcoredbg.exe")
    entry = game.entry.relative_to(game.root).as_posix()
    point = prompt("breakpoint", "Development breakpoint (project-relative C# path:line)", entry + ":")
    tasks.append(nova("Debug breakpoint", "debug", *project, *verified, "--debugger", adapter, "--breakpoint", point))
    shipping = prompt("shippingPackage", "Shipping build package (result.package)", out / "shipping/package")
    player = prompt("player", "New directory for the exported player", out / "player")
    tasks.append(nova("Export player", "export", "--package", shipping, "--pin", pin, "--out", player))
    # Expose the editable sources, but keep the original .csproj outside the
    # workspace so IDE auto-restore also uses the isolated obj/ and bin/.
    return dict(folders=[dict(name=game.namespace + " IDE", path=str(csproj.parent)),
                         dict(name="Scripts", path=str(game.entry.parent))],
                tasks=dict(version="2.0.0", options=dict(cwd=str(out)), tasks=tasks, inputs=inputs))


def create_workspace(*, root: Path, project: Path, out: Path, dotnet: Path, debugger: Path | None = None) -> dict:
    """Publish both files at once. The caller verifies the installed SDK before dispatch."""
    game = managed_game.load_project(plain_path(project))
    root = plain_path(root)
    if root.is_relative_to(game.root) or game.root.is_relative_to(root):
        raise ValueError("Use independent SDK and project directories.")
    cli = root / "nova.py"
    language, _ = managed_game.language_root(root / "kit/sdk/language/share/NovaLanguage")
    for name in managed_game._IDE:
        managed_game._file(language / name)
    dotnet = plain_path(dotnet)
    if debugger is not None:
        debugger = plain_path(debugger)
    dest = _destination(plain_path(out, missing=True), game, root)
    for path in (cli, dotnet, debugger):
        if path is not None and not path.is_file():
            raise ValueError(f"Expected tool file: {path}")
    for path in (cli, dotnet, debugger, dest, game.root, sys.executable):
        if "${" in str(path):
            raise ValueError(f"VS Code variable syntax in path: {path}")

    csproj = dest / "ide" / game.csproj.name
    workspace = dest / game.csproj.with_suffix(".code-workspace").name
    data = _workspace(game, cli, dest, csproj, dotnet, debugger)
    dest.parent.mkdir(parents=True, exist_ok=True)
    with TemporaryDirectory(prefix=".nova-ide-", dir=dest.parent) as temp:
        ready = Path(temp) / "ready"
        (ready / "ide").mkdir(parents=True)
        (ready / "ide" / csproj.name).write_text(_project(game, language), encoding="utf-8")
        (ready / workspace.name).write_text(json.dumps(data, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
        if _destination(out, game, root) != dest or managed_game.load_project(project) != game:
            raise ValueError("Project or workspace path changed during generation.")
        ready.rename(dest)
    return dict(_describe(game), workspace=str(workspace), csproj=str(csproj), languageDir=str(language))
