"""Use an installed Nova authoring kit. See README.md for the offline workflow."""
from __future__ import annotations

import argparse
from hashlib import sha256
import json
import os
from pathlib import Path
import re
import shutil
import stat
import subprocess
import sys
import tempfile


ROOT = Path(__file__).resolve().parent
SDK = ROOT / "ProjectSDK"
SCHEMA = "nova.scene.client.v1"
EDIT = ("inspect", "plan", "dry-run", "commit")


class Problem(ValueError):
    def __init__(self, code, reason):
        self.code = code
        super().__init__(str(reason))


class Parser(argparse.ArgumentParser):
    def error(self, message):
        raise Problem("invalid_arguments", message)


class Once(argparse.Action):
    def __call__(self, parser, args, value, option_string=None):
        if getattr(args, self.dest, None) is not None:
            parser.error(f"duplicate {option_string}")
        setattr(args, self.dest, value)


def arguments(argv):
    # The editor owns its full argument and validation contract.
    parser = Parser(description=__doc__, allow_abbrev=False)
    parser.add_argument("--install-pin", action=Once, help="expected SHA-256 of authoring.json")
    parser.add_argument("command", choices=("doctor", "open", *EDIT, "read", "export"))
    parser.add_argument("extra", nargs=argparse.REMAINDER)
    parsed = parser.parse_args(argv)
    if parsed.command in EDIT:
        return parsed
    options = Parser(prog=f"nova.py {parsed.command}", allow_abbrev=False)
    if parsed.command != "doctor":
        options.add_argument("--dotnet", required=True, type=Path, action=Once)
    if parsed.command == "read":
        options.add_argument("--session", required=True, type=Path, action=Once)
        options.add_argument("--pin", required=True, action=Once, help="pin returned by open or export")
        options.add_argument("--key", required=True, action=Once, help="qualified scene key")
    elif parsed.command in ("open", "export"):
        options.add_argument("--project", required=True, type=Path, action=Once)
        options.add_argument("--out", required=True, type=Path, action=Once, help="new directory")
    return options.parse_args(parsed.extra, namespace=parsed)


