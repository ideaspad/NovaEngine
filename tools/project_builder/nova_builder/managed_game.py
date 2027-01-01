"""Read a managed game without running MSBuild and assemble the platform inputs."""
from __future__ import annotations

from dataclasses import dataclass
from hashlib import file_digest
import json
import os
from pathlib import Path
import re
import shutil
import stat
from tempfile import TemporaryDirectory
from xml.etree import ElementTree

from .path_safety import is_symlink_or_junction, is_windows_reserved_name


_ROOT = Path(__file__).resolve().parents[3]
_MANIFEST = "nova.project.json"
_MODULES = ("Nova.Game.cs", "Nova.UI.cs", "Nova.Vfx.cs")
SDK_SOURCES = (*_MODULES, "Nova.Game.cpp")
# The platform host supplies spatial and language sources separately from the
# prepared game. Standalone IDE builds need explicit references to both.
_IDE = (*_MODULES, "Nova.Spatial.cs", "Nova.Language.cs", "Nova.Language.g.cs")
THEMES = ("p", "q")
_RESERVED = {name.casefold() for name in (
    *_IDE, "Game.Portrait.cs", "Game.Landscape.cs", "Game.TouchTrace.cs",
    "project.cpp", "project.h",
)}


@dataclass(frozen=True)
class Manifest:
    """Validated declarations only. Referenced files can be absent."""
    root: Path
    namespace: str
    csproj: Path
    entry: Path
    art: Path
    orientation: str
    slots: tuple[str, ...]
    first_guid: int
    preview_guid: str


@dataclass(frozen=True)
class Project(Manifest):
    """A complete project, including the exact compile set."""
    sources: tuple[Path, ...]


def _require(condition, message):
    if not condition:
        raise ValueError(message)


def _location(path: Path) -> Path:
    # Resolving a path before checking its parents would hide a redirect.
    path = Path(path).absolute()
    _require(not any(part.endswith((".", " ")) or is_windows_reserved_name(part) for part in path.parts[1:]) and
             not any(is_symlink_or_junction(p) for p in (path, *path.parents)),
             f"linked, reserved or ambiguous path: {path}")
    return path.resolve()


def _file(path):
    info = path.lstat()
    _require(stat.S_ISREG(info.st_mode) and info.st_nlink == 1 and not is_symlink_or_junction(path),
             f"expected independent regular file: {path}")


def _check_names(folder, names):
    """Keep declared spellings portable even on a case-insensitive volume."""
    wanted = {name.casefold() for name in names}
    actual = {name for name in os.listdir(folder) if name.casefold() in wanted}
    difference = actual ^ set(names)
    _require(not difference, f"{folder}: missing or ambiguous names {sorted(difference)}")


def language_root(path: Path, *, bridge_only=False) -> tuple[Path, Path]:
    """Return the validated NovaLanguage source directory and its enclosing SDK."""
    language = _location(path)
    required = ("Nova.Game.cpp",) if bridge_only else SDK_SOURCES
    _check_names(language, required)
    for name in required:
        _file(language / name)
    installed = tuple(s.casefold() for s in language.parts[-3:]) == ("language", "share", "novalanguage")
    return language, language.parents[2] if installed else language


def _text(path):
    _file(path)
    with path.open("rb") as stream:
        data = stream.read(32 * 1024 * 1024 + 1)
    _require(len(data) <= 32 * 1024 * 1024, f"oversized declaration: {path}")
    return data.decode("utf-8")


def _unique(pairs):
    result = {}
    for key, value in pairs:
        _require(key not in result, f"duplicate JSON key {key!r}")
        result[key] = value
    return result


def _object(value, field, keys):
    _require(isinstance(value, dict), f"{field}: expected object")
    difference = sorted(value.keys() ^ set(keys.split()))
    _require(not difference, f"{field}: missing or unexpected fields {difference}")
    return value


def _portable(name):
    # Match the spelling accepted by platform._check_project on all hosts.
    return (isinstance(name, str) and re.fullmatch(r"[\w.+ -]+", name)
            and not name.endswith((" ", ".")) and not is_windows_reserved_name(name))


