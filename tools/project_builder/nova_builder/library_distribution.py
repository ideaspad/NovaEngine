"""Closed file set and checks for a relocatable Nova library SDK. Standard library only."""
import hashlib
import json
from pathlib import Path
import re
import stat
import struct


MANIFEST = "distribution.json"
VERIFIER = "tools/project_builder/nova_builder/library_distribution.py"
GENERATORS = ("share/NovaMetadata/library_metadata.py", "share/NovaModules/generate.py")
LICENSES = ("licenses/THIRD_PARTY_NOTICES.md", "licenses/LICENSE-Godot.txt")
TEMPLATE = "templates/library/v05/"
HOST = "templates/library/host/CMakeLists.txt"
SAMPLE = ("nova.project.json", "assets.ids.json", "art/blade.png", "art/blade.png.meta",
          "prefabs/main.json", "prefabs/preview.json", "src/game.cpp")
SCRIPTS = (
    "tools/project_builder/nova_library.py",
    *("tools/project_builder/nova_builder/" + name + ".py" for name in (
        "__init__", "library_project", "library_distribution", "library_template",
        "library_export", "library_artifact", "cmake_work")),
    *("tools/asset_baker/nova_baker/" + name + ".py" for name in (
        "__init__", "registry", "atlas", "source_index", "library_cache", "library_catalog",
        "library_diagnostics", "library_graph", "library_groups", "library_impact",
        "library_provenance", "library_types")),
)
HEADERS = ("include/nova/runtime.hpp", "include/nova/frame.hpp")
ARCHIVES = {"windows": "lib/nova_runtime.lib", "web": "lib/libnova_runtime.a"}
_CMAKE = "lib/cmake/NovaRuntime/NovaRuntime"
_CONFIGS = tuple(_CMAKE + suffix + ".cmake" for suffix in (
    "Config", "ConfigVersion", "Targets", "Targets-release"))
_DECLARATION = {
    "schema": "nova.library.sdk.v1",
    "targets": ["windows", "web"],
    "dependencies": {
        "all": ["Python 3.11+ (standard library)"],
        "link": ["CMake 3.23+", "Ninja", "C++20"],
        "windows": ["Visual Studio 2022 MSVC x64 developer environment", "Windows SDK"],
        "web": ["Emscripten 3.1.56 wasm32 (Emscripten.cmake, LLVM, Binaryen, Node.js)",
                "writable isolated Emscripten cache"],
        "webExecution": ["Node.js or a WebAssembly-enabled browser"],
    },
}


def runtime_files(target):
    return (*HEADERS, ARCHIVES[target], *_CONFIGS)


_REQUIRED = frozenset((
    "nova.py", *SCRIPTS, *LICENSES, HOST,
    *(TEMPLATE + name for name in SAMPLE),
    *("tools/" + name for name in GENERATORS),
    *(f"runtime/{target}/{name}" for target in ARCHIVES for name in runtime_files(target)),
))
_DIRECTORIES = {parent.as_posix() for name in _REQUIRED for parent in Path(name).parents
                if parent != Path(".")}


class DistributionError(ValueError):
    def __init__(self, code, path):
        self.diagnostic = {"code": code, "path": path}
        super().__init__(json.dumps(self.diagnostic, sort_keys=True))


def canonical(value):
    return json.dumps(value, ensure_ascii=False, sort_keys=True, separators=(",", ":"),
                      allow_nan=False).encode("utf-8")


def sha256(data):
    return hashlib.sha256(data).hexdigest()


