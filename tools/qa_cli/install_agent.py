"""Issue a standalone local Nova Agent CLI from a verified Authoring installation.

Use --authoring DIR --authoring-pin SHA256 --out NEW_DIR, or --verify DIR
--pin SHA256. This script also becomes the installed nova_agent.py launcher.
"""
import argparse
from hashlib import file_digest, sha256
import importlib.util
import json
import os
from pathlib import Path
import re
import runpy
import stat
import subprocess
import sys
from tempfile import TemporaryDirectory


ROOT = Path(__file__).absolute().parent
SCHEMA = "nova.agent.sdk.v1"
MANIFEST = "agent-sdk.json"
ENTRY = "nova_agent.py"
COMMAND = "tools/qa_cli/nova_agent.py"
QA = ("nova_agent", "agent_protocol", "agent_project", "agent_pick", "agent_edit", "agent_desktop", "agent_frames",
      "agent_outcome", "inspect_impact", "nova_observe", "observe_request")
SOURCE = {f"tools/qa_cli/{name}.py" for name in QA}
BAKER = ("__init__", "asset_identity", "asset_impact", "atlas", "edit_transaction",
         "placement_edit", "placement_patch", "ref_delivery", "registry", "scene_edits",
         "source_index", "source_json", "state_edit", "structured_asset", "structured_graph",
         "windows_commit")
EDITOR = {"tools/asset_baker/nova_edit.py", "tools/binding_generator/type_catalog.py",
          *(f"tools/asset_baker/nova_baker/{name}.py" for name in BAKER)}
FILES = SOURCE | EDITOR | {ENTRY, "README.md"}
MARKERS = (MANIFEST, "authoring.json", "edit-sdk.json", "project-sdk.json",
           "runtime-sdk.json", "nova.project.json", "build.json", "session.json")


def _check(ok, message):
    if not ok:
        raise ValueError(message)


def _digest(value):
    return type(value) is str and re.fullmatch("[0-9a-f]{64}", value) and value != "0" * 64


def _canonical(value):
    return json.dumps(value, sort_keys=True, separators=(",", ":"), allow_nan=False).encode() + b"\n"


def _local(path):
    root = Path(os.path.abspath(path))
    _check(not root.drive.startswith(("\\", "/")), "expected a local directory")
    for parent in reversed(root.parents):
        if not os.path.lexists(parent):
            break
        _regular(parent, folder=True)
    return root


