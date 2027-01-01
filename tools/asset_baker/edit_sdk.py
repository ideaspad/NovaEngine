"""Install or independently verify the relocatable Nova asset editor (Python 3.11+)."""
from __future__ import annotations

import argparse
from hashlib import file_digest, sha256
import json
import os
from pathlib import Path
import runpy
import stat
import subprocess
import sys
import tempfile


MANIFEST = "edit-sdk.json"
SCHEMA = "nova.edit.sdk.v1"
ENTRY = "nova_edit.py"
COMMAND = "tools/asset_baker/nova_edit.py"
# The public launcher is this file. Keep the command's original depth: transaction
# code derives its protected installation root from the module location.
BAKER = (
    "__init__", "asset_identity", "asset_impact", "atlas", "edit_transaction",
    "placement_edit", "placement_patch", "ref_delivery", "registry", "scene_edits",
    "source_index", "source_json", "state_edit", "structured_asset", "structured_graph",
    "windows_commit",
)
SOURCES = {
    ENTRY: "tools/asset_baker/edit_sdk.py",
    COMMAND: COMMAND,
    "tools/binding_generator/type_catalog.py": "tools/binding_generator/type_catalog.py",
}
for module in BAKER:
    name = f"tools/asset_baker/nova_baker/{module}.py"
    SOURCES[name] = name


def _check_path(path: Path, *, directory: bool):
    info = path.lstat()
    if (stat.S_ISLNK(info.st_mode)
            or getattr(info, "st_file_attributes", 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT):
        raise ValueError(f"{path}: linked path")
    if directory:
        if not stat.S_ISDIR(info.st_mode):
            raise ValueError(f"{path}: expected a directory")
    elif not stat.S_ISREG(info.st_mode) or info.st_nlink != 1 or not info.st_size:
        raise ValueError(f"{path}: expected a nonempty regular file with one link")


def _manifest(files):
    return json.dumps(dict(schema=SCHEMA, files=files), sort_keys=True, separators=(",", ":")).encode() + b"\n"


def verify(sdk: Path, pin: str | None = None) -> dict:
    """Check a kit as data only. Neither paths nor code are loaded from its manifest."""
    root = sdk.absolute()
    directories = {root}
    for name in SOURCES:
        directories.update(root / parent for parent in Path(name).parents)
    for parent in reversed(root.parents):
        _check_path(parent, directory=True)
    expected = {root / name for name in (*SOURCES, MANIFEST)} | directories
    for folder in sorted(directories, key=lambda p: len(p.parts)):
        _check_path(folder, directory=True)
        allowed = {p.name for p in expected if p.parent == folder}
        difference = set(os.listdir(folder)) ^ allowed
        if difference:
            raise ValueError(f"{folder}: missing or unexpected entries {sorted(difference)}")
    for name in (*SOURCES, MANIFEST):
        _check_path(root / name, directory=False)
    files = {}
    for name in SOURCES:
        with (root / name).open("rb") as stream:
            files[name] = file_digest(stream, "sha256").hexdigest()
    data = _manifest(files)
    with (root / MANIFEST).open("rb") as stream:
        actual = stream.read(len(data) + 1)
    if data != actual:
        raise ValueError(f"{MANIFEST}: manifest or file SHA-256 mismatch")
    digest = sha256(data).hexdigest()
    if pin is not None and digest != pin:
        raise ValueError(f"{MANIFEST}: SHA-256 pin mismatch")
    return dict(schema=SCHEMA, files=files, installPin=digest)


def _read_sources(repo):
    files = {}
    for target, name in SOURCES.items():
        path = repo / name
        for parent in reversed(Path(name).parents):
            _check_path(repo / parent, directory=True)
        _check_path(path, directory=False)
        files[target] = path.read_bytes()
    return files


def install(out: Path) -> dict:
    repo = Path(__file__).resolve().parents[2]
    # Normalize ".." before checking parent markers, without resolving links.
    dest = Path(os.path.abspath(out))
    if os.path.lexists(dest) or dest.resolve().is_relative_to(repo):
        raise ValueError(f"{dest}: expected a new directory outside the repository")
    for parent in reversed(dest.parents):
        if not os.path.lexists(parent):
            break
        _check_path(parent, directory=True)
        for marker in (MANIFEST, "project-sdk.json", "sdk.json", "nova.project.json", "build.json"):
            if os.path.lexists(parent / marker):
                raise ValueError(f"{dest}: overlaps a project, SDK or build at {parent}")
    files = _read_sources(repo)
    dest.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=dest.parent) as temp:
        stage = Path(temp) / "stage"
        for name, data in files.items():
            compile(data, name, "exec", dont_inherit=True)
            target = stage / name
            target.parent.mkdir(parents=True, exist_ok=True)
            target.write_bytes(data)
        hashes = {name: sha256(data).hexdigest() for name, data in files.items()}
        manifest = _manifest(hashes)
        (stage / MANIFEST).write_bytes(manifest)
        # Import the real command from the staged tree with no checkout, cwd
        # or site-packages on sys.path. Never publish an incomplete tool.
        check = subprocess.run([sys.executable, "-I", "-B", "-S", "-X", "utf8", stage / ENTRY, "--help"],
                               cwd=stage, capture_output=True, timeout=30)
        if check.returncode:
            raise ValueError(f"editor startup failed: {check.stderr.decode('utf-8', 'replace')}")
        result = verify(stage, sha256(manifest).hexdigest())
        if _read_sources(repo) != files:
            raise ValueError("editor sources changed during installation")
        if os.path.lexists(dest):
            raise FileExistsError(dest)
        stage.rename(dest)
        return result


def _launch(argv):
    root = Path(__file__).absolute().parent
    if argv[:1] == ["doctor"]:
        parser = argparse.ArgumentParser(description="Check this installation.", allow_abbrev=False)
        parser.add_argument("--pin")
        return verify(root, parser.parse_args(argv[1:]).pin)
    pin = None
    if argv[:1] == ["--install-pin"]:
        if len(argv) < 2:
            raise ValueError("missing --install-pin value")
        pin, argv = argv[1], argv[2:]
    verify(root, pin)
    sys.argv[1:] = argv
    runpy.run_path(str(root / COMMAND), run_name="__main__")


def main():
    sys.dont_write_bytecode = True
    try:
        if Path(__file__).name.casefold() == ENTRY:
            result = _launch(sys.argv[1:])
        else:
            parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
            mode = parser.add_mutually_exclusive_group(required=True)
            mode.add_argument("--out", type=Path)
            mode.add_argument("--verify", type=Path)
            parser.add_argument("--pin", help="expected SHA-256 of edit-sdk.json for --verify")
            args = parser.parse_args()
            if args.out and args.pin is not None:
                parser.error("--pin requires --verify")
            result = install(args.out) if args.out else verify(args.verify, args.pin)
        if result is not None:
            print(json.dumps(result, sort_keys=True))
    except (OSError, ValueError, SyntaxError, subprocess.TimeoutExpired) as error:
        print(json.dumps(dict(ok=False, error=dict(code="invalid_edit_sdk", reason=str(error)))))
        return 2
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
