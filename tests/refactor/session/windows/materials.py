"""Pinned RFBASE-01 inputs for an isolated, development-only observer build."""
from hashlib import file_digest, sha256
import importlib.util
import json
from pathlib import Path
import shutil
import sys

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
KIT = "4aeeed734010d7a892ef3a694f7302fa6ed79ec1e0bb9308648e3fb509487136"
SOURCES = "c61cee8b074c1c626ed38050026181d5ebce6013d7bf24b566b289419bf35ce5"
BASE_DELIVERY = "b2eb86e403a51da1981e25ddb7f8f3648f0c9ce095c4bfc9e0c995405638aa9c"
PYTHON = (sys.executable, "-E", "-s", "-B", "-X", "utf8")
TRACE = "sdk/graphics/dev/"


def require(ok, message):
    if not ok:
        raise ValueError(message)


def digest(path):
    with path.open("rb") as data:
        return file_digest(data, "sha256").hexdigest()


def write(path, document):
    data = json.dumps(document, sort_keys=True, allow_nan=False, separators=(",", ":")).encode() + b"\n"
    with path.open("xb") as output:
        output.write(data)
    return sha256(data).hexdigest()


def inventory(root):
    return {p.relative_to(root).as_posix(): digest(p) for p in sorted(root.rglob("*")) if p.is_file()}


def checked(path, pin):
    raw = path.read_bytes()
    require(sha256(raw).hexdigest() == pin, f"input pin mismatch: {path}")
    return json.loads(raw)


def baseline():
    path = HERE.parents[1] / "baseline/run.py"
    spec = importlib.util.spec_from_file_location("rfbase_run", path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def copy_inputs(source_kit, out):
    """Only copy pinned files. A07 intentionally detached tests after the original build."""
    reference = source_kit.parent
    kit = checked(source_kit / "kit.json", KIT)
    inputs = checked(reference / "source.json", SOURCES)
    for path, expected in kit["files"].items():
        src = source_kit / path
        if path.startswith(TRACE):
            require(digest(src) == expected, f"changed original graphics: {src}")
            continue
        dest = out / "kit" / path
        dest.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(src, dest)
        require(digest(dest) == expected, f"changed kit: {src}")

    selected = {}
    for name, pin in inputs.items():
        if not name.startswith(("cmake/", "engine/", "tools/", "samples/library/", "sdk/csharp/")) and \
                name != "tests/library/platform/windows_sdk.cmake":
            continue
        src = reference / "src" / name
        if name.startswith("tests/") and not src.exists():
            src = reference / "detached-tests" / name.removeprefix("tests/")
        dest = out / "src" / name
        dest.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(src, dest)
        require(digest(dest) == pin, f"changed A07 source: {src}")
        selected[name] = pin
    write(out / "sources.json", selected)
    return kit


def trace_sdk(out, command, jobs):
    sdk = out / "kit/sdk"
    source = out / "src"
    build = out / "trace-build"
    flags = [f"-DNova{name}_DIR={(sdk / name.lower() / 'lib/cmake' / ('Nova' + name)).as_posix()}"
             for name in ("Runtime", "World", "Resources")]
    command(out, "configure-trace", "cmake", "-S", source / "engine/rendering/library", "-B", build,
            "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release", "-DCMAKE_FIND_USE_PACKAGE_REGISTRY=OFF",
            "-DCMAKE_FIND_USE_SYSTEM_PACKAGE_REGISTRY=OFF", "-DNOVA_SHIPPING=OFF",
            "-DNOVA_GRAPHICS_TRACE=ON", "-DNOVA_GRAPHICS_TESTS=OFF",
            "-DPython3_EXECUTABLE=" + Path(sys.executable).as_posix(),
            "-DCMAKE_CXX_COMPILER:FILEPATH=" + Path(shutil.which("cl.exe")).as_posix(),
            "-DCMAKE_PROJECT_INCLUDE=" + (source / "tests/library/platform/windows_sdk.cmake").as_posix(),
            *flags)
    command(out, "build-trace", "cmake", "--build", build, "--parallel", jobs)
    command(out, "install-trace", "cmake", "--install", build, "--prefix", sdk / "graphics/dev")
    require((sdk / "graphics/dev/include/nova/graphics_trace.hpp").is_file(), "missing Trace interface")


def pair(out, command):
    """Recook P and Q with identical slot keys, replacing only the floor texture in Q."""
    samples = out / "src/samples/library"
    art = samples / "CircuitArt"
    other = out / "CircuitArtQ"
    shutil.copytree(art, other)
    shutil.copyfile(art / "wall.png", other / "floor.png")
    packages = {}
    for key, source in (("p", art), ("q", other)):
        target = out / ("content_" + key)
        command(out, "cook-" + key, *PYTHON, samples / "cook_game.py", "--target", "windows",
                "--profile", "development", "--manifest", source / "textures.json", "--out", target)
        folder = target / "windows/development/p"
        packages[key] = (folder, digest(folder / "delivery.json"))
    require(packages["p"][1] == BASE_DELIVERY and packages["q"][1] != BASE_DELIVERY,
            "P must match the original, Q must be distinct")
    require(digest(out / "content_p/project.h") == digest(out / "content_q/project.h"),
            "P/Q texture identity mismatch")
    return packages


def project(out):
    dest = out / "game"
    dest.mkdir()
    language = out / "kit/sdk/language/share/NovaLanguage"
    for name in ("Game.cs", "Controls.cs", "Puzzle.cs"):
        shutil.copyfile(out / "src/samples/library/Circuit" / name, dest / name)
    for name in ("Nova.Game.cs", "Nova.UI.cs", "Nova.Spatial.cs", "Nova.Vfx.cs"):
        shutil.copyfile(language / name, dest / name)
    shutil.copyfile(language / "Nova.Game.cpp", dest / "project.cpp")
    shutil.copyfile(out / "content_p/project.h", dest / "project.h")
    return dest
