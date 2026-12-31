"""Prepare and replay the four V05 inputs for the iOS Metal sample. No Apple tools required."""
from __future__ import annotations

import argparse
import json
from pathlib import Path
import shutil
import struct
import sys
import zlib

ROOT = Path(__file__).resolve().parents[4]
for directory in ("tools/project_builder", "tools/asset_baker", "tests/library/build"):
    sys.path.insert(0, str(ROOT / directory))

from nova_builder import library_project, platform
from project_fixture import write_project

PROFILES = {"development": 1, "shipping": 3}
PROJECT = ROOT / "tests/library/platform/project"


def stage_baker_tools(destination: Path) -> Path:
    for rel, source in (
        ("share/NovaModules/generate.py", "engine/bridges/registration/generate.py"),
        ("share/NovaMetadata/library_metadata.py", "tools/binding_generator/library_metadata.py"),
    ):
        dst = destination / rel
        dst.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(ROOT / source, dst)
    return destination


def _green_png() -> bytes:
    """Keep the 4x4 green Q fixture used for the 13 cross-target cook replay."""
    def chunk(tag: bytes, data: bytes) -> bytes:
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data))

    ihdr = struct.pack(">IIBBBBB", 4, 4, 8, 6, 0, 0, 0)
    row = b"\x00" + b"\x00\xff\x00\xff" * 4
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", ihdr)
            + chunk(b"IDAT", zlib.compress(row * 4, level=6)) + chunk(b"IEND", b""))


def cook_pairs(work: Path, tools: Path, *, target: str = "ios") -> dict:
    """Use the same source and cooker for the handoff and the offline integration tests."""
    projects = {slot: write_project(work / f"v05_{target}_{slot}") for slot in ("p", "q")}
    (projects["q"] / "art/blade.png").write_bytes(_green_png())
    cooked = {}
    for profile, abi in PROFILES.items():
        cooked[profile] = {}
        for slot, project in projects.items():
            out = work / f"cooked_{target}_{profile}_{slot}"
            receipt = library_project.build_project(
                project, out, target=target, tools=tools, cache=work / f"baker_cache_{target}",
                profile=profile, abi=abi,
            )
            folder = out / receipt["directory"]
            cooked[profile][slot] = (folder, platform._sha(folder / "delivery.json"), receipt)
    return cooked


def _project_files() -> dict[str, str]:
    files = platform._files(PROJECT)
    for language in ("native", "managed"):
        platform._check_project(files, language)
    return files


def _manifest(inputs: Path) -> dict:
    files = platform._files(inputs, exclude="content.json")
    project = platform._files(inputs / "project")
    if project != _project_files():
        raise ValueError("iOS project differs from the sample sources")
    profiles = {}
    for profile in PROFILES:
        p, q = inputs / profile / "p", inputs / profile / "q"
        pair = platform._pair(p, files[f"{profile}/p/delivery.json"], q, files[f"{profile}/q/delivery.json"],
                              "ios", profile)
        for slot, item in pair.items():
            library_project.inspect_delivery(inputs / profile / slot, target="ios",
                                            compatibility=item["compatibility"], delivery_sha256=item["delivery"])
        profiles[profile] = pair
    return {"schema": "nova.platform.ios.content.v1", "target": "ios", "files": files, "profiles": profiles}


def verify(inputs: Path, pin: str) -> dict:
    platform._plain(inputs)
    manifest = inputs / "content.json"
    platform._plain(manifest)
    expected = platform._read(manifest, pin)
    actual = _manifest(inputs)
    if expected != actual:
        raise ValueError("iOS content differs from the pinned manifest")
    return {"status": "PASSED_OFFLINE_ONLY", "deviceExecution": "not_run", "contentPin": pin,
            "profiles": actual["profiles"]}


def prepare(out: Path) -> dict:
    output = platform._fresh(out, ROOT)
    work, inputs = output / "work", output / "inputs"
    tools = stage_baker_tools(work / "baker-tools")
    pairs = cook_pairs(work, tools)
    for name in _project_files():
        destination = inputs / "project" / name
        destination.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(PROJECT / name, destination)
    for profile, pair in pairs.items():
        for slot, (directory, _, _) in pair.items():
            shutil.copytree(directory, inputs / profile / slot)
    pin = platform._publish(inputs / "content.json", _manifest(inputs))
    return verify(inputs, pin)


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--out", type=Path, help="New out-of-tree directory for work/ and portable inputs/")
    mode.add_argument("--verify", type=Path, help="Verify an existing inputs/ directory without writing")
    parser.add_argument("--pin", help="Independently recorded SHA-256 of inputs/content.json")
    args = parser.parse_args(argv)
    if (args.verify is not None) != (args.pin is not None):
        parser.error("--verify and --pin must be used together")
    try:
        result = prepare(args.out) if args.out is not None else verify(args.verify, args.pin)
    except (ValueError, OSError, KeyError, TypeError) as error:
        print(f"iOS content check failed: {error}", file=sys.stderr)
        return 1
    print(json.dumps(result, sort_keys=True))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
