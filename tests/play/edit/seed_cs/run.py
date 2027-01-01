"""PLEDIT-04. Run RFLOAD-03-STORE plus malformed VFX tokens in a pack-only process.

Use the RFLOAD-03-STORE arguments --dotnet (SDK 10), --types (RFTYPE-03 full
types.json), and --out (fresh external directory). Keep raw tokens intact:
normalizing a malformed number during fixture creation would hide the bug.
"""
import argparse
import json
from pathlib import Path
import sys

ROOT = Path(__file__).resolve().parents[4]
sys.path.insert(0, str(ROOT / "tests/refactor/load/pack/reader"))
try:
    import test_reader as reader
finally:
    del sys.path[0]


def with_number(base, field, token):
    """Recreate a well-formed delivery containing one semantically bad or repaired number."""
    catalog = json.loads(base[reader.INDEX])
    block = catalog["assets"][reader.f.FX_GUID]["document"]
    # The VFX document is last in this fixture. No other block moves.
    start = block["offset"]
    original = base[reader.FIRST][start:]
    reader.check(len(original) == block["size"], "expected terminal VFX block")
    prefix = f'"{field}":'.encode()
    previous = str(json.loads(original)["emitters"][0][field]).encode()
    reader.check(original.count(prefix + previous) == 1, "ambiguous fixture field")
    edited = original.replace(prefix + previous, prefix + token)
    block.update(size=len(edited), sha256=reader.hash_of(edited))
    data = base[reader.FIRST][:start] + edited
    catalog["packs"]["startup"]["size"] = len(data)
    files = reader.rebind({**base, reader.FIRST: data}, catalog)
    return files, edited.index(prefix) + len(prefix)


def exercise(call, put, fixtures, build):
    def open_version(files):
        put(files)
        revision = reader.hash_of(files[reader.INDEX])
        call("open", digest=revision, build=build)
        return revision

    # The shared driver's call() also checks the last committed generation and
    # revision after every failure, including an attempted commit of a bad graph.
    cases = [("seed", bad, fixed)
             for bad in (b"-0", b"-1", b"0.0", b"0e0", b"4294967296")
             for fixed in (b"0", b"4294967295")]
    cases.extend([("count", b"-0", b"0"), ("lifetimeMs", b"-0", b"1"), ("capacity", b"-0", b"1")])
    for field, bad, fixed in cases:
        files, offset = with_number(fixtures["A"], field, bad)
        open_version(files)
        for mode in ("startup", "complete"):
            result = call(mode, "invalid_emitter_parameter")
            reader.check((result["file"], result["path"], result["offset"]) ==
                         (f"assets/{reader.f.FX_GUID}.json", f"/emitters/0/{field}", offset),
                         (mode, field, bad, result))
            call("commit", "no_candidate")
        files, _ = with_number(fixtures["A"], field, fixed)
        revision = open_version(files)
        call("startup")
        call("complete")
        reader.check(call("commit")["revision"] == revision, (field, fixed, "recovery failed"))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("out", "dotnet", "types"):
        parser.add_argument("--" + name, type=Path, required=True)
    reader.run(**vars(parser.parse_args()), extra_cases=exercise)
