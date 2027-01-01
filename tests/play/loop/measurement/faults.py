"""Reproduce ordering and counter failures on a disposable copy of a real report."""
import argparse
from pathlib import Path
import shutil
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
from metrics import Difference, HEADER, SPRITE, digest, require, split_frames
from run import reserve, save, verify


def swap_adjacent(raw, frame, index, tags):
    blocks = list(split_frames(raw))
    block = blocks[frame - 1]
    start = HEADER.size + index * SPRITE.size
    mid = start + SPRITE.size
    end = mid + SPRITE.size
    rows = (SPRITE.unpack_from(block, start), SPRITE.unpack_from(block, mid))
    require(tuple(row[7] for row in rows) == tags, "Capture changed, review the selected equal-image pair")
    require(rows[0][:7] == rows[1][:7] and rows[0][8] == rows[1][8], "Expected identical visual attributes")
    blocks[frame - 1] = block[:start] + block[mid:end] + block[start:mid] + block[end:]
    return b"".join(blocks)


def falsify_count(raw, frame):
    lines = raw.splitlines(keepends=True)
    cells = lines[frame].split(b",")
    require(cells[3] == b"1", "Expected an actual ABI call")
    cells[3] = b"0"
    lines[frame] = b",".join(cells)
    return b"".join(lines)


def exercise(root, pin, out):
    root = root.resolve(strict=True)
    verify(root, pin)
    out = reserve(out, root)
    candidate = shutil.copytree(root, out / "candidate", ignore=shutil.ignore_patterns("work"))
    failures = {}
    for game, mode, frame, position, tags in (
        ("Starfall", "native", 56, 37, (2800, 2801)),
        ("Starport", "direct", 6, 4, (101, 102)),
        ("Starfall", "mixed", 17, None, ()),
        ("Starport", "managed", 240, None, ()),
    ):
        field = "crossings" if position is None else f"sprite[{position}].word[7]"
        name = "stats.csv" if position is None else "frames.bin"
        target = candidate / "raw" / game / mode / "1" / name
        original = target.read_bytes()
        altered = (falsify_count(original, frame) if position is None
                   else swap_adjacent(original, frame, position, tags))
        target.write_bytes(altered)
        try:
            verify(candidate, pin)
        except Difference as error:
            details = error.details
            require((details["game"], details["mode"], details["trial"], details["frame"], details["field"])
                    == (game, mode, 1, frame, field), f"Wrong first difference: {details}")
            saved = out / f"{game}-{mode}-{name}"
            shutil.copyfile(target, saved)
            failures[mode] = dict(details, file=saved.name, sha256=digest(saved))
        else:
            raise ValueError(f"Accepted altered {game}/{mode} evidence")
        finally:
            target.write_bytes(original)
        verify(candidate, pin)
    verify(root, pin)
    save(out / "faults.json", dict(pin=pin, failures=failures, recoveries=len(failures)))
    print(digest(out / "faults.json"))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--report", type=Path, required=True)
    parser.add_argument("--pin", required=True)
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()
    exercise(args.report, args.pin, args.out)
