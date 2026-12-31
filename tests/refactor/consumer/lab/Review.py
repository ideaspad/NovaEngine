"""Verify the bundled StarlightShop 1 -> 0.5 exercise against a preselected scope.

Use --example for the two included recordings, or pass --before DIR SHA256
and --after DIR SHA256 for two new Play.cmd --out directories. Each SHA256
is for play.json in that directory. The scope verdict concerns the initial
image. All ten states, receipts and readbacks on each side must match first.
"""

from hashlib import sha256
import importlib.util
import json
from pathlib import Path
import stat
import sys


HERE = Path(__file__).resolve().parent
# An unpacked copy keeps its dependencies relative to this file, regardless of
# the working directory. Never import code from an input recording.
LIB = HERE.parents[3] if HERE.parts[-4:] == ("tests", "refactor", "consumer", "lab") else HERE
SPEC = importlib.util.spec_from_file_location("starlight_scope", LIB / "tests/refactor/consumer/portable/scope.py")
scope = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(scope)
run = scope.run
require = run.require

# source02, b03. Each Play manifest also pins its ten uncompressed RGBA files.
SAMPLES = (
    ("A", "553df4b5905b3fa07204776af7e5e7542c16e919b44f91689557c08d9659f7c8"),
    ("B", "666b16b21597ae3865b2e36601f267f370a7ac08f8149a774e2034b96f00f414"),
)
PIXELS = 960 * 540 * 4
FILES = {"play.json", *(name + ".rgba" for name in run.PLAY_FRAMES)}
VARIABLE = {"beginQpc", "endQpc", "vendor", "adapter"}


def recording(folder, pin, reference=None):
    """Bound reads to the exact Play format. Validate even the last readback."""
    folder = Path(folder).absolute()
    require(folder.resolve(strict=True) == folder and folder.is_dir(), "expected direct Play directory")
    entries = {item.name: item.lstat() for item in folder.iterdir()}
    require(set(entries) == FILES, "expected play.json and ten Play readbacks")
    for name, info in entries.items():
        require(stat.S_ISREG(info.st_mode) and info.st_nlink == 1
                and not getattr(info, "st_file_attributes", 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT,
                f"expected regular file: {name}")
    manifest = scope.read(folder / "play.json", 1 << 20)
    require(sha256(manifest).hexdigest() == pin.lower(), "wrong play.json SHA-256")
    doc = run.decode(manifest)
    scope.replay_shape(doc)
    previous = None
    for i, row in enumerate(doc["frames"]):
        name = row["name"]
        receipt = row["receipt"]
        require(type(receipt) is dict and VARIABLE <= receipt.keys()
                and all(type(v) is int and 0 <= v < 2**64 for v in receipt.values()),
                f"{name}: invalid receipt")
        previous = run.receipt(row, "source", previous)
        if reference is not None:
            # Device models and QPC ticks may vary. Check stability and order
            # above, then compare every other field with type-sensitive JSON.
            expected = reference["frames"][i]
            fixed = dict(receipt, **{k: expected["receipt"][k] for k in VARIABLE})
            require(run.encode(dict(row, receipt=fixed)) == run.encode(expected),
                    f"{name}: expected the recorded state, receipt and image for this exercise")
        raw = scope.read(folder / row["file"], PIXELS)
        require(len(raw) == PIXELS and sha256(raw).hexdigest() == row["sha256"],
                f"{name}: wrong readback bytes or SHA-256")
    return doc


def review(root, before, after, target):
    samples = [(root / "Samples" / name, pin) for name, pin in SAMPLES]
    originals = [recording(*sample) for sample in samples]
    if before is None:
        kind, pair = "sample", samples
    else:
        kind, pair = "capture", (before, after)
        sessions = {doc["session"] for doc in originals}
        for (folder, pin), reference in zip(pair, originals, strict=True):
            doc = recording(folder, pin, reference)
            require(doc["session"] not in sessions, "use fresh, independent Play sessions")
            sessions.add(doc["session"])
    result = scope.compare(*pair, target)
    return dict(result, input=kind, frames=sum(len(d["frames"]) for d in originals),
                inputs=sum(len(d["inputs"]) for d in originals))


def main(argv=None, *, root=None):
    parser = scope.Parser(description=__doc__, allow_abbrev=False)
    parser.add_argument("--example", action="count", default=0, help="check the included sample recordings")
    for name in ("--before", "--after"):
        parser.add_argument(name, action="append", nargs=2, metavar=("DIR", "SHA256"))
    parser.add_argument("--scope", required=True, action="append", choices=scope.SCOPES)
    try:
        args = parser.parse_args(argv)
        require(len(args.scope) == 1, "choose exactly one scope")
        if args.example:
            require(args.example == 1 and not (args.before or args.after), "use --example alone with --scope")
            before = after = None
        else:
            require(args.before and args.after and len(args.before) == len(args.after) == 1,
                    "provide --example or one --before and one --after")
            before, after = args.before[0], args.after[0]
        result = review(HERE if root is None else Path(root), before, after, args.scope[0])
    except (OSError, ValueError, TypeError, KeyError, RecursionError, OverflowError, RuntimeError) as error:
        print(json.dumps(dict(matches=False, error=str(error) or "invalid Play recording")))
        return 2
    print(json.dumps(result, sort_keys=True))
    return 0 if result["matches"] else 1


if __name__ == "__main__":
    sys.exit(main())
