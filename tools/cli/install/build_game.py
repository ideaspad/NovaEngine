"""Build one managed Windows project with the installed SDK and verify its provenance."""
from __future__ import annotations

from functools import wraps
from hashlib import file_digest
import json
import ntpath
import os
from pathlib import Path, PureWindowsPath
import re
import subprocess
import sys

if __package__:
    from . import sdk_manifest
else:
    import sdk_manifest


_PROJECT_TOOL = "tools/project_builder/nova_game.py"
_PLATFORM_TOOL = "kit/nova_platform.py"
_PROFILES = ("development", "shipping")
_RECORD = "build.json"


def _require(ok, message):
    if not ok:
        raise ValueError(message)


def _diagnose(function):
    """Expose filesystem and malformed producer data as normal CLI diagnostics."""
    @wraps(function)
    def checked(*args, **kwargs):
        try:
            return function(*args, **kwargs)
        except (OSError, KeyError, TypeError, AttributeError, RecursionError) as exc:
            raise ValueError(f"{function.__name__}: {exc}") from exc

    return checked


@_diagnose
def plain_path(path: Path, *, missing: bool = False) -> Path:
    """Reject redirects before resolving. Only a fresh output may have a missing suffix."""
    path = Path(path)
    _require(".." not in path.parts, f"parent traversal in path: {path}")
    path = path.absolute()
    for part in path.parts[1:]:
        reserved = ntpath.isreserved(part) if hasattr(ntpath, "isreserved") else PureWindowsPath(part).is_reserved()
        _require(not reserved and not part.endswith((" ", ".")) and ":" not in part, f"ambiguous path: {path}")
    for current in (*reversed(path.parents), path):
        try:
            folder = sdk_manifest._directory(current)
        except FileNotFoundError:
            if missing:
                break
            raise
        _require(folder or current == path, f"expected directory: {current}")
    return path.resolve(strict=not missing)


def _walk(folder):
    for child in folder.iterdir():
        if sdk_manifest._directory(child):
            yield from _walk(child)
        else:
            yield child


def _digest(path):
    with path.open("rb") as stream:
        return file_digest(stream, "sha256").hexdigest()


@_diagnose
def plain_files(folder: Path) -> dict[str, str]:
    """Hash actual directory entries, never paths taken from a received manifest."""
    folder = plain_path(folder)
    files = {path.relative_to(folder).as_posix(): _digest(path) for path in _walk(folder)}
    _require(len({key.casefold() for key in files}) == len(files), f"ambiguous files under {folder}")
    return files


def _match(actual, expected, label):
    _require(isinstance(actual, dict) and isinstance(expected, dict), f"invalid {label}")
    if actual != expected:
        changed = sorted(name for name in actual.keys() | expected.keys()
                         if name not in actual or name not in expected or actual[name] != expected[name])
        raise ValueError(f"{label} mismatch: {', '.join(changed[:4])}")


def _read(path, pin=None):
    return sdk_manifest._object(plain_path(path), pin)[0]


def _run(script, stage, *args):
    command = [sys.executable, "-I", "-B", "-S", "-X", "utf8", str(script), stage, *map(str, args)]
    proc = subprocess.run(command, cwd=script.parent, stdin=subprocess.DEVNULL,
                          capture_output=True, encoding="utf-8", errors="replace")
    if proc.returncode:
        detail = (proc.stderr or proc.stdout).strip()
        try:
            error = json.loads(detail)["error"]
            detail = json.dumps(error, ensure_ascii=False) if isinstance(error, dict) else str(error)
        except (ValueError, KeyError, TypeError):
            pass
        raise ValueError(f"{script.name} {stage} exited {proc.returncode}: {detail[-3000:]}")
    result = json.loads(proc.stdout)
    _require(isinstance(result, dict), f"invalid {script.name} {stage} result")
    if stage in ("inspect", "prepare"):
        _require(result.get("ok") is True and result.get("stage") == stage and isinstance(result.get("result"), dict),
                 f"invalid {stage} response")
        return result["result"]
    return result


def _separate(path, *protected):
    for other in protected:
        _require(not path.is_relative_to(other) and not other.is_relative_to(path),
                 f"overlapping paths: {path} and {other}")


@_diagnose
def inspect_project(*, root: Path, project: Path) -> dict:
    """Return nova_game's authoritative project-relative source and asset selection."""
    root, project = plain_path(root), plain_path(project)
    _separate(project, root)
    return _run(root / _PROJECT_TOOL, "inspect", "--project", project)


def _identity(installation):
    identity = {key: installation[key] for key in ("kitPin", "sdkPin", "languageBuildId", "installPin")}
    for key, pin in identity.items():
        sdk_manifest._pin(pin, key)
    return identity


