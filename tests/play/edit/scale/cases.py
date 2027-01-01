"""Source-only PLEDIT-03 cases. The sole writer owns fresh copies of both projects."""
from dataclasses import dataclass
from hashlib import sha256
import json
import os
from pathlib import Path


@dataclass(frozen=True)
class Game:
    name: str
    scene: str
    prefab: str
    prefix: str
    field: str
    original: int
    edited: int

    @property
    def guid(self):
        return "c" + self.prefix + "000000000001"

    @property
    def field_path(self):
        return ("children", 0, "components", 0, "fields", self.field)


GAMES = (Game("starfall", "hangar", "ship", "211", "speed", 40, 60),
         Game("starport", "port", "launch", "222", "width", 378, 388))
COUNTS = (0, 100, 1000, 4000)
EXTRA = "Assets/extra/"
INACTIVE = EXTRA + "f0.json"
SCENE_LINK = ("children", 0, "prefab")


def check(condition, message):
    if not condition:
        raise AssertionError(message)


def pointer(path):
    return "".join("/" + str(part).replace("~", "~0").replace("/", "~1") for part in path)


def encode(obj):
    return json.dumps(obj, ensure_ascii=False, separators=(",", ":"), allow_nan=False).encode()


def verified(build, manifest, name):
    data = (build / name).read_bytes()
    check(sha256(data).hexdigest() == manifest["files"][name], f"preview build drift: {name}")
    return data


def digest(hashes):
    # Match PreviewSnapshot.Digest without re-reading files between samples.
    total = sha256()
    for name in sorted(hashes):
        total.update(name.encode() + b"\0" + bytes.fromhex(hashes[name]))
    return total.hexdigest()


class Fixture:
    def __init__(self, root: Path, game: Game, count: int, build: Path, manifest: dict):
        self.root = root
        self.game = game
        self.scene = f"Assets/{game.scene}.json"
        self.prefab = f"Assets/{game.prefab}.json"
        self.sizes = {}
        self.hashes = {}
        root.mkdir()
        (root / "Assets").mkdir()
        for name in ("nova.project.json", "types.json", self.scene, self.prefab):
            self.write(name, verified(build, manifest, "project/" + name))
        ledger = verified(build, manifest, "project/assets.ids.json")
        if count:
            (root / EXTRA).mkdir()
            ids = json.loads(ledger)
            for i in range(count):
                guid, key = f"{2**60 + i:016x}", f"extra/f{i}"
                # One unreferenced sibling carries a real project field for
                # the stale-index counterexample after the ordinary samples.
                if i == 0:
                    prefab = json.loads((root / self.prefab).read_bytes())
                    prefab.update(guid=guid, key=key)
                else:
                    prefab = dict(schemaVersion=1, type="Prefab", guid=guid, key=key, children=[])
                self.write(f"Assets/{key}.json", encode(prefab))
                ids["events"].append(dict(allocate=guid, key=f"{game.name}:{key}",
                                          locals=["9", "11"] if i == 0 else []))
            ledger = encode(ids)
        self.write("assets.ids.json", ledger)

    def write(self, name, raw):
        (self.root / name).write_bytes(raw)
        self.sizes[name] = len(raw)
        self.hashes[name] = sha256(raw).hexdigest()

    def replace(self, name, path, value, *, preserve_time=False):
        from nova_baker.source_json import parse
        file = self.root / name
        before = file.stat()
        data = parse(file.read_bytes()).replace(path, encode(value)).raw
        self.write(name, data)
        if preserve_time:
            check(before.st_size == len(data), "ordinary edit must keep byte length")
            os.utime(file, ns=(before.st_atime_ns, before.st_mtime_ns))
            check(file.stat().st_mtime_ns == before.st_mtime_ns, "mtime changed")

    def steps(self):
        # (sample label, requested index drop, expected active value, expected error)
        game = self.game
        yield "open", True, game.original, None
        self.replace(self.prefab, game.field_path, game.edited, preserve_time=True)
        yield "edit", False, game.edited, None
        yield "drop-index", True, game.edited, None

        self.replace(self.prefab, game.field_path, -1)
        bad = ("field_out_of_range", self.prefab, pointer(game.field_path))
        yield "bad-value", False, game.edited, bad
        yield "bad-value-full", True, game.edited, bad
        self.replace(self.prefab, game.field_path, game.original)
        yield "fix-value", False, game.original, None
        yield "fix-value-full", True, game.original, None

        moved = f"Assets/moved-{game.prefab}.json"
        (self.root / self.prefab).rename(self.root / moved)
        self.hashes[moved] = self.hashes.pop(self.prefab)
        self.sizes[moved] = self.sizes.pop(self.prefab)
        self.prefab = moved
        yield "move", False, game.original, None
        yield "move-full", True, game.original, None

        key = SCENE_LINK + ("key",)
        self.replace(self.scene, key, "missing")
        bad = ("missing_target", self.scene, pointer(SCENE_LINK))
        yield "bad-edge", False, game.original, bad
        yield "bad-edge-full", True, game.original, bad
        # Qualify the repaired link. Restoring the exact previous bytes would
        # allow reuse of the old snapshot without ever exercising rebinding.
        self.replace(self.scene, key, f"{game.name}:{game.prefab}")
        yield "fix-edge", False, game.original, None
        yield "fix-edge-full", True, game.original, None
        self.replace(self.prefab, game.field_path, game.edited, preserve_time=True)
        yield "edit-moved", False, game.edited, None
        yield "edit-moved-full", True, game.edited, None

        if INACTIVE in self.hashes:
            invalid = -1 if game.name == "starfall" else -10
            self.replace(INACTIVE, game.field_path, invalid, preserve_time=True)
            bad = ("field_out_of_range", INACTIVE, pointer(game.field_path))
            yield "inactive-drift", False, game.edited, bad
            yield "inactive-drift-full", True, game.edited, bad
            self.replace(INACTIVE, game.field_path, game.edited, preserve_time=True)
            yield "fix-inactive", False, game.edited, None
            yield "fix-inactive-full", True, game.edited, None
