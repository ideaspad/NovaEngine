"""Capture or replay task 13 Web shipping link evidence from two pinned builds.

The LLD map describes the link before post-processing. Its offsets do not
address deployed bytes. Only module tables establish imports and exports.
This tool never executes the application or decides a release gate.
"""
from __future__ import annotations

import argparse
from hashlib import sha256
import json
from pathlib import Path
import re
import sys

PLATFORM = Path(__file__).resolve().parents[1]
ROOT = PLATFORM.parents[2]
sys.path[:0] = [str(PLATFORM.parent / "audit"), str(ROOT / "tools/project_builder")]
from check_binary_surface import parse_wasm
from nova_builder import platform as builder


HOST = ("NovaWebStart", "NovaWebTick", "NovaWebStop")
SYMBOLS = (*HOST, "NovaLangBind")
INPUT_SUFFIXES = tuple(f":({name})" for name in SYMBOLS)
MAPS = {"native": "cmake/nova.map", "managed": "cmake/app/nova.map"}
SECTION = re.compile(r"\s*-\s+([0-9a-f]+)\s+([0-9a-f]+) ([A-Z][A-Z_]*(?:\(.*\))?)")
ROW = re.compile(r"\s*-\s+([0-9a-f]+)\s+([0-9a-f]+)\s+(.+)")
require = builder._check


def parse_map(text: str, language: str) -> dict:
    """Require each exact LLD CODE symbol and its immediately preceding input row."""
    lines = text.splitlines()
    require(lines and lines[0].split() == "Addr Off Size Out In Symbol".split(), "unexpected LLD map header")
    host = "sdk/nova_web_bridge.a(host.cpp.o)" if language == "managed" else "CMakeFiles/nova.dir/host.cpp.o"
    prefix = "sdk/" if language == "managed" else "sdk/language/lib/"
    binding = prefix + "libnova_language.a(language.cpp.o)"
    found = {}
    code = None
    pending = set()
    section = None
    for index, line in enumerate(lines):
        header = SECTION.fullmatch(line)
        if header:
            section = header[3]
            if section == "CODE":
                require(code is None, "duplicate CODE section")
                start = int(header[1], 16)
                code = start, start + int(header[2], 16)
            continue
        if line.endswith(INPUT_SUFFIXES):
            pending.add(index)
            continue
        if not line.endswith(SYMBOLS):
            continue
        symbol_row = ROW.fullmatch(line)
        if not symbol_row or symbol_row[3] not in SYMBOLS:
            continue
        name = symbol_row[3]
        require(section == "CODE" and name not in found, f"duplicate or misplaced symbol {name}")
        origin = ROW.fullmatch(lines[index - 1])
        require(index - 1 in pending and origin and origin.groups()[:2] == symbol_row.groups()[:2],
                f"unpaired symbol {name}")
        pending.remove(index - 1)
        expected = (binding if name == "NovaLangBind" else host) + f":({name})"
        source = origin[3].replace("\\", "/")
        require(source == expected or source.endswith("/" + expected), f"wrong input object for {name}")
        offset, size = int(origin[1], 16), int(origin[2], 16)
        require(size > 0 and code[0] <= offset and offset + size <= code[1], f"invalid CODE range for {name}")
        for other in found.values():
            require(offset + size <= other["offset"] or other["offset"] + other["bytes"] <= offset,
                    f"overlapping link ranges for {name}")
        found[name] = {"offset": offset, "bytes": size, "inputSuffix": expected.split(":(")[0]}
    require(not pending, "unpaired link input")
    require(found.keys() == set(SYMBOLS), f"missing symbol rows: {sorted(set(SYMBOLS) - found.keys())}")
    return found


def wasm_record(data: bytes, pin: str) -> dict:
    require(sha256(data).hexdigest() == pin, "WASM digest mismatch")
    info = parse_wasm(data)
    require(info.arch == "wasm32" and len(info.exports) == len(set(info.exports)), "unexpected Web module")
    return {"sha256": pin, "bytes": len(data), "imports": list(info.imports), "exports": list(info.exports)}


