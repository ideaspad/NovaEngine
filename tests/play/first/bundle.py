"""Assemble a detached S1 check for two exported trial players. Never starts a game."""
import argparse
from hashlib import sha256
import json
import os
from pathlib import Path
import sys
from tempfile import TemporaryDirectory
from zipfile import ZIP_DEFLATED, ZipFile, ZipInfo


HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
sys.path.insert(0, str(HERE))
import offline
from offline import GAMES, digest, regular, require


NAME = "Nova-Offline-S1"


def runner(pins):
    for name in ("play.py", "desktop.py", "frames.py"):
        yield "acceptance/" + name, HERE.parent / "acceptance" / name, None
    yield "acceptance/evidence.py", ROOT / "tests/library/platform/windows/evidence.py", None
    yield "first/offline.py", HERE / "offline.py", None
    for template, name in (("verify.py.in", "verify.py"), ("OFFLINE.md", "README.md")):
        text = (HERE / template).read_text(encoding="utf-8")
        for game, pin in pins.items():
            token = f"@{game}@"
            require(text.count(token) == 1, f"missing or repeated {token} in {template}")
            text = text.replace(token, pin)
        yield name, text.encode(), None


def inputs(players, pins):
    identities = {game: offline.inspect(game, root, pins[game], "changed") for game, root in players.items()}
    offline._check_pair(*identities.values())
    yield from runner(pins)
    for game, root in players.items():
        receipt = root / "receipt.json"
        # Only include paths selected by the shipping receipt and the two checked notices.
        raw = receipt.read_bytes()
        require(sha256(raw).hexdigest() == pins[game], f"changed receipt for {game}")
        manifest = {"app/" + rel: h for rel, h in json.loads(raw)["files"].items()}
        manifest.update(identities[game]["licenses"])
        manifest["receipt.json"] = pins[game]
        for rel, checksum in manifest.items():
            yield f"{game}-Player/{rel}", root / rel, checksum


def build(players, pins, out):
    require(not os.path.lexists(out), f"use a fresh output directory: {out}")
    for root in (ROOT, *players.values()):
        require(not out.is_relative_to(root) and not root.is_relative_to(out), f"output overlaps {root}")
    for parent in out.parents:
        for marker in ("nova.project.json", "receipt.json", "kit.json", "sdk.json", ".git"):
            require(not (parent / marker).exists(), f"output inside project or installation: {parent}")
    entries = sorted(inputs(players, pins), key=lambda item: item[0].casefold())
    require(len({name.casefold() for name, _, _ in entries}) == len(entries), "duplicate archive member")
    out.parent.mkdir(parents=True, exist_ok=True)
    with TemporaryDirectory(dir=out.parent) as temp:
        stage = Path(temp) / "transfer"
        stage.mkdir()
        archive = stage / (NAME + ".zip")
        with ZipFile(archive, "x") as package:
            for name, source, expected in entries:
                if isinstance(source, Path):
                    regular(source, False)
                    data = source.read_bytes()
                else:
                    data = source
                if expected is not None:
                    require(sha256(data).hexdigest() == expected, f"changed player file: {name}")
                # Stable archive order and metadata, independent of checkout and build time.
                entry = ZipInfo(NAME + "/" + name, (2026, 12, 31, 0, 0, 0))
                entry.create_system, entry.external_attr = 0, 0x20
                package.writestr(entry, data, compress_type=ZIP_DEFLATED, compresslevel=6)
        checksum = digest(archive)
        require(not os.path.lexists(out), f"output appeared during packaging: {out}")
        stage.rename(out)
    return dict(archive=str(out / archive.name), sha256=checksum, files=len(entries), receipts=pins)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    for key in GAMES:
        parser.add_argument("--" + key.lower(), type=Path, required=True)
        parser.add_argument("--" + key.lower() + "-pin", required=True)
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args(argv)
    try:
        players = {game: offline._directory(getattr(args, game.lower())) for game in GAMES}
        pins = {game: getattr(args, game.lower() + "_pin") for game in GAMES}
        result = build(players, pins, offline._directory(args.out))
    except (OSError, ValueError, KeyError, IndexError, AttributeError, TypeError, RecursionError) as error:
        print(json.dumps(dict(ok=False, stage="bundle", error=dict(code="bundle_failed", reason=str(error)))))
        return 2
    print(json.dumps(dict(ok=True, stage="bundle", result=result)))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
