"""Assemble a Nova authoring kit or verify a relocated installation as data only."""
from __future__ import annotations

import argparse
from hashlib import file_digest, sha256
import importlib.util
import json
import os
from pathlib import Path
import shutil
import stat
import subprocess
import sys
import tempfile


HERE = Path(__file__).absolute().parent
REPO = HERE.parent.parent.parent
SCHEMA = "nova.authoring.sdk.v1"
MANIFEST = "authoring.json"
PROJECT = "ProjectSDK"
EDITOR = "EditSDK"
FACTORY = "tools/binding_generator/factory_bindings.py"
PROJECT_TOOLS = (FACTORY, "tools/binding_generator/project_types.py", "tools/binding_generator/project_build.py",
                 "tools/binding_generator/managed/ExportDeclarations.cs")
CLIENT = ("SceneClient/ProjectScene.cs", "SceneClient/Program.cs", "SceneClient/SceneClient.csproj")
SOURCES = {"nova.py": "nova.py", "package.py": "package.py", "README.md": "GUIDE.md",
           **{name: name for name in CLIENT}}
MARKERS = (MANIFEST, "project-sdk.json", "edit-sdk.json", "sdk.json", "nova.project.json",
           "build.json", "receipt.json", "session.json")


def _check_path(path, directory=False):
    info = path.lstat()
    if stat.S_ISLNK(info.st_mode) or getattr(info, "st_file_attributes", 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT:
        raise ValueError(f"{path}: linked path or reparse point")
    folder = stat.S_ISDIR(info.st_mode)
    if directory is not None and folder != directory:
        raise ValueError(f"{path}: expected a {'directory' if directory else 'file'}")
    if not folder and (not stat.S_ISREG(info.st_mode) or info.st_nlink != 1 or not info.st_size):
        raise ValueError(f"{path}: expected a nonempty, single-link file")
    return folder


def _outside(path):
    # Check before resolving any links or creating destination directories.
    path = Path(os.path.abspath(path))
    for parent in reversed(path.parents):
        if not os.path.lexists(parent):
            break
        _check_path(parent, directory=True)
        if any(os.path.lexists(parent / name) for name in MARKERS):
            raise ValueError(f"{path}: overlaps a project, installation or build at {parent}")
    return path


def _check_tree(root, expected):
    """Hash actual directory entries. No manifest string is used as a filesystem path."""
    _check_path(root, directory=True)
    files = {}
    empty = []
    pending = [root]
    while pending:
        folder = pending.pop()
        seen = set()
        for path in sorted(folder.iterdir()):
            key = path.name.casefold()
            if key in seen or key in {"nova.project.json", "session.json", "build.json", "receipt.json"}:
                raise ValueError(f"{path}: ambiguous name or project input")
            seen.add(key)
            if _check_path(path, directory=None):
                pending.append(path)
            else:
                with path.open("rb") as stream:
                    files[path.relative_to(root).as_posix()] = file_digest(stream, "sha256").hexdigest()
        if not seen:
            empty.append(folder)
    # If the last entry in a folder was removed, name the missing file first.
    _match(root, files, expected)
    if empty:
        raise ValueError(f"{empty[0]}: unexpected empty directory")
    return files


def _canonical(value):
    return json.dumps(value, sort_keys=True, separators=(",", ":"), allow_nan=False).encode() + b"\n"


def _manifest(path, pin):
    data = path.read_bytes()
    digest = sha256(data).hexdigest()
    if pin is not None and digest != pin:
        raise ValueError(f"{path}: SHA-256 pin mismatch")
    try:
        doc = json.loads(data.decode("utf-8"))
        if not isinstance(doc, dict) or _canonical(doc) != data:
            raise ValueError("expected a canonical manifest")
    except (ValueError, RecursionError) as error:
        raise ValueError(f"{path}: {error}") from error
    return doc, digest


def _match(path, actual, expected):
    if not isinstance(expected, dict):
        raise ValueError(f"{path}: missing file inventory")
    for name in sorted(actual.keys() | expected.keys()):
        if name not in actual or name not in expected:
            raise ValueError(f"{path}: missing or unexpected file {name}")
        if actual[name] != expected[name]:
            raise ValueError(f"{path}: SHA-256 mismatch for {name}")


def _child(root, inventory, name, schema, pin):
    files = {key.split("/", 1)[1]: value for key, value in inventory.items() if key.startswith(root.name + "/")}
    digest = files.pop(name, None)
    if digest is None or digest != pin:
        raise ValueError(f"{root / name}: missing or mismatched child manifest")
    doc, _ = _manifest(root / name, digest)
    fields = {"schema", "files"}
    if root.name == PROJECT:
        fields.update(("dotnet", "tools", "sourcePin", "languageBuildId"))
    if doc.keys() != fields or doc["schema"] != schema or (root.name == PROJECT and doc["tools"] is not True):
        raise ValueError(f"{root / name}: expected {schema} with tools")
    _match(root / name, files, doc.get("files"))
    return files


def _shared(project, editor):
    shared = project.keys() & editor.keys()
    if "tools/binding_generator/type_catalog.py" not in shared:
        raise ValueError("missing shared type_catalog.py")
    for name in sorted(shared):
        if project[name] != editor[name]:
            raise ValueError(f"{name}: ProjectSDK and EditSDK differ")


def verify(root: Path, pin: str | None = None) -> dict:
    """Check the entire tree without importing either child SDK. Supply a pin for release identity."""
    root = _outside(root)
    _check_path(root, directory=True)
    _check_path(root / MANIFEST)
    doc, digest = _manifest(root / MANIFEST, pin)
    if doc.keys() != {"schema", "projectPin", "editPin", "factoryPin", "files"} or doc["schema"] != SCHEMA:
        raise ValueError(f"{root / MANIFEST}: unsupported authoring kit")
    if not isinstance(doc["files"], dict) or MANIFEST in doc["files"]:
        raise ValueError(f"{root / MANIFEST}: invalid inventory")
    files = _check_tree(root, {**doc["files"], MANIFEST: digest})
    del files[MANIFEST]
    own = {name for name in files if not name.startswith((PROJECT + "/", EDITOR + "/"))}
    if own != SOURCES.keys():
        raise ValueError(f"{root}: missing or unexpected files {sorted(own ^ SOURCES.keys())}")
    project = _child(root / PROJECT, files, "project-sdk.json", "nova.project.sdk.v1", doc["projectPin"])
    editor = _child(root / EDITOR, files, "edit-sdk.json", "nova.edit.sdk.v1", doc["editPin"])
    if FACTORY not in project or doc["factoryPin"] != project[FACTORY]:
        raise ValueError(f"{FACTORY}: SceneClient factory pin mismatch")
    _shared(project, editor)
    return dict(ok=True, schema=SCHEMA, installPin=digest, projectPin=doc["projectPin"],
                editPin=doc["editPin"], fileCount=len(files) + 1)


def _tool(relative):
    # Only the producer uses the source checkout. Never import from the input SDK.
    path = REPO / relative
    _check_path(path)
    spec = importlib.util.spec_from_file_location(path.stem, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def _destination(out, sdk):
    dest = _outside(out)
    if os.path.lexists(dest) or dest.is_relative_to(REPO) or dest.is_relative_to(sdk):
        raise ValueError(f"{out}: expected a new directory outside the repository and SDK")
    return dest


def _sources(project_files):
    # A pinned older SDK can lack the generated getters or the component
    # multiplicity check. Compare with the checkout only when issuing a kit.
    for name in PROJECT_TOOLS:
        path = REPO / name
        _check_path(path)
        if sha256(path.read_bytes()).hexdigest() != project_files.get(name):
            raise ValueError(f"{name}: ProjectSDK does not match this authoring revision")
    _check_path(HERE, directory=True)
    _check_path(HERE / "SceneClient", directory=True)
    files = {}
    for name, source in SOURCES.items():
        path = HERE / source
        _check_path(path)
        data = path.read_bytes()
        if name.endswith(".py"):
            compile(data, str(path), "exec", dont_inherit=True)
        files[name] = data
    return files


def package(sdk: Path, sdk_pin: str, out: Path) -> dict:
    if HERE != REPO / "sdk/packaging/authoring" or os.path.lexists(HERE / MANIFEST):
        raise ValueError("assemble a new kit from the source checkout")
    _outside(HERE)
    sdk = _outside(sdk)
    dest = _destination(out, sdk)
    project_sdk = _tool("tools/binding_generator/project_sdk.py")
    edit_sdk = _tool("tools/asset_baker/edit_sdk.py")
    project = project_sdk.verify(sdk, sdk_pin)
    if not project["tools"]:
        raise ValueError(f"{sdk}: ProjectSDK with tools required")
    project_files = {**project["files"], project_sdk.MANIFEST: project["installPin"]}
    _check_tree(sdk, project_files)
    sources = _sources(project_files)
    dest.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=dest.parent) as temp:
        stage = Path(temp) / "kit"
        stage.mkdir()
        for name, data in sources.items():
            target = stage / name
            target.parent.mkdir(parents=True, exist_ok=True)
            target.write_bytes(data)
        for name in project_files:
            target = stage / PROJECT / name
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(sdk / name, target)
        editor = edit_sdk.install(stage / EDITOR)
        _shared(project["files"], editor["files"])
        editor_files = {**editor["files"], edit_sdk.MANIFEST: editor["installPin"]}
        files = {name: sha256(data).hexdigest() for name, data in sources.items()}
        files.update({f"{PROJECT}/{name}": digest for name, digest in project_files.items()})
        files.update({f"{EDITOR}/{name}": digest for name, digest in editor_files.items()})
        data = _canonical(dict(schema=SCHEMA, projectPin=sdk_pin, editPin=editor["installPin"],
                               factoryPin=project_files[FACTORY], files=files))
        (stage / MANIFEST).write_bytes(data)
        result = verify(stage, sha256(data).hexdigest())
        if sources != _sources(project_files):
            raise ValueError("authoring sources changed during installation")
        _check_tree(sdk, project_files)
        if _destination(out, sdk) != dest:
            raise ValueError(f"{out}: destination changed during installation")
        stage.rename(dest)
    return result


class Parser(argparse.ArgumentParser):
    def error(self, message):
        raise ValueError(message)


class Once(argparse.Action):
    def __call__(self, parser, args, value, option_string=None):
        if getattr(args, self.dest, None) is not None:
            parser.error(f"duplicate {option_string}")
        setattr(args, self.dest, value)


def main(argv=None):
    sys.dont_write_bytecode = True
    parser = Parser(description=__doc__, allow_abbrev=False)
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--sdk", type=Path, action=Once, help="frozen project SDK including tools")
    mode.add_argument("--verify", type=Path, action=Once, help="check an installed authoring kit")
    parser.add_argument("--sdk-pin", action=Once, help="required SHA-256 of project-sdk.json for --sdk")
    parser.add_argument("--out", type=Path, action=Once, help="new destination for --sdk")
    parser.add_argument("--pin", action=Once, help="expected SHA-256 of authoring.json for --verify")
    try:
        args = parser.parse_args(argv)
        if args.verify:
            if args.sdk_pin is not None or args.out:
                parser.error("use --verify <kit> [--pin <SHA-256>]")
            result = verify(args.verify, args.pin)
        else:
            if not args.sdk_pin or not args.out or args.pin is not None:
                parser.error("use --sdk <project SDK> --sdk-pin <SHA-256> --out <new directory>")
            result = package(args.sdk, args.sdk_pin, args.out)
    except (OSError, ValueError, ImportError, SyntaxError, subprocess.SubprocessError) as error:
        print(json.dumps(dict(ok=False, error=dict(code="invalid_authoring_sdk", reason=str(error)))))
        return 2
    print(json.dumps(result, sort_keys=True))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