def inspect(folder: Path, pin: str, language: str) -> tuple[dict, dict]:
    builder._plain(folder)
    builder._plain(folder / "receipt.json")
    receipt = builder._read(folder / "receipt.json", pin)
    require((receipt["target"], receipt["profile"], receipt["language"]) == ("web", "shipping", language),
            f"expected a shipping Web {language} package")
    builder._deployment(folder / "app", receipt)
    inputs = receipt["inputs"]
    builder._match(builder._files(folder / "src"), inputs["sources"], folder / "src")
    require(receipt["map"] == MAPS[language], "unexpected link map path")
    path = folder / "work"
    builder._plain(path)
    for part in MAPS[language].split("/"):
        path /= part
        builder._plain(path)
    raw = path.read_bytes()
    require(sha256(raw).hexdigest() == receipt["mapSha256"], "link map digest mismatch")
    defined = parse_map(raw.decode("utf-8"), language)
    modules = {}
    for name, digest in sorted(receipt["files"].items()):
        if name.endswith(".wasm"):
            modules[name] = wasm_record((folder / "app" / name).read_bytes(), digest)
    primary = "nova.wasm" if language == "native" else next(
        name for name in modules if name.startswith("_framework/dotnet.native."))
    exports = set(modules[primary]["exports"])
    if language == "native":
        require(set(HOST) <= exports, "missing native Web host exports")
    require(not any(item.rsplit(".", 1)[-1] in SYMBOLS for item in modules[primary]["imports"]),
            "local Web entrypoints unexpectedly imported")
    proof = {
        "receiptPin": pin, "buildId": receipt["buildId"], "primaryModule": primary, "modules": modules,
        "linkMap": {"path": MAPS[language], "sha256": receipt["mapSha256"],
                    "offsetSpace": "lld-link-output", "symbols": defined},
        "notExportedByPrimary": sorted(set(defined) - exports),
    }
    common = {key: inputs[key] for key in ("kit", "sdkSha256", "languageBuildId", "project", "sources", "content")}
    common["archives"] = receipt["archives"]
    return proof, common


def capture(native: tuple[Path, str], managed: tuple[Path, str]) -> dict:
    left, identity = inspect(*native, "native")
    right, peer = inspect(*managed, "managed")
    require(identity == peer, "different kit, source, SDK, archive or content inputs")
    return {
        "schema": "nova.platform.web.link_evidence.v1", "target": "web", "profile": "shipping",
        "execution": "not_run", "releaseGateEvaluated": False,
        "kit": identity["kit"], "sdkSha256": identity["sdkSha256"],
        "native": left, "managed": right,
    }


def save(proof: dict, path: Path, packages: list[Path]) -> str:
    destination = path.resolve()
    for folder in (ROOT, *packages):
        require(not destination.is_relative_to(folder.resolve()), "report must be outside source and packages")
    raw = builder._canonical(proof) + b"\n"
    with path.open("xb") as stream:
        stream.write(raw)
    return sha256(raw).hexdigest()


def replay(proof: dict, path: Path, pin: str) -> None:
    builder._plain(path)
    raw = path.read_bytes()
    require(sha256(raw).hexdigest() == pin, "report digest mismatch")
    require(raw == builder._canonical(proof) + b"\n", "link evidence differs from the pinned packages")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    for variant in ("native", "managed"):
        parser.add_argument("--" + variant, required=True, nargs=2, metavar=("PACKAGE", "RECEIPT_SHA256"))
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--out", type=Path, help="new external JSON report")
    mode.add_argument("--replay", nargs=2, metavar=("REPORT", "SHA256"))
    args = parser.parse_args()
    try:
        native = Path(args.native[0]), args.native[1]
        managed = Path(args.managed[0]), args.managed[1]
        proof = capture(native, managed)
        if args.out:
            pin = save(proof, args.out, [native[0], managed[0]])
        else:
            pin = args.replay[1]
            replay(proof, Path(args.replay[0]), pin)
    except (ValueError, OSError, KeyError, TypeError, AttributeError) as exc:
        parser.error(str(exc))
    print(json.dumps({"status": "MATCHED", "execution": "not_run", "reportSha256": pin}, sort_keys=True))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
