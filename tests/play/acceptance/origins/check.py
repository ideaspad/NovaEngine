"""PLCASE-01. Compare one unedited project to its independent offline record."""
import argparse
from hashlib import sha256
import json
from pathlib import Path
import re
import stat
import struct
import sys


# Review these LF-normalized documents separately from the candidate project.
PINS = {
    "starfall": "8100a71ed0624fe73d4972cb49fe3951d5353682c0d478de47675c820d364496",
    "starport": "79dfdef8bcaf347e0eeccfe54573b017766cc1e8f328eef4c70a5272f542541e",
}


class Mismatch(Exception):
    def __init__(self, code, reason):
        self.code = code
        super().__init__(reason)


def require(condition, code, reason):
    if not condition:
        raise Mismatch(code, reason)


def digest(data):
    return sha256(data).hexdigest()


def table_digest(values):
    return digest(json.dumps(values, sort_keys=True, separators=(",", ":")).encode())


def local(path, *, directory=False):
    info = path.lstat()
    regular = stat.S_ISDIR(info.st_mode) if directory else stat.S_ISREG(info.st_mode) and info.st_nlink == 1
    reparse = getattr(info, "st_file_attributes", 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT
    require(regular and not reparse, "linked_or_special_input", str(path))


def read(path, limit=1024 * 1024):
    local(path)
    with path.open("rb") as stream:
        data = stream.read(limit + 1)
    require(0 < len(data) <= limit, "input_size", str(path))
    return data


def fixture(game):
    path = Path(__file__).with_name(game + ".json")
    data = read(path).replace(b"\r\n", b"\n")
    record = json.loads(data)
    permission = record.get("permission") if isinstance(record, dict) else None
    for key in ("scope", "basis", "artworkBasis", "externalDistribution"):
        value = permission.get(key) if isinstance(permission, dict) else None
        require(isinstance(value, str) and value.strip(), "permission_missing", f"{path.name}: permission.{key}")
    require(digest(data) == PINS[game], "fixture_mismatch", path.name)
    return record


def inventory(root, expected):
    # Only descend into the five known directories, including the project root.
    folders = {"", "Assets", "Assets/p", "Assets/q", "Scripts"}
    found = set()
    for folder in sorted(folders):
        parent = root / folder
        local(parent, directory=True)
        for item in sorted(parent.iterdir()):
            name = item.relative_to(root).as_posix()
            if name not in folders:
                require(name in expected, "unexpected_input", name)
                found.add(name)
    missing = sorted(expected - found)
    require(not missing, "missing_input", ", ".join(missing))


def check_project(root, record):
    game = record["game"]
    inputs = record["offlineInputs"]
    text = record["projectLfSha256"] | record["sourceLfSha256"]
    images = {f"Assets/{theme}/{slot['name']}.png": slot[theme]["pngSha256"]
              for theme in inputs["themes"] for slot in record["textures"]}
    inventory(root, set(text) | set(images))
    raw = {}
    for name, pin in text.items():
        data = read(root / name)
        if name == "nova.project.json":
            app = json.loads(data)
            require(app["namespace"] == game, "wrong_game", name)
            require(app["application"]["orientation"] == inputs["orientation"], "wrong_orientation", name)
            require(app["textures"]["slots"] == [slot["name"] for slot in record["textures"]],
                    "slot_order", name)
        actual = digest(data.replace(b"\r\n", b"\n"))
        require(actual == pin, "text_mismatch", f"{name}: expected LF SHA-256 {pin}, got {actual}")
        raw[name] = digest(data)
    for name, pin in images.items():
        actual = digest(read(root / name))
        require(actual == pin, "image_mismatch", f"{name}: expected {pin}, got {actual}")
    return {
        "game": game,
        "baseline": record["revision"][:7],
        "revision": record["revision"],
        "fixtureSha256": PINS[game],
        "projectSha256": table_digest(raw | images),
        "sourceSha256": {name: raw[name] for name in record["sourceLfSha256"]},
        "projectFilesSha256": {name: raw[name] for name in record["projectLfSha256"]},
        "lineEndingDifferences": sorted(name for name in raw if raw[name] != text[name]),
        "entry": inputs["entry"],
        "orientation": inputs["orientation"],
        "themes": inputs["themes"],
        "pngCount": len(images),
        "permission": record["permission"],
    }


def theme_pixels(app, theme, receipt, record):
    """Bind catalog IDs and NBL1 pixel bodies to the original PNGs, even after repacking."""
    local(app / theme, directory=True)
    catalog = read(app / theme / "catalog.json")
    pack = read(app / theme / "startup.pack", 16 * 1024 * 1024)
    pin = digest(catalog)
    require(pin == receipt["files"][theme + "/catalog.json"] == receipt["content"][theme]["contentRevision"]
            and digest(pack) == receipt["files"][theme + "/startup.pack"], "content_mismatch", theme)
    assets = json.loads(catalog)["assets"]
    preview = record["offlineInputs"]["previewGuid"]
    require(set(assets) == {slot["guid"] for slot in record["textures"]} | {preview}
            and assets[preview]["key"] == record["game"] + ":hangar/preview", "catalog_mismatch", theme)
    for slot in record["textures"]:
        guid = slot["guid"]
        item = assets[guid]
        key = record["game"] + ":art/" + slot["name"]
        width, height = slot["size"]
        slices = [{"localId": "1", "name": "full", "rect": [0, 0, width, height]}] if slot["slot"] == 1 else []
        offset = item["offset"]
        label = f"{theme}/{key} ({guid})"
        require(item["key"] == key and item["type"] == "Texture" and item["pack"] == "startup"
                and (item["width"], item["height"]) == (width, height) and item["slices"] == slices
                and type(offset) is int and 0 <= offset <= len(pack) - 40, "catalog_mismatch", label)
        # NBL1 common header, Texture table, then 24 bytes per slice before the RGBA8 rows.
        header = struct.unpack_from("<4sHHQQIIII", pack, offset)
        size = width * height * 4
        start = offset + 40 + 24 * len(slices)
        require(header == (b"NBL1", 1, 1, int(guid, 16), item["size"], width, height, len(slices), size)
                and digest(pack[start:start + size]) == slot[theme]["rgbaSha256"], "pixels_mismatch", label)
    return pin


def check_package(root, pin, kit_pin, record, project):
    """Correlate a trusted build receipt with this game. Run nova.py verify separately."""
    local(root, directory=True)
    data = read(root / "receipt.json")
    require(digest(data) == pin, "receipt_mismatch", "receipt.json")
    receipt = json.loads(data)
    inputs = receipt["inputs"]
    require(inputs["kit"] == kit_pin, "kit_mismatch", "inputs.kit")
    require(receipt["schema"] == "nova.platform.app.v1" and receipt["entry"] == "NovaGame.exe"
            and inputs["target"] == receipt["target"] == "windows"
            and inputs["language"] == receipt["language"] == "managed"
            and inputs["profile"] == receipt["profile"] in ("development", "shipping"),
            "wrong_package", "expected a Windows managed player")
    scripts = {name.removeprefix("Scripts/"): value for name, value in project["sourceSha256"].items()}
    marker = f"Game.{project['orientation'].title()}.cs"
    shared = {marker, "project.cpp", "project.h", "Nova.Game.cs", "Nova.UI.cs", "Nova.Vfx.cs"}
    assembly = inputs["project"]
    require(isinstance(assembly, dict) and set(assembly) == set(scripts) | shared,
            "package_sources", "inputs.project")
    sources = inputs["sources"]
    require(isinstance(sources, dict) and {k.removeprefix("project/"): v for k, v in sources.items()
                                         if k.startswith("project/")} == assembly,
            "package_sources", "inputs.sources")
    for name, value in scripts.items():
        require(assembly[name] == value, "package_sources", name)
    require(inputs["content"] == receipt["content"] and set(inputs["content"]) == set(project["themes"]),
            "content_mismatch", "inputs.content")
    app = root / "app"
    local(app, directory=True)
    for name in ("NovaGame.exe", "Game.dll"):
        require(digest(read(app / name, 32 * 1024 * 1024)) == receipt["files"][name], "binary_mismatch", name)
    catalogs = {theme: theme_pixels(app, theme, receipt, record) for theme in project["themes"]}
    return {
        "profile": receipt["profile"], "kitPin": kit_pin, "sdkSha256": inputs["sdkSha256"],
        "receiptSha256": pin, "buildId": receipt["buildId"], "dotnetSdk": inputs["tools"]["dotnetSdk"],
        "toolsSha256": table_digest(inputs["tools"]), "hostSha256": receipt["files"]["NovaGame.exe"],
        "gameSha256": receipt["files"]["Game.dll"], "catalogSha256": catalogs,
    }


class Parser(argparse.ArgumentParser):
    def error(self, message):
        raise Mismatch("arguments", message)


class Once(argparse.Action):
    def __call__(self, parser, namespace, values, option_string=None):
        if getattr(namespace, self.dest, None) is not None:
            parser.error(f"{option_string} can only be specified once")
        setattr(namespace, self.dest, values)


def main():
    parser = Parser(description=__doc__, allow_abbrev=False)
    parser.add_argument("--game", action=Once, required=True, choices=PINS, type=str.lower)
    parser.add_argument("--project", action=Once, required=True, type=Path)
    parser.add_argument("--package", action=Once, type=Path)
    parser.add_argument("--pin", action=Once, help="trusted SHA-256 of receipt.json")
    parser.add_argument("--kit-pin", action=Once, help="trusted SHA-256 of kit/kit.json")
    args = parser.parse_args()
    if any(x is not None for x in (args.package, args.pin, args.kit_pin)):
        require(args.package and all(re.fullmatch("[a-f0-9]{64}", x or "") for x in (args.pin, args.kit_pin)),
                "arguments", "provide --package, --pin and --kit-pin together, with lowercase SHA-256 values")
    record = fixture(args.game)
    result = check_project(args.project, record)
    if args.package:
        result["package"] = check_package(args.package, args.pin, args.kit_pin, record, result)
    print(json.dumps({"ok": True, "stage": "origin", "result": result}))


if __name__ == "__main__":
    try:
        main()
    except (Mismatch, OSError, ValueError, TypeError, KeyError, RecursionError) as exc:
        print(json.dumps({"ok": False, "stage": "origin", "error": {
            "code": getattr(exc, "code", "invalid_input"), "reason": str(exc),
        }}))
        sys.exit(2)