def _check_csproj(path):
    """Only a declarative compile set can also be reproduced by the platform exporter."""
    text = _text(path)
    _require("<!DOCTYPE" not in text, f"{path}: unsupported XML declaration")
    try:
        root = ElementTree.fromstring(text)
    except ElementTree.ParseError as exc:
        raise ValueError(f"{path}: {exc}") from exc
    _require(root.tag == "Project" and root.attrib == {"Sdk": "Microsoft.NET.Sdk"},
             f"{path}: expected Microsoft.NET.Sdk project")
    required = {"TargetFramework": "net10.0", "AllowUnsafeBlocks": "true",
                "Nullable": "enable", "TreatWarningsAsErrors": "true"}
    allowed = required.keys() | {"EnableDefaultItems", "EnableDefaultCompileItems"}
    for node in root.iter():
        _require(not (node.tail or "").strip() and (node.tag in allowed or not (node.text or "").strip()),
                 f"{path}: unexpected text at {node.tag}")
    properties = {}
    includes = []
    diagnostic = {"Name": "RequireNovaLanguage", "BeforeTargets": "PrepareForBuild"}
    has_diagnostic = False
    for group in root:
        if group.tag == "PropertyGroup" and not group.attrib:
            for prop in group:
                _require(prop.tag in allowed and prop.tag not in properties and not prop.attrib and not len(prop),
                         f"{path}: unsupported or duplicate property {prop.tag}")
                properties[prop.tag] = (prop.text or "").strip()
        elif group.tag == "ItemGroup" and not group.attrib:
            for item in group:
                _require(item.tag == "Compile" and not len(item) and item.attrib.keys() <= {"Include", "Link"},
                         f"{path}: unsupported or conditional compile items")
                include = item.get("Include", "")
                if "Link" in item.attrib:
                    _require(include.startswith("$(NovaLanguageDir)/")
                             and item.get("Link") == "Nova/" + Path(include).name,
                             f"{path}: unexpected Compile Link for {include}")
                includes.append(include)
        elif group.tag == "Target" and group.attrib == diagnostic and not has_diagnostic:
            _require(all(item.tag == "Error" and not len(item) and item.attrib.keys() <= {"Condition", "Text"}
                         for item in group),
                     f"{path}: only diagnostic Error tasks supported")
            has_diagnostic = True
        else:
            raise ValueError(f"{path}: unsupported project declaration {group.tag}")
    for name, value in required.items():
        _require(properties.get(name) == value, f"{path}: expected {name}={value}")
    _require(properties.get("EnableDefaultCompileItems", properties.get("EnableDefaultItems")) == "false",
             f"{path}: expected default compile items disabled")
    expected = ["Scripts/**/*.cs", *("$(NovaLanguageDir)/" + name for name in _IDE)]
    _require(sorted(includes) == sorted(expected),
             f"{path}: Compile items must match Scripts/**/*.cs and the NovaLanguageDir SDK sources")


def _sources(directory):
    result = []
    pending = [directory]
    while pending:
        folder = pending.pop()
        seen = set()
        for path in folder.iterdir():
            folded = path.name.casefold()
            _require(folded not in seen, f"case collision in Scripts: {path}")
            seen.add(folded)
            _require(not is_symlink_or_junction(path), f"linked entry in Scripts: {path}")
            if path.is_dir():
                # Platform hosts discover sources via rglob("*.cs"), which can also yield directories.
                _require(_portable(path.name) and not folded.endswith(".cs") and folded not in _RESERVED,
                         f"invalid or reserved source directory: {path}")
                pending.append(path)
            elif folded.endswith(".cs"):
                _file(path)
                _require(_portable(path.name) and path.suffix == ".cs" and folded not in _RESERVED,
                         f"invalid or reserved source file: {path}")
                result.append(path)
    _require(any(p.parent == directory and p.name == "Game.cs" for p in result),
             f"missing application.entry: {directory / 'Game.cs'}")
    return tuple(sorted(result, key=lambda p: p.relative_to(directory).as_posix()))


def _check_slots(slots):
    _require(len(slots) == 16 and
             all(_portable(s) and re.fullmatch("[a-z0-9_-]+", s) for s in slots)
             and len(set(slots)) == len(slots), "textures.slots: expected 16 distinct portable asset keys")


def validate_art(manifest: Manifest, override: Path | None = None) -> Path:
    """Validate a project's art or an explicit art override against the same slots."""
    if override is None:
        _check_names(manifest.root, (manifest.art.name,))
    art = _location(manifest.art if override is None else override)
    _check_slots(manifest.slots)
    _check_names(art, THEMES)
    expected = {name + ".png" for name in manifest.slots}
    for theme in THEMES:
        folder = _location(art / theme)
        files = list(folder.iterdir())
        actual = {p.name for p in files}
        _require(actual == expected, f"{folder}: texture set mismatch: {sorted(actual ^ expected)}")
        for path in files:
            _file(path)
    return art


