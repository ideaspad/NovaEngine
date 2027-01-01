"""Offline verifier regressions. Work on copies of a pinned GPU capture, never on the original."""
import argparse
from pathlib import Path
import runpy
import shutil

RUN = runpy.run_path(str(Path(__file__).with_name("run.py")))
require = RUN["require"]


def change(lines, prefix, column, replacement):
    copy = lines.copy()
    index = next(i for i, text in enumerate(lines) if text.startswith(prefix + " "))
    parts = lines[index].split()
    if column is None:
        del copy[index]
    else:
        value = parts[column]
        parts[column] = str(int(value) + 1) if replacement is None else replacement
        require(parts[column] != value, "unchanged test " + prefix)
        copy[index] = " ".join(parts)
    return ("\n".join(copy) + "\n").encode("ascii")


def regress(root, out, pin):
    require(not out.is_relative_to(root) and not out.is_relative_to(RUN["ROOT"]), "use a fresh external output")
    RUN["verify"](root, pin)
    require(RUN["load"](root / "summary.json")["backend"] == "D3D12", "GPU evidence required")
    out.mkdir(parents=True)
    cases = [
        ("missingQuery", "probe 1 1", None, None),
        ("wrongCompletion", "probe 1 1", 4, None),
        ("incompleteRelease", "probe 11 1", 5, "0"),
        ("prematurePublication", "notify 11 1", 1, "10"),
        ("oldWorldAcknowledgedAsNew", "notify 11 1", 4, "2"),
        ("releaseBeforeReader", "returned 12", None, None),
        ("duplicateReturnAccepted", "returned 12", 4, "0"),
        ("reborrowAccepted", "returned 12", 3, "0"),
        ("wrongDevice", "frame 2", 5, None),
        ("wrongEpoch", "frame 2", 6, None),
        ("futureAccepted", "invalid future", 2, "0"),
        ("slotReused", "stage 2", 5, "0"),
        ("sceneLostLease", "scene 5", 4, None),
        ("fullSubmitted", "frame 11", 7, "1"),
        ("partialLast", "stage 12", 8, None),
        ("acceptedTwice", "post 13", 3, "0"),
        ("discardedReceipt", "frame 13", 7, "0"),
        ("wrongConsumerStatus", "frame 13", 3, "0"),
        ("missingReadback", "frame 14", 12, "3"),
        ("retireMismatch", "retire 13", 3, None),
        ("wrongRedrawCount", "drain", 4, None),
        ("leakedSource", "closed", 1, "1"),
    ]
    results = {}
    for game in RUN["ORIGINALS"]:
        original = root / game
        lines = (original / "pressure.log").read_text("ascii").splitlines()
        rejected = {}
        for name, prefix, column, replacement in cases:
            work = out / name / game
            work.mkdir(parents=True)
            for file in ("pressure.bin", "pressure.err"):
                shutil.copyfile(original / file, work / file)
            (work / "pressure.log").write_bytes(change(lines, prefix, column, replacement))
            try:
                RUN["verify_log"](work, "pressure")
            except ValueError as error:
                rejected[name] = str(error)
            else:
                raise ValueError(f"{game} unexpectedly accepted {name}")
        # A plausible, well-formed hash must still match the same no-fault frame.
        work = out / "pixel" / game
        shutil.copytree(original, work)
        (work / "pressure.log").write_bytes(change(lines, "rgba 13", 2, "f" * 64))
        record = RUN["summarize_game"](work.parent, game, True)
        first = record["firstDifference"]
        require(not record["matchedPixels"] and first["frame"] == 13 and first["mode"] == "pressure",
                "lost recovery divergence")
        results[game] = dict(rejected=rejected, firstDifference=first)
    RUN["save"](out / "regressions.json", dict(pin=pin, games=results))
    RUN["verify"](root, pin)
    print(f"Each game rejected {len(cases)} event mutations and identified the first differing pixel digest.")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--evidence", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--pin", required=True)
    args = parser.parse_args()
    regress(args.evidence.resolve(strict=True), args.out.resolve(), args.pin)
