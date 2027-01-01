"""Issue a relocatable managed runtime SDK from two pinned inputs and the current checkout."""
from __future__ import annotations

from pathlib import Path
import shutil
import sys
import tempfile


HERE = Path(__file__).absolute().parent
REPO = HERE.parents[2]
sys.path[:0] = [str(HERE), str(REPO)]
try:
    import runtime
    from sdk.packaging.authoring import package
    from tools.binding_generator import project_sdk
finally:
    del sys.path[:2]


INSTALLERS = {
    "NovaScene": "sdk/scene/install.py",
    "NovaUi": "sdk/presentation/ui/install.py",
    "NovaUiControls": "sdk/presentation/ui/install_controls.py",
    "NovaEffects": "sdk/presentation/vfx/install.py",
    "NovaComposition": "sdk/presentation/vfx/compose/install.py",
}


def _sources():
    files = {"runtime.py": HERE / "runtime.py", "README.md": HERE / "GUIDE.md"}
    for folder, installer in INSTALLERS.items():
        base = (REPO / installer).parent
        files.update({f"share/{folder}/{file}": base / file for file in runtime.PUBLIC[folder]})
    for path in files.values():
        package._check_path(path)
    return {key: runtime.digest(path) for key, path in files.items()}


def _install_public(work, stage):
    for name, script in INSTALLERS.items():
        prefix = stage if name in ("NovaScene", "NovaUi", "NovaUiControls") else work / name
        package._tool(script).install(prefix)
        if prefix != stage:
            (prefix / "share" / name).rename(stage / "share" / name)
    shutil.copyfile(HERE / "runtime.py", stage / "runtime.py")
    shutil.copyfile(HERE / "GUIDE.md", stage / "README.md")


def _compatible(old, new):
    # Keep the original SDK baseline. Only the scene runtime and the
    # preview store's read tracking may have changed since that release.
    for key in ("tools", "dotnet", "languageBuildId", "sourcePin", "schema"):
        runtime.require(old[key] == new[key], f"project SDK {key} mismatch")
    expected = dict(old["files"])
    for name in ("Nova.Scene.dll", "share/NovaAssets/SourceStore.cs"):
        runtime.require(name in expected and name in new["files"], f"project SDK missing {name}")
        expected[name] = new["files"][name]
    package._match("project SDK", new["files"], expected)


def install(sdk, sdk_pin, previous, project_pin, dotnet, out):
    runtime.check_pin(sdk_pin)
    runtime.check_pin(project_pin)
    sdk, previous = package._outside(sdk), package._outside(previous)
    dotnet = dotnet.resolve(strict=True)
    roots = REPO, sdk, previous, dotnet.parent
    dest = runtime.destination(package, out, *roots)
    old = project_sdk.verify(previous, project_pin)
    runtime.require(old["tools"] and old["sourcePin"] == sdk_pin, "expected matching project SDK with tools")
    public = _sources()
    dest.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=dest.parent) as temp:
        work = Path(temp)
        stage = work / "RuntimeSDK"
        _install_public(work, stage)
        new = project_sdk.install(sdk, dotnet, work / "current", pin=sdk_pin)
        _compatible(old, new)
        author = package.package(work / "current", new["installPin"], stage / "Authoring")
        # Inventory the child via its verified manifest. The issuer does not
        # import any tools from either SDK or from the generated installation.
        child, _ = package._manifest(stage / "Authoring/authoring.json", author["installPin"])
        files = {**public, "Authoring/authoring.json": author["installPin"]}
        files.update({"Authoring/" + key: value for key, value in child["files"].items()})
        doc = dict(schema=runtime.SCHEMA, sourcePin=sdk_pin, baselinePin=project_pin, files=files,
                   installPin=author["installPin"], projectPin=new["installPin"],
                   scenePin=new["files"]["Nova.Scene.dll"])
        manifest = stage / runtime.MANIFEST
        manifest.write_bytes(package._canonical(doc))
        result = runtime.verify(package, stage, runtime.digest(manifest))
        package._match("runtime sources", _sources(), public)
        project_sdk.verify(previous, project_pin)
        package._tool("tools/cli/install/sdk_manifest.py").verify(sdk, sdk_pin)
        runtime.require(runtime.destination(package, out, *roots) == dest, "destination changed")
        stage.rename(dest)
    return result


def run():
    parser = package.Parser(description=__doc__, allow_abbrev=False)
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--verify", type=Path, action=package.Once)
    mode.add_argument("--sdk", type=Path, action=package.Once)
    for name in ("pin", "sdk-pin", "project-pin", "project-sdk", "dotnet", "out"):
        parser.add_argument("--" + name, type=str if name.endswith("pin") else Path, action=package.Once)
    args = parser.parse_args()
    options = args.sdk_pin, args.project_sdk, args.project_pin, args.dotnet, args.out
    if args.verify:
        if not args.pin or any(value is not None for value in options):
            parser.error("use --verify <runtime SDK> --pin <runtime-sdk.json SHA-256>")
        return runtime.verify(package, args.verify, args.pin)
    if not all(options) or args.pin is not None:
        parser.error("use --sdk --sdk-pin --project-sdk --project-pin --dotnet --out together")
    return install(args.sdk, *options)


if __name__ == "__main__":
    raise SystemExit(runtime.cli(run))