def _verify(root, package, pin, installation):
    identity = _identity(installation)
    sdk_manifest._pin(pin, "receipt")
    receipt = _read(package / "receipt.json", pin)
    inputs = receipt["inputs"]
    _require(receipt["target"] == "windows" and receipt["language"] == "managed"
             and receipt["profile"] in _PROFILES and set(receipt["content"]) == {"p", "q"},
             "expected a managed Windows package with both content deliveries")
    _match(dict(kitPin=inputs["kit"], sdkPin=inputs["sdkSha256"], languageBuildId=inputs["languageBuildId"]),
           {k: identity[k] for k in ("kitPin", "sdkPin", "languageBuildId")}, "package SDK")
    if receipt["profile"] == "development":
        _require(inputs.get("debugSymbols") == "portable" and "Game.pdb" in receipt["files"],
                 "development package requires portable Game.pdb symbols")
    # The platform verifier hashes all application files. Additionally require
    # independent regular files here so a package cannot alias an external file.
    app = plain_path(package / "app")
    names = {path.relative_to(app).as_posix() for path in _walk(app)}
    changed = sorted(names ^ set(receipt["files"]))
    _require(not changed, f"missing or unexpected application files: {changed[:4]}")
    verified = _run(root / _PLATFORM_TOOL, "verify", "--package", package, "--pin", pin)
    _match(verified, dict(receipt=pin, buildId=receipt["buildId"], files=len(receipt["files"]),
                          entry=receipt["entry"]), "platform verification")
    return dict(package=str(package), profile=receipt["profile"], **verified, **identity), receipt


@_diagnose
def verify_package(*, root: Path, package: Path, pin: str, installation: dict) -> dict:
    """Verify a relocatable app/ and receipt.json against the selected platform kit."""
    return _verify(plain_path(root), plain_path(package), pin, installation)[0]


def _snapshot(root, project):
    info = inspect_project(root=root, project=project)
    textures = info["textures"]
    images = (f"{info['assetRoots'][0]}/{theme}/{slot}.png"
              for theme in textures["themes"] for slot in textures["slots"])
    paths = ("nova.project.json", info["project"], *info["sources"], *images)
    return info, {name: _digest(plain_path(project / name)) for name in paths}


def _scripts(info, inputs, compiled):
    # The Windows host compiles Scripts/**/*.cs relative to src/project.
    # Keep nested paths intact, even if leaf names repeat.
    expected = {name.removeprefix("Scripts/"): inputs[name] for name in info["sources"]}
    supplied = {"Nova.Game.cs", "Nova.UI.cs", "Nova.Vfx.cs", "project.cpp", "project.h",
                f"Game.{info['orientation'].title()}.cs"}
    _require(supplied <= compiled.keys(), "missing SDK bridge, header or orientation marker")
    _match({k: v for k, v in compiled.items() if k not in supplied}, expected, "compiled Scripts")


def _development_assets(package, receipt, info, inputs):
    """Bind the raw PNGs to the two source maps covered by the pinned app receipt."""
    spec = info["textures"]
    first = int(spec["firstGuid"], 16)
    for theme in spec["themes"]:
        name = f"{theme}/sources.json"
        assets = _read(package / "app" / name, receipt["files"][name])["assets"]
        _require(spec["previewGuid"] in assets, f"missing preview in {name}")
        for index, slot in enumerate(spec["slots"]):
            guid = f"{first + index:016x}"
            image = f"Assets/{theme}/{slot}.png"
            _require(assets[guid]["key"] == f"{info['namespace']}:art/{slot}"
                     and assets[guid]["sha256"] == inputs[image], f"development source mismatch: {image}")


def _prepare(root, project, ready, profile, jobs, identity, info, inputs):
    prepared = _run(root / _PROJECT_TOOL, "prepare", "--project", project, "--target", "windows",
                    "--profile", profile, "--kit", root / "kit", "--kit-pin", identity["kitPin"],
                    "--jobs", jobs, "--out", ready)
    expected = dict(info, target="windows", profile=profile, game="game", content=f"content/windows/{profile}",
                    kitPin=identity["kitPin"], sdkPin=identity["sdkPin"])
    _match({k: prepared[k] for k in expected}, expected, "prepared project")
    pair = ready / prepared["content"]
    manifest = _read(ready / "content/manifest.json")
    content = manifest["packages"][f"windows/{profile}"]
    pins = {theme: content[theme]["delivery"] for theme in ("p", "q")}
    _match(prepared["pins"], pins, "prepared deliveries")
    _match(_read(pair / "pins.json"), pins, "content pins")
    for path, digest in inputs.items():
        if path.startswith("Assets/"):
            _, theme, name = path.split("/")
            _require(manifest["sources"][f"source/{theme}/art/{name}"] == digest,
                     f"source changed during prepare: {path}")
    game = ready / prepared["game"]
    sources = plain_files(game)
    _scripts(info, inputs, sources)
    kit = _read(root / "kit/kit.json", identity["kitPin"])
    for name in ("Nova.Game.cs", "Nova.UI.cs", "Nova.Vfx.cs", "Nova.Game.cpp"):
        copied = "project.cpp" if name == "Nova.Game.cpp" else name
        _require(sources[copied] == kit["files"][f"sdk/language/share/NovaLanguage/{name}"],
                 f"prepared source differs from the selected SDK: {name}")
    _require(sources["project.h"] == manifest["header"], "game and content header mismatch")
    return game, sources, pair, content, pins


