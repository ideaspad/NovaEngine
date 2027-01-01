"""Describe one desktop application, without executing code from its source tree."""
from __future__ import annotations

import argparse
from hashlib import file_digest, sha256
import json
import ntpath
from pathlib import Path, PureWindowsPath
import re
import stat
import subprocess
import sys


HERE = Path(__file__).resolve().parent
DEFAULT_SDK = HERE.parent / "NovaSDK"
APP = "Application"
DECLARATION = "application.json"
SOURCE = "nova.project.json"
BUILD = "Business.csproj"
DEFAULT_PERMISSIONS = dict(read=True, drive=False, writeSource=False, build=False, publish=False)


def _check(condition, message):
    if not condition:
        raise ValueError(message)


def _plain(path: Path, *, directory=False):
    info = path.lstat()
    _check(not getattr(info, "st_file_attributes", 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT,
           f"linked input: {path}")
    allowed = stat.S_ISDIR(info.st_mode) if directory else stat.S_ISREG(info.st_mode) and info.st_nlink == 1
    _check(allowed, f"expected independent {'directory' if directory else 'file'}: {path}")


def _reserved(name):
    if hasattr(ntpath, "isreserved"):
        return ntpath.isreserved(name)
    return PureWindowsPath(name).is_reserved()


def _members(path):
    """Inspect the names themselves, including spelling on case-insensitive volumes."""
    _plain(path, directory=True)
    names = set()
    for item in path.iterdir():
        name = item.name
        _check(re.fullmatch(r"[\w.+ -]+", name) and not name.endswith((" ", "."))
               and not _reserved(name), f"ambiguous name: {item}")
        _check(name.casefold() not in names, f"case collision: {item}")
        names.add(name.casefold())
        yield item


def _collect(path, extension):
    files = []
    for item in _members(path):
        if stat.S_ISDIR(item.lstat().st_mode):
            _check(not item.name.casefold().endswith(extension), f"ambiguous directory: {item}")
            files.extend(_collect(item, extension))
        else:
            _plain(item)
            _check(item.suffix == extension, f"unexpected input: {item}")
            files.append(item)
    return files


def _unique(pairs):
    data = {}
    for key, value in pairs:
        _check(key not in data, f"duplicate JSON field: {key}")
        data[key] = value
    return data


def _read(path):
    _plain(path)
    value = json.loads(path.read_text("utf-8"), object_pairs_hook=_unique)
    _check(isinstance(value, dict), f"expected object: {path}")
    return value


def _original(project, sdk):
    """Keep the installed managed project reader as the authority for the original declaration."""
    command = Path(sdk).absolute() / "tools/project_builder/nova_game.py"
    _plain(command)
    result = subprocess.run([sys.executable, "-I", "-B", "-S", "-X", "utf8", command, "inspect",
                             "--project", project], cwd=command.parent, capture_output=True, timeout=90)
    _check(result.returncode == 0, "managed project check failed: " +
           (result.stdout or result.stderr).decode("utf-8", "replace").strip())
    answer = json.loads(result.stdout)
    _check(answer["ok"] is True and answer["stage"] == "inspect", "unexpected managed project receipt")
    return answer["result"]


def _application(path, original):
    app = _read(path)
    required = dict(format="nova.application.v1", namespace=original["namespace"],
                    name=Path(original["project"]).stem, module="Game.Business.dll",
                    entry="Project.Game", project=BUILD, content="Project")
    fields = {"title", "width", "height", "business", "startup", "permissions", "sourceRoots"}
    _check(app.keys() == required.keys() | fields, f"missing or unknown fields: {path}")
    for field, value in required.items():
        _check(app[field] == value, f"{path}: wrong {field}")
    _check(re.fullmatch(r"[A-Za-z][A-Za-z0-9_-]{0,63}", app["name"]), "invalid application name")
    # The host uses the namespace as a per-user directory and the title as UTF-16.
    _check(re.fullmatch(r"[a-z][a-z0-9_-]{0,127}", app["namespace"])
           and not _reserved(app["namespace"]), "invalid application namespace")
    title = app["title"]
    _check(isinstance(title, str) and title.strip() and title.isprintable()
           and len(title.encode("utf-16-le")) <= 160 * 2,
           "invalid application title")
    _check(isinstance(app["business"], str) and re.fullmatch(r"[A-Za-z0-9][A-Za-z0-9._-]{0,63}", app["business"]),
           "invalid business version")
    width, height = app["width"], app["height"]
    _check(all(type(n) is int and 0 < n <= 8192 for n in (width, height)) and width * height <= 1 << 24
           and (width > height if original["orientation"] == "landscape" else width < height),
           "invalid design dimensions or orientation")
    grants = app["permissions"]
    _check(grants == DEFAULT_PERMISSIONS and all(type(value) is bool for value in grants.values()),
           "application permissions must default to read-only")
    return app


def _project(path, app):
    names = {item.name for item in _members(path)}
    _check(names == {"Types", "Assets", SOURCE, "assets.ids.json"}, f"incorrect authoring inputs: {path}")
    project = _read(path / SOURCE)
    startup = app["startup"]
    _check(project.get("namespace") == app["namespace"] and isinstance(startup, str)
           and re.fullmatch(app["namespace"] + r":[a-z0-9_-]+(?:/[a-z0-9_-]+)*", startup)
           and isinstance(project.get("groups"), dict) and project["groups"].get("startup") == [startup],
           "authoring namespace or startup mismatch")
    _check(project.get("assetRoots") == ["Assets"] and project.get("identityFiles") == ["assets.ids.json"],
           "authoring root mismatch")
    assets = _collect(path / "Assets", ".json")
    declarations = _collect(path / "Types", ".cs")
    _check(assets and declarations, "missing assets or type declarations")
    return [*assets, *declarations, path / SOURCE, path / "assets.ids.json"]


def _fingerprint(root, inputs):
    files = {}
    for path in sorted(inputs):
        _plain(path)
        with path.open("rb") as stream:
            files[path.relative_to(root).as_posix()] = file_digest(stream, "sha256").hexdigest()
    return files


def inspect_project(project, *, nova_sdk=DEFAULT_SDK):
    """Return relative, portable build inputs. Check this result again on the staged copy."""
    root = Path(project).absolute()
    try:
        old = _original(root, nova_sdk)
        manifest = _read(root / SOURCE)
        _check(APP in {item.name for item in root.iterdir()}, f"missing {APP}/")
        base = root / APP
        names = {item.name for item in _members(base)}
        _check({DECLARATION, BUILD, "Project"} <= names, "missing application inputs")
        if "README.md" in names:
            _plain(base / "README.md")
        app = _application(base / DECLARATION, old)
        modules = app["sourceRoots"]
        _check(isinstance(modules, list) and modules and all(isinstance(name, str)
               and re.fullmatch(r"[\w -]+", name) and name.casefold() not in {"project", "obj", "bin"}
               for name in modules) and len(modules) == len(set(modules)), "invalid sourceRoots")
        _check(names - {"README.md"} == {DECLARATION, BUILD, "Project", *modules},
               "unexpected application inputs or missing source directory")
        _plain(base / BUILD)
        _check((base / BUILD).read_text("utf-8") == (HERE / BUILD).read_text("utf-8"),
               f"{BUILD}: use the installed SDK compile declaration")
        game = []
        for name in modules:
            scripts = _collect(base / name, ".cs")
            _check(scripts, f"empty source directory: {name}")
            game.extend(scripts)
        sources = sorted(old["sources"] + [path.relative_to(root).as_posix() for path in game])
        textures = old["textures"]
        art = [root / "Assets" / theme / f"{slot}.png" for theme in textures["themes"] for slot in textures["slots"]]
        inputs = [root / SOURCE, root / old["project"], base / DECLARATION, base / BUILD, *art,
                  *(root / name for name in sources), *_project(base / "Project", app)]
        files = _fingerprint(root, inputs)
        pin = sha256(json.dumps(files, sort_keys=True, separators=(",", ":")).encode()).hexdigest()
        return dict(name=app["name"], namespace=app["namespace"], width=app["width"], height=app["height"],
                    entry=app["entry"], business=app["business"], application=app, manifest=manifest,
                    sources=sources, files=files, pin=pin)
    except (OSError, KeyError, TypeError, RecursionError, subprocess.SubprocessError) as error:
        raise ValueError(f"invalid application input: {error}") from error


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument("--project", type=Path, required=True)
    args = parser.parse_args()
    try:
        print(json.dumps(inspect_project(args.project), sort_keys=True))
    except ValueError as error:
        parser.exit(2, json.dumps({"ok": False, "reason": str(error)}) + "\n")
