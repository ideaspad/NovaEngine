"""Build a real, editable texture-only project with no alternate revision or sample assets."""
import json
from pathlib import Path
import shutil
import struct
import sys
import zlib


ROOT = Path(__file__).resolve().parents[3]
FIRST_GUID = 0x1720000000000001


def generators(tools: Path):
    for name, script in (("NovaModules", ROOT / "engine/bridges/registration/generate.py"),
                         ("NovaMetadata", ROOT / "tools/binding_generator/library_metadata.py")):
        dest = tools / "share" / name
        dest.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(script, dest / script.name)


def texture(red=40):
    """A two-by-two RGBA texture with no slices."""
    def chunk(tag, data):
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data))

    row = b"\0" + bytes([red, 91, 175, 255]) * 2
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", 2, 2, 8, 6, 0, 0, 0))
            + chunk(b"IDAT", zlib.compress(row * 2)) + chunk(b"IEND", b""))


def create_project(project: Path, names=("seed",), namespace="garden"):
    def write(name, value):
        (project / name).write_text(json.dumps(value, indent=2) + "\n", encoding="utf-8")

    art = project / "art"
    art.mkdir(parents=True)
    events = []
    for i, name in enumerate(names):
        key, guid = f"{namespace}:art/{name}", f"{FIRST_GUID + i:016x}"
        (art / f"{name}.png").write_bytes(texture((40 + i) % 256))
        write(f"art/{name}.png.meta", {"guid": guid, "type": "Texture", "key": key})
        events.append({"allocate": guid, "key": key})
    write("assets.ids.json", {"events": events})
    write("nova.project.json", {
        "application": {"language": "C++", "entry": "project.cpp"},
        "host": "default", "modules": ["RuntimeCore", "Resources", "Scene", "Renderer2D"],
        "namespace": namespace, "assetRoots": ["art"], "identityFiles": ["assets.ids.json"],
        "groups": {"startup": [event["key"] for event in events]},
    })
    (project / "project.cpp").write_text("int main() { return 0; }\n", encoding="ascii")


def cook_project(project: Path, tools: Path, output: Path, target="windows", profile="development"):
    for name in ("asset_baker", "project_builder"):
        path = str(ROOT / "tools" / name)
        if path not in sys.path:
            sys.path.insert(0, path)
    from nova_builder.library_project import build_project

    receipt = build_project(project, output, tools=tools, target=target, profile=profile,
                            abi={"development": 1, "shipping": 3}[profile])
    return output / receipt["directory"], receipt["delivery"]["sha256"]