def _compiler_error(package, sources):
    """Translate Roslyn's staged file names back to editable project paths."""
    log = package / "work/managed.log"
    if not log.is_file():
        return ""
    diagnostics = []
    with plain_path(log).open(encoding="utf-8-sig", errors="replace") as stream:
        for line in stream:
            match = re.search(r"(?:src|\.\.)/project/(.+?\.cs)(\(\d+,\d+\).*?\bCS\d{4}\b.*)",
                              line.replace("\\", "/"))
            if match and "Scripts/" + match[1] in sources:
                message = "Scripts/" + match[1] + match[2].split(" [", 1)[0].strip()
                if message not in diagnostics:
                    diagnostics.append(message[:600])
                if len(diagnostics) == 3:
                    break
    return "\n".join(diagnostics)


def _project_result(project, info, verified):
    return dict(verified, namespace=info["namespace"], projectRoot=str(project), project=info["project"],
                projectEntry=info["entry"], sources=info["sources"], orientation=info["orientation"])


@_diagnose
def validate_project(*, root: Path, project: Path, package: Path, pin: str, installation: dict) -> dict:
    """Require the original local development build and its unchanged project before debugging."""
    root, project, package = plain_path(root), plain_path(project), plain_path(package)
    verified, receipt = _verify(root, package, pin, installation)
    _require(verified["profile"] == "development", "debug requires a development package")
    record = _read(package.parent / _RECORD)
    _require(record.get("schema") == "nova.managed-build.v1", "invalid local build record")
    info, inputs = _snapshot(root, project)
    result = _project_result(project, info, verified)
    _match(record["result"], result, "development project or package")
    _match(inputs, record["inputs"], "project inputs since build")
    compiled = receipt["inputs"]["project"]
    _scripts(info, inputs, compiled)
    _development_assets(package, receipt, info, inputs)
    _match(plain_files(package / "src/project"), compiled, "development src/project")
    return result


@_diagnose
def build(*, root: Path, project: Path, out: Path, dotnet: Path, profile: str, jobs: int,
          installation: dict) -> dict:
    """Build once at the final path. Portable PDBs retain that exact src/project location."""
    identity = _identity(installation)
    _require(profile in _PROFILES, "expected development or shipping")
    _require(type(jobs) is int and 1 <= jobs <= 16, "expected 1 to 16 jobs")
    root, project, dotnet = plain_path(root), plain_path(project), plain_path(dotnet)
    _require(dotnet.is_file() and dotnet.name.casefold() == "dotnet.exe", "expected a .NET 10 dotnet.exe")
    out = plain_path(out, missing=True)
    _separate(out, root, project, dotnet.parent)
    _require(not os.path.lexists(out), f"output already exists: {out}")
    info, inputs = _snapshot(root, project)
    out.mkdir(parents=True, exist_ok=False)
    game, sources, pair, content, pins = _prepare(root, project, out / "ready", profile, jobs,
                                                 identity, info, inputs)
    package = out / "package"
    _require(not os.path.lexists(package), f"output already exists: {package}")
    built = None
    try:
        built = _run(root / _PLATFORM_TOOL, "build", "--kit-pin", identity["kitPin"],
                     "--project", game, "--language", "managed", "--profile", profile,
                     "--base", pair / "p", "--base-pin", pins["p"],
                     "--alternate", pair / "q", "--alternate-pin", pins["q"],
                     "--dotnet", dotnet, "--jobs", jobs, "--out", package)
        verified, receipt = _verify(root, package, built["receipt"], identity)
        _match(built, {k: verified[k] for k in ("receipt", "buildId", "files", "entry")}, "build receipt")
        _require(verified["profile"] == profile, "package profile changed")
        _match(receipt["content"], content, "prepared and published content")
        _match(receipt["inputs"]["project"], sources, "prepared and compiled sources")
        _match(plain_files(package / "src/project"), sources, "staged project")
        if profile == "development":
            _development_assets(package, receipt, info, inputs)
        current, current_inputs = _snapshot(root, project)
        _match(current, info, "project selection during build")
        _match(current_inputs, inputs, "project inputs during build")
        result = _project_result(project, info, verified)
        record = dict(schema="nova.managed-build.v1", result=result, inputs=inputs)
        with (out / _RECORD).open("x", encoding="utf-8") as stream:
            json.dump(record, stream, indent=2, sort_keys=True, ensure_ascii=False)
            stream.write("\n")
        return result
    except BaseException as exc:
        # Preserve this attempt and its compiler logs, but retract the platform
        # publication if its binding to the original project could not be proven.
        if built is not None:
            plain_path(package)
            for name, rejected in (("app", "unverified"), ("receipt.json", "receipt.failed.json")):
                if os.path.lexists(package / name):
                    (package / name).rename(package / rejected)
        elif isinstance(exc, ValueError):
            diagnostic = _compiler_error(package, info["sources"])
            if diagnostic:
                raise ValueError(f"{diagnostic}\n{exc}") from exc
        raise