def _directory(path):
    info = path.lstat()
    if (not stat.S_ISDIR(info.st_mode) or
            getattr(info, "st_file_attributes", 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT):
        raise Problem("invalid_path", path)


def _inputs(session, profile):
    """Only the authored project is mutable. Do not traverse its asset tree on a read."""
    import project_types as types
    _directory(session)
    mutable = profile == "preview"
    branch = "project" if mutable else "delivery"
    # Confirmed edits leave a durable transaction journal beside project/.
    entries = set()
    for entry in session.iterdir():
        if mutable and re.fullmatch(r"\.nova-edit-[0-9a-f]{64}", entry.name):
            _directory(entry)
        else:
            entries.add(entry.name)
    if entries != {"session.json", "client", branch}:
        raise Problem("session_layout", session)
    _directory(session / "client")
    _directory(session / branch)
    if mutable:
        _directory(session / branch / "Types")
    return {
        "client": types._inventory(session / "client"),
        "code" if mutable else branch: types._inventory(session / branch / "Types" if mutable else session / branch),
    }


def _check_session(session, pin, install):
    path = session / "session.json"
    info = path.lstat()
    if (not stat.S_ISREG(info.st_mode) or
            getattr(info, "st_file_attributes", 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT):
        raise Problem("invalid_path", path)
    raw = path.read_bytes()
    if sha256(raw).hexdigest() != pin:
        raise Problem("session_pin_mismatch", path)
    record = json.loads(raw)
    if (record["schema"] != SCHEMA or record["profile"] not in ("preview", "pack")
            or record["installPin"] != install["installPin"]):
        raise Problem("session_mismatch", path)
    import project_types as types
    for group, actual in _inputs(session, record["profile"]).items():
        types._match(actual, record["files"].get(group),
                     "rebuild_required" if group == "code" else "session_file_mismatch")
    if (record["profile"] == "preview" and
            types._hash(session / "project/types.json") != record["digest"]):
        raise Problem("catalog_digest_mismatch", session / "project/types.json")
    return record


def _compile_client(work, exe, build, profile, client):
    import project_build as compiler
    compiler._version(work, exe, target=True)
    # Build only this template, with local framework packs and explicit references.
    config = work / "NuGet.Config"
    config.write_text("<configuration><packageSources><clear /></packageSources></configuration>",
                      encoding="utf-8")
    compiler._run(work, "client_build_failed", exe, "build", ROOT / "SceneClient/SceneClient.csproj",
                  "-c", "Release", "--artifacts-path", work / "obj", "--output", client,
                  "--disable-build-servers", "--configfile", config, "-m:1", "-v:q",
                  "-p:UseSharedCompilation=false", "-p:DebugSymbols=false", "-p:DebugType=none",
                  "-p:ImportDirectoryBuildProps=false", "-p:ImportDirectoryBuildTargets=false",
                  "-p:ImportDirectoryPackagesProps=false", "-p:NuGetAudit=false",
                  "-p:Profile=" + profile, "-p:TypeBin=" + str(build / "bin"))


def _destination(out, project, exe):
    if os.path.lexists(out):
        raise Problem("output_exists", out)
    resolved = out.resolve()
    if any(resolved.is_relative_to(parent) for parent in (ROOT, project, exe.parent)):
        raise Problem("output_overlap", out)
    for parent in resolved.parents:
        if any((parent / f).is_file() for f in ("session.json", "nova.project.json", "build.json", "authoring.json")):
            raise Problem("output_overlap", parent)
    return resolved


def create(args, install):
    import package
    import project_build as compiler
    import project_sdk
    import project_types as types
    source, exe = args.project.resolve(strict=True), args.dotnet.resolve(strict=True)
    if source.is_relative_to(ROOT):
        raise Problem("invalid_project", source)
    profile = "pack" if args.command == "export" else "preview"
    out = _destination(args.out, source, exe)
    out.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=out.parent) as temp:
        work = Path(temp)
        build = work / "compiled"
        stage = work / "stage"
        stage.mkdir()
        info = types.build(source, SDK, exe, build, profile, sdk_pin=install["projectPin"])
        client = stage / "client"
        _compile_client(work, exe, build, profile, client)
        flags = {"digest": info["digest"], "buildPin": info["pin"], "profile": profile,
                 "installPin": install["installPin"], "namespace": info["namespace"]}
        if profile == "pack":
            bundle = work / "bundle"
            receipt = project_sdk.deliver(build, info["pin"], bundle, install["projectPin"])
            (bundle / "delivery").rename(stage / "delivery")
            flags.update(contentRevision=receipt["contentRevision"], buildId=receipt["buildId"])
        else:
            shutil.copytree(build / "project", stage / "project", copy_function=shutil.copyfile)
        types.verify(build, info["pin"])
        compiled = json.loads((build / "build.json").read_bytes())
        (stage / "session.json").touch()
        files = _inputs(stage, profile)
        expected = {k: v for k, v in files["client"].items() if k in
                    ("SceneClient.dll", "SceneClient.deps.json", "SceneClient.runtimeconfig.json")}
        if len(expected) != 3:
            raise Problem("client_missing", client)
        for name in compiler.LIBS:
            expected[name + ".dll"] = compiled["files"]["bin/" + name + ".dll"]
        types._match(files["client"], expected, "client_mismatch")
        if profile == "preview":
            snapshot = {name[8:]: v for name, v in compiled["files"].items() if name.startswith("project/")}
            types._match(types._inventory(stage / "project"), snapshot, "source_changed")
        elif files["delivery"].get("catalog.json") != flags["contentRevision"]:
            raise Problem("delivery_changed", "catalog.json")
        payload = (json.dumps(dict(schema=SCHEMA, files=files, **flags),
                              sort_keys=True, separators=(",", ":")) + "\n").encode()
        (stage / "session.json").write_bytes(payload)
        pin = sha256(payload).hexdigest()
        _check_session(stage, pin, install)
        package.verify(ROOT, install["installPin"])
        types._match(types._inventory(source), compiled["project"], "source_changed")
        if os.path.lexists(out):
            raise Problem("output_exists", out)
        stage.rename(out)
    branch = "project" if profile == "preview" else "delivery"
    return dict(ok=True, session=str(out), pin=pin, **flags, **{branch: str(out / branch)})


def read(args, install):
    session = args.session.resolve(strict=True)
    record = _check_session(session, args.pin, install)
    command = [args.dotnet.resolve(strict=True), session / "client/SceneClient.dll", "--key", args.key]
    if record["profile"] == "preview":
        command.extend(("--project", session / "project"))
    else:
        command.extend(("--delivery", session / "delivery", "--pin", record["contentRevision"],
                        "--build-id", record["buildId"]))
    result = subprocess.run(command, cwd=session, capture_output=True, timeout=120)
    try:
        data = json.loads(result.stdout)
    except ValueError as exc:
        raise Problem("client_failed", result.stderr.decode("utf-8", "replace")) from exc
    if (not isinstance(data, dict) or result.returncode not in (0, 2) or
            data.get("ok") is not (result.returncode == 0)):
        raise Problem("client_failed", result.returncode)
    if data["ok"]:
        expected = dict(profile=record["profile"], key=args.key, catalog=record["digest"])
        if record["profile"] == "pack":
            expected["revision"] = record["contentRevision"]
        for field, value in expected.items():
            if data.get(field) != value:
                raise Problem("client_mismatch", field)
    _check_session(session, args.pin, install)
    return data


def main(argv):
    args = arguments(argv)
    sys.dont_write_bytecode = True
    sys.path.insert(0, str(ROOT))
    import package
    install = package.verify(ROOT, args.install_pin)
    if args.command == "doctor":
        return install
    if args.command in EDIT:
        # Keep stdin untouched so the plan and the commit see the same UTF-8 bytes.
        return subprocess.run([sys.executable, "-I", "-B", "-S", "-X", "utf8",
                               ROOT / "EditSDK/nova_edit.py", "--install-pin", install["editPin"],
                               args.command, *args.extra]).returncode
    sys.path[:0] = [str(SDK / "tools/binding_generator"), str(SDK / "tools/asset_baker")]
    return read(args, install) if args.command == "read" else create(args, install)


if __name__ == "__main__":
    try:
        result = main(sys.argv[1:])
        if isinstance(result, int):
            raise SystemExit(result)
    except (OSError, ValueError, TypeError, KeyError, AttributeError, ImportError, SyntaxError,
            RecursionError, ArithmeticError, subprocess.TimeoutExpired) as exc:
        error = dict(getattr(exc, "diagnostic", {}))
        error.setdefault("code", getattr(exc, "code", "invalid_input"))
        error.setdefault("reason", str(exc))
        for key in ("file", "path", "offset"):
            if hasattr(exc, key):
                error[key] = getattr(exc, key)
        result = dict(ok=False, error=error)
    print(json.dumps(result, ensure_ascii=True, default=str))
    raise SystemExit(0 if result["ok"] else 2)