def _textures(spec):
    _require(spec["themes"] == list(THEMES), "textures.themes: expected p and q")
    _require(isinstance(spec["slots"], list), "textures.slots: expected a list")
    slots = tuple(spec["slots"])
    _check_slots(slots)
    for field in ("firstGuid", "previewGuid"):
        value = spec[field]
        _require(isinstance(value, str) and re.fullmatch("[0-9a-f]{16}", value) and int(value, 16),
                 f"textures.{field}: expected 16 lowercase hex digits with nonzero value")
    first = int(spec["firstGuid"], 16)
    preview = spec["previewGuid"]
    _require(first + len(slots) <= 1 << 64, "textures.firstGuid: texture GUID range overflow")
    _require(int(preview, 16) not in range(first, first + len(slots)),
             "textures.previewGuid: overlaps texture GUID range")
    return slots, first, preview


def load_manifest(root: Path) -> Manifest:
    """Read the v1 declaration without following references to game files."""
    root = _location(root)
    path = root / _MANIFEST
    try:
        _check_names(root, (_MANIFEST,))
        data = json.loads(_text(path), object_pairs_hook=_unique)
        _object(data, _MANIFEST, "format namespace application assetRoots textures")
        _require(data["format"] == "nova.managed-game.v1", "unsupported format")
        namespace = data["namespace"]
        _require(isinstance(namespace, str) and re.fullmatch("[a-z0-9_-]+", namespace), "invalid namespace")
        app = _object(data["application"], "application", "language project entry sources orientation")
        _require(app["language"] == "C#", "application.language: expected C#")
        _require(app["sources"] == "Scripts", "application.sources: expected Scripts")
        _require(app["entry"] == "Scripts/Game.cs", "application.entry: expected Scripts/Game.cs")
        _require(_portable(app["project"]) and Path(app["project"]).suffix == ".csproj",
                 "application.project: expected a .csproj filename in the game root")
        _require(app["orientation"] in ("landscape", "portrait"), "invalid application.orientation")
        _require(data["assetRoots"] == ["Assets"], "assetRoots: expected Assets")
        spec = _object(data["textures"], "textures", "slots firstGuid previewGuid themes")
        slots, first, preview = _textures(spec)
    except (ValueError, RecursionError) as exc:
        raise ValueError(f"{path}: {exc}") from exc
    return Manifest(root, namespace, root / app["project"], root / app["entry"], root / data["assetRoots"][0],
                    app["orientation"], slots, first, preview)


def load_project(root: Path) -> Project:
    """Validate every declared input before inspection or assembly."""
    manifest = load_manifest(root)
    scripts = manifest.entry.parent
    try:
        _check_names(manifest.root, (manifest.csproj.name, scripts.name))
        _check_csproj(manifest.csproj)
        sources = _sources(_location(scripts))
        validate_art(manifest)
    except (ValueError, RecursionError) as exc:
        raise ValueError(f"{manifest.root / _MANIFEST}: {exc}") from exc
    return Project(**vars(manifest), sources=sources)


def _digest(path):
    _file(path)
    with path.open("rb") as stream:
        return file_digest(stream, "sha256").digest()


def assemble(project: Project, header: Path, language: Path, out: Path) -> Path:
    """Publish a fresh platform source folder only after verifying all copied inputs."""
    language, sdk = language_root(language)
    header = _location(header)
    out = _location(out)
    _require(not any(out.is_relative_to(p) for p in (project.root, sdk, _ROOT)),
             f"output must be outside the game, SDK and checkout: {out}")
    _require(not os.path.lexists(out), f"output already exists: {out}")
    _require(project == load_project(project.root), "game inputs changed since project load")
    files = {p.relative_to(project.entry.parent): p for p in project.sources}
    files.update({Path(name): language / name for name in _MODULES})
    files[Path("project.cpp")] = language / "Nova.Game.cpp"
    files[Path("project.h")] = header
    pins = {name: _digest(path) for name, path in files.items()}
    out.parent.mkdir(parents=True, exist_ok=True)
    with TemporaryDirectory(dir=out.parent) as scratch:
        ready = Path(scratch) / "game"
        for name, src in files.items():
            dest = ready / name
            dest.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(src, dest)
        marker = ready / f"Game.{project.orientation.title()}.cs"
        marker.write_text(f"// Select the {project.orientation} Android host.\n", encoding="utf-8")
        for name, src in files.items():
            _require(_digest(ready / name) == pins[name] == _digest(src), f"source changed while copying: {src}")
        _require(project == load_project(project.root), "game inputs changed during assembly")
        _require(_location(out) == out and not os.path.lexists(out), f"output changed: {out}")
        ready.rename(out)
    return out