def _directory(path, name):
    try:
        info = path.lstat()
    except FileNotFoundError as exc:
        raise DistributionError("sdk_missing", name) from exc
    except OSError as exc:
        raise DistributionError("sdk_invalid", name) from exc
    if (not stat.S_ISDIR(info.st_mode)
            or getattr(info, "st_file_attributes", 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT):
        raise DistributionError("sdk_invalid", name)


def read_file(path, name):
    """Read a non-empty regular file without following links."""
    try:
        info = path.lstat()
        if (not stat.S_ISREG(info.st_mode) or info.st_nlink != 1 or not info.st_size
                or getattr(info, "st_file_attributes", 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT):
            raise DistributionError("sdk_invalid", name)
        data = path.read_bytes()
        if len(data) != info.st_size:
            raise DistributionError("sdk_invalid", name)
        return data
    except FileNotFoundError as exc:
        raise DistributionError("sdk_missing", name) from exc
    except OSError as exc:
        raise DistributionError("sdk_invalid", name) from exc


def _inventory(root):
    # Check actual spellings before lookup, including on case-insensitive filesystems.
    pending = [root]
    seen = set()
    while pending:
        directory = pending.pop()
        name = directory.relative_to(root).as_posix()
        _directory(directory, name)
        try:
            for path in directory.iterdir():
                name = path.relative_to(root).as_posix()
                if name in _DIRECTORIES:
                    pending.append(path)
                else:
                    seen.add(name)
        except OSError as exc:
            raise DistributionError("sdk_invalid", name) from exc
    required = _REQUIRED | {MANIFEST}
    if required - seen:
        raise DistributionError("sdk_missing", min(required - seen))
    if seen - required:
        raise DistributionError("sdk_unexpected", min(seen - required))


def _manifest(raw):
    try:
        value = json.loads(raw.decode("utf-8"))
        if (isinstance(value, dict) and set(value) == set(_DECLARATION) | {"files"}
                and all(value[k] == v for k, v in _DECLARATION.items())
                and isinstance(value["files"], dict) and value["files"].keys() == _REQUIRED
                and all(isinstance(d, str) and re.fullmatch("[0-9a-f]{64}", d)
                        for d in value["files"].values())
                and canonical(value) == raw):
            return value
    except (ValueError, RecursionError) as exc:
        raise DistributionError("sdk_invalid", MANIFEST) from exc
    raise DistributionError("sdk_invalid", MANIFEST)


def resources_snapshot(root, target):
    """Pin the optional, separately installed core Resources package used by a custom host."""
    archive = ARCHIVES[target].replace("nova_runtime", "nova_resources")
    config = "lib/cmake/NovaResources/"
    required = ("include/nova/resources.hpp", "include/nova/resources_change.hpp", archive,
                *(config + "NovaResources" + part + ".cmake" for part in
                  ("Config", "ConfigVersion", "Targets", "Targets-release")))
    files = {}
    for name in required:
        for parent in reversed(Path(name).parents):
            _directory(root / parent, str(parent))
        data = read_file(root / name, name)
        if name == archive:
            _archive(data, target, name, symbols=(b"ResourceService", b"ResolveKey", b"Mount"))
        files[name] = sha256(data)
    # The CMake targets file loads all per-configuration imports by glob.
    for path in (root / config).glob("NovaResourcesTargets-*.cmake"):
        if config + path.name not in required:
            raise DistributionError("sdk_unexpected", config + path.name)
    return files


def _archive(data, target, name, *, symbols=(b"RuntimeVersion", b"CreateRuntime", b"RunHeadlessFrame")):
    # Both formats use ar. Check each object independently of the filename.
    def check(condition):
        if not condition:
            raise DistributionError("sdk_target_mismatch", name)

    check(data.startswith(b"!<arch>\n"))
    pos = 8
    objects = 0
    while pos < len(data):
        head = data[pos:pos + 60]
        check(len(head) == 60 and head[58:] == b"\x60\n" and head[48:58].strip().isdigit())
        length = int(head[48:58])
        pos += 60
        check(0 < length <= len(data) - pos)
        if head[:16].strip() not in (b"/", b"//", b"/SYM64/"):
            objects += 1
            if target == "windows":
                check(length > 20 and data[pos:pos + 2] == b"\x64\x86")
                count = struct.unpack_from("<H", data, pos + 2)[0]
                check(count > 0 and 20 + 40 * count <= length)
            else:
                check(length > 8 and data[pos:pos + 8] == b"\0asm\x01\0\0\0")
        pos += length + (length & 1)
    check(objects and pos == len(data))
    check(all(symbol in data for symbol in symbols))


def validate_runtime(content, target):
    base = f"runtime/{target}/"
    _archive(content[base + ARCHIVES[target]], target, base + ARCHIVES[target])
    system, width = (b"Windows", b"8") if target == "windows" else (b"Emscripten", b"4")
    checks = (
        (b'CMAKE_SYSTEM_NAME STREQUAL "' + system + b'"', b'NovaRuntimeTargets.cmake'),
        (b'set(PACKAGE_VERSION "1.0.0")', b'NOT CMAKE_SIZEOF_VOID_P STREQUAL "' + width + b'"'),
        (b'add_library(Nova::Runtime STATIC IMPORTED)', b'cxx_std_20'),
        (b'IMPORTED_LOCATION_RELEASE "${_IMPORT_PREFIX}/' + ARCHIVES[target].encode() + b'"',),
    )
    for filename, markers in zip(_CONFIGS, checks):
        if any(marker not in content[base + filename] for marker in markers):
            raise DistributionError("sdk_target_mismatch", base + filename)


def check_paths(data, name):
    # Include archive members and debug strings. URLs in attribution text are not host paths.
    if (re.search(rb"(?<![a-zA-Z])[a-zA-Z]:[/\\]", data)
            or re.search(rb"(?i)(?:^|[\x00\s\"'=])/(?:home|users|tmp|private|opt|mnt|var|build)/", data)
            or (name.endswith((".lib", ".a")) and b"CMakeFiles\\" in data and b"_\\" in data)):
        raise DistributionError("sdk_absolute_path", name)


# Pin the tiny verifier before loading any SDK module, including package __init__.py.
# The inventory excludes the launcher to break the hash cycle. This checks consistency,
# not publisher identity. A release signature would have to cover the whole archive.
_ENTRY = '''"""Installed Nova project CLI. Run with python -I -B -S."""
import hashlib
import json
from pathlib import Path
import stat
import sys
from uuid import uuid4

sys.dont_write_bytecode = True
root = Path(__file__).absolute().parent
verifier = "@VERIFIER@"
inventory = "@INVENTORY@"


def reject(code, path):
    print(json.dumps(dict(requestId=uuid4().hex, stage="check-sdk", target=None, ok=False,
                          error=dict(code=code, path=path)), ensure_ascii=True, sort_keys=True))
    raise SystemExit(2)


try:
    path = root
    for component in verifier.split("/"):
        path = path / component
        attrs = path.lstat()
        if stat.S_ISLNK(attrs.st_mode) or getattr(attrs, "st_file_attributes", 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT:
            reject("sdk_invalid", verifier)
    if not stat.S_ISREG(attrs.st_mode):
        reject("sdk_invalid", verifier)
    data = path.read_bytes()
except FileNotFoundError:
    reject("sdk_missing", verifier)
except OSError:
    reject("sdk_invalid", verifier)
if hashlib.sha256(data).hexdigest() != "@PIN@":
    reject("sdk_hash_mismatch", verifier)

scope = {"__name__": "_nova_verify", "__file__": str(path)}
exec(compile(data, str(path), "exec"), scope)
try:
    scope["verify_sdk"](root)
except scope["DistributionError"] as error:
    reject(**error.diagnostic)
sys.path[:0] = [str(root / "tools/project_builder"), str(root / "tools/asset_baker")]
import nova_library
raise SystemExit(nova_library.main(sdk_root=root))
'''


def _entry(files):
    payload = {k: v for k, v in files.items() if k != "nova.py"}
    return (_ENTRY.replace("@VERIFIER@", VERIFIER).replace("@PIN@", files[VERIFIER])
            .replace("@INVENTORY@", sha256(canonical(payload))).encode("utf-8"))


def assemble(content):
    """Add the launcher and manifest to exactly the files selected by the packager."""
    if _REQUIRED - {"nova.py"} != content.keys():
        raise DistributionError("sdk_invalid", MANIFEST)
    files = {name: sha256(data) for name, data in content.items()}
    content["nova.py"] = _entry(files)
    files["nova.py"] = sha256(content["nova.py"])
    content[MANIFEST] = canonical({**_DECLARATION, "files": files})


def verify_sdk(root: Path) -> dict:
    """Verify the entire installation before dispatch. Manifest paths never select files."""
    root = Path(root)
    _inventory(root)
    manifest = _manifest(read_file(root / MANIFEST, MANIFEST))
    files = manifest["files"]
    content = {}
    for name in sorted(_REQUIRED):
        data = read_file(root / name, name)
        if sha256(data) != files[name]:
            raise DistributionError("sdk_hash_mismatch", name)
        check_paths(data, name)
        content[name] = data
    for target in ARCHIVES:
        validate_runtime(content, target)
    for header in HEADERS:
        if content["runtime/windows/" + header] != content["runtime/web/" + header]:
            raise DistributionError("sdk_target_mismatch", "runtime/web/" + header)
    if content["nova.py"] != _entry(files):
        raise DistributionError("sdk_invalid", MANIFEST)
    return manifest