def _regular(path, *, folder=False):
    info = path.lstat()
    _check(not getattr(info, "st_file_attributes", 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT,
           f"{path}: reparse point")
    if folder:
        _check(stat.S_ISDIR(info.st_mode), f"{path}: expected a directory")
    else:
        _check(stat.S_ISREG(info.st_mode) and info.st_nlink == 1 and info.st_size,
               f"{path}: expected a nonempty file with one link")


def verify(root, pin=None, *, authoring_pin=None):
    """Use only the launcher inventory for path lookup, before loading any tools."""
    root = _local(root)
    paths = {root / name for name in FILES | {MANIFEST}}
    folders = {root / parent for name in FILES for parent in Path(name).parents}
    for folder in sorted(folders, key=lambda p: len(p.parts)):
        _regular(folder, folder=True)
        expected = {p.name for p in paths | folders if p.parent == folder}
        difference = set(os.listdir(folder)) ^ expected
        _check(not difference, f"{folder}: missing or unexpected entries {sorted(difference)}")
    for path in paths:
        _regular(path)
    with (root / MANIFEST).open("rb") as stream:
        raw = stream.read(65537)
    _check(len(raw) <= 65536, "oversized agent manifest")
    actual = sha256(raw).hexdigest()
    _check(pin is None or pin == actual, "agent install pin mismatch")
    doc = json.loads(raw.decode("utf-8"))
    _check(type(doc) is dict and doc.keys() == {"schema", "files", "authoringPin", "editPin"}
           and doc["schema"] == SCHEMA and _canonical(doc) == raw, "invalid agent manifest")
    _check(_digest(doc["authoringPin"]) and _digest(doc["editPin"])
           and authoring_pin in (None, doc["authoringPin"]), "authoring pin mismatch")
    files = doc["files"]
    _check(type(files) is dict and files.keys() == FILES, "wrong agent file set")
    for name in sorted(FILES):
        with (root / name).open("rb") as stream:
            _check(file_digest(stream, "sha256").hexdigest() == files[name], f"{name}: SHA-256 mismatch")
    return dict(schema=SCHEMA, installPin=actual, authoringPin=doc["authoringPin"],
                editPin=doc["editPin"], fileCount=len(paths))


def _sources(repo, authoring, verified):
    # The approved Authoring tree is read as data. Only the producer's own
    # verifier is imported, never Python code from a supplied installation.
    files = {}
    for name in sorted(SOURCE | EDITOR):
        original = repo / name
        _regular(original)
        if name in EDITOR:
            raw = (authoring / "EditSDK" / name).read_bytes()
            _check(raw == original.read_bytes(), f"{name}: incompatible EditSDK")
        else:
            raw = original.read_bytes()
        files[name] = raw
    files[ENTRY] = Path(__file__).read_bytes()
    files["README.md"] = b"\n\n".join((repo / "tests/play/session" / part / "README.md").read_bytes()
                                    for part in ("cli", "application"))
    return dict(schema=SCHEMA, authoringPin=verified["installPin"], editPin=verified["editPin"],
                files={key: sha256(value).hexdigest() for key, value in files.items()}), files


def install(authoring, authoring_pin, out):
    repo = ROOT.parents[1]
    source, dest = _local(authoring), _local(out)
    _check(_digest(authoring_pin), "expected --authoring-pin from the trusted release")
    _check(not os.path.lexists(dest) and not dest.is_relative_to(repo)
           and not dest.is_relative_to(source), "expected a new directory outside the repository and SDK")
    for parent in dest.parents:
        _check(not any(os.path.lexists(parent / name) for name in MARKERS),
               f"destination overlaps project or installation at {parent}")
    spec = importlib.util.spec_from_file_location("nova_authoring_package", repo / "sdk/packaging/authoring/package.py")
    package = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(package)
    checked = package.verify(source, authoring_pin)
    doc, files = _sources(repo, source, checked)
    dest.parent.mkdir(parents=True, exist_ok=True)
    with TemporaryDirectory(dir=dest.parent) as temp:
        stage = Path(temp) / "agent"
        for name, raw in files.items():
            if name.endswith(".py"):
                compile(raw, name, "exec", dont_inherit=True)
            path = stage / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(raw)
        manifest = _canonical(doc)
        (stage / MANIFEST).write_bytes(manifest)
        result = verify(stage, sha256(manifest).hexdigest(), authoring_pin=authoring_pin)
        check = subprocess.run([sys.executable, "-I", "-B", "-S", "-X", "utf8", stage / ENTRY,
                                "--install-pin", result["installPin"], "doctor"],
                               capture_output=True, cwd=temp, timeout=30)
        _check(check.returncode == 0 and json.loads(check.stdout) == dict(result, ok=True),
               f"agent startup failed: {check.stdout!r} {check.stderr!r}")
        _check(package.verify(source, authoring_pin) == checked and _sources(repo, source, checked)[0] == doc,
               "installation inputs changed")
        verify(stage, result["installPin"])
        _check(not os.path.lexists(dest), "destination appeared during installation")
        stage.rename(dest)
    return result


def _launch(argv):
    pin = None
    if argv[:1] == ["--install-pin"]:
        _check(len(argv) >= 2, "missing agent install pin")
        pin, argv = argv[1], argv[2:]
    if argv[:1] == ["doctor"]:
        if len(argv) == 3 and argv[1] == "--pin" and pin is None:
            pin, argv = argv[2], argv[:1]
        _check(argv == ["doctor"], "expected doctor [--pin SHA256]")
    checked = verify(ROOT, pin)
    command = runpy.run_path(str(ROOT / COMMAND))
    if argv[:1] == ["doctor"]:
        for module in QA[1:]:
            importlib.import_module(module)
        print(json.dumps(dict(checked, ok=True), sort_keys=True))
        return 0
    return command["main"](argv, installation=checked)


def main():
    sys.dont_write_bytecode = True
    try:
        if Path(__file__).name == ENTRY:
            return _launch(sys.argv[1:])
        parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
        group = parser.add_mutually_exclusive_group(required=True)
        group.add_argument("--authoring", type=Path)
        group.add_argument("--verify", type=Path)
        parser.add_argument("--authoring-pin")
        parser.add_argument("--out", type=Path)
        parser.add_argument("--pin")
        args = parser.parse_args()
        if args.verify:
            _check(args.out is None, "--out is only valid for installation")
            result = verify(args.verify, args.pin, authoring_pin=args.authoring_pin)
        else:
            _check(args.out and args.pin is None, "expected --out and --authoring-pin")
            result = install(args.authoring, args.authoring_pin, args.out)
        print(json.dumps(dict(result, ok=True), sort_keys=True))
        return 0
    except (ValueError, OSError, ImportError, SyntaxError, RecursionError, subprocess.TimeoutExpired) as error:
        print(json.dumps(dict(ok=False, error=dict(code="invalid_agent_sdk", message=str(error)))))
        return 2


if __name__ == "__main__":
    raise SystemExit(main())
