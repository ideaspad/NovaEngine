"""Build-time extraction of the public V05 example. Never installed in the SDK."""
from hashlib import sha256
import json
import math
from pathlib import Path
import re
import stat


_SPEC = "specs/010-library/contracts/project-sample.md"
_PNG = "tests/authoring/fixture_project/assets_src/hero.png"
_ENTRY = "tests/library/embed/main.cpp"
_TEXTURE = "art/blade.png.meta"
_PREFABS = ("prefabs/main.json", "prefabs/preview.json")


def _read(root, name):
    path = root
    try:
        for part in name.split("/"):
            path /= part
            info = path.lstat()
            if stat.S_ISLNK(info.st_mode) or getattr(info, "st_file_attributes", 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT:
                raise ValueError(f"{name}: linked sample input")
        if not stat.S_ISREG(info.st_mode) or not 0 < info.st_size <= 1024 * 1024:
            raise ValueError(f"{name}: expected a nonempty sample file of at most 1 MiB")
        with path.open("rb") as stream:
            data = stream.read(info.st_size + 1)
        if len(data) != info.st_size:
            raise ValueError(f"{name}: changed while reading")
        return data
    except OSError as exc:
        raise ValueError(f"{name}: {exc.strerror}") from exc


def _unique(pairs):
    result = {}
    for key, value in pairs:
        if key in result:
            raise ValueError(f"duplicate key {key!r}")
        result[key] = value
    return result


def _number(text):
    value = float(text)
    if not math.isfinite(value):
        raise ValueError(f"non-finite number {text}")
    return value


def _require(ok, field):
    if not ok:
        raise ValueError(f"invalid V05 {field}")


def _check_map(files):
    # Check this fixture's shape, not arbitrary user projects. In particular
    # no extra output path or repository-relative dependency may be injected.
    names = {"nova.project.json", "assets.ids.json", _TEXTURE, *_PREFABS}
    _require(isinstance(files, dict), "file map")
    _require(files.keys() == names, f"file names {sorted(files.keys() ^ names)}")
    project = files["nova.project.json"]
    _require(isinstance(project, dict) and project.keys() == {
        "application", "host", "modules", "namespace", "assetRoots", "identityFiles", "groups"
    }, "nova.project.json fields")
    _require(project["application"] == {"language": "C++", "entry": "src/game.cpp"}
             and project["host"] == "default", "application or host")
    _require(project["assetRoots"] == ["art", "prefabs"]
             and project["identityFiles"] == ["assets.ids.json"], "source paths")
    _require(project["modules"] == ["RuntimeCore", "Resources", "Scene", "Renderer2D"]
             and project["namespace"] == "game", "modules or namespace")

    allocations = {}
    keys = set()
    for path in (_TEXTURE, *_PREFABS):
        item = files[path]
        texture = path == _TEXTURE
        field = "import" if texture else "nodes"
        _require(isinstance(item, dict) and item.keys() == {"guid", "type", "key", field}, path)
        guid, key = item["guid"], item["key"]
        _require(isinstance(guid, str) and re.fullmatch("[a-f0-9]{16}", guid)
                 and guid != "0"*16 and guid not in allocations, path + ".guid")
        _require(isinstance(key, str) and re.fullmatch("[a-z0-9_-]+(?:/[a-z0-9_-]+)*", key)
                 and key not in keys, path + ".key")
        keys.add(key)
        _require(item["type"] == ("Texture" if texture else "Prefab"), path + ".type")
        if texture:
            _require(isinstance(item[field], dict) and item[field].keys() == {"slices"}, path + ".import")
        rows = item[field]["slices"] if texture else item[field]
        _require(isinstance(rows, list) and len(rows) == 1 and isinstance(rows[0], dict), path + "." + field)
        row = rows[0]
        local = row.get("localId")
        _require(isinstance(local, str) and re.fullmatch("0|[1-9][0-9]*", local)
                 and len(local) <= 20 and int(local) < 2**64, path + ".localId")
        allocations[guid] = {"allocate": guid, "key": "game:" + key, "locals": [local]}
        if texture:
            _require(row.keys() == {"localId", "name", "rect"} and row["name"] == "tip"
                     and row["rect"] == [0, 0, 1, 1] and all(type(n) is int for n in row["rect"]),
                     path + ".import.slices[0]")
            slice_id = local
        else:
            selector = "key" if path == _PREFABS[0] else "guid"
            _require(row == {"localId": local, "image": {
                selector: files[_TEXTURE][selector], "localId": slice_id,
            }}, path + ".nodes[0].image")
    _require(files["assets.ids.json"] == {"events": list(allocations.values())}, "assets.ids.json")
    _require(project["groups"] == {
        "startup": ["game:" + files[_PREFABS[0]]["key"]],
        "onDemand": ["game:" + files[_PREFABS[1]]["key"]],
    }, "groups")


def sample_files(repo: Path) -> dict[str, bytes]:
    """Return only the seven project files, keyed relative to the project root."""
    root = Path(repo).resolve()
    spec = _read(root, _SPEC)
    try:
        text = spec.decode("utf-8")
        blocks = re.findall(r"^\x60{3}json[ \t]*\r?\n(.*?)^\x60{3}[ \t]*\r?$", text, re.M | re.S)
        _require(len(blocks) == 1, "JSON block")
        files = json.loads(blocks[0], object_pairs_hook=_unique, parse_constant=_number, parse_float=_number)
        _check_map(files)
        result = {name: (json.dumps(obj, ensure_ascii=False, indent=2, allow_nan=False) + "\n").encode("utf-8")
                  for name, obj in files.items()}
    except (ValueError, RecursionError) as exc:
        raise ValueError(f"{_SPEC}: {exc}") from exc
    png = _read(root, _PNG)
    if sha256(png).hexdigest() != "de11064a1fe6798bb786999d9c0ed73dc92aa15971772899eaebf7df62bb1fe0":
        raise ValueError(f"{_PNG}: V05 image digest mismatch")
    entry = _read(root, _ENTRY)
    try:
        source = entry.decode("utf-8")
    except UnicodeError as exc:
        raise ValueError(f"{_ENTRY}: invalid UTF-8") from exc
    includes = re.findall(r"^[ \t]*#[ \t]*include\b([^\r\n]*)", source, re.M)
    allowed = {"<nova/runtime.hpp>", "<stdio.h>", "<stdlib.h>", "<thread>"}
    if (not re.search(r"\bint\s+main\s*\(", source) or "\0" in source
            or "<nova/runtime.hpp>" not in [item.strip() for item in includes]
            or any(item.strip() not in allowed for item in includes)):
        raise ValueError(f"{_ENTRY}: expected the standalone Runtime consumer with only public includes")
    result["art/blade.png"] = png
    result["src/game.cpp"] = entry
    return result
