"""Offline checker controls for RFFLOW-01. Supply --capture DIR to replay a real probe capture."""
import argparse
from pathlib import Path
import shutil
import unittest

if __package__:
    from . import check
else:
    import check


# This fixed transcript tests the parser only. It never substitutes for --run.
CONTROL = """stats 17 0 0 0 0 0 0
wrong-thread rejected
bad-images 9
stats 17 0 0 0 64 1 0
stats 17 0 0 0 192 3 0
reject 0 1
reject 1 1
reject 1 1
reject 1 1
reject 1 2
stats 17 0 0 0 192 3 0
frame 17 1 4 41 1 2 2 2 0 0
reject 1 3
frame 17 2 4 43 1 2 4 4 0 0
frame 17 3 4 44 1 2 4 4 5 0
frame 17 4 4 45 1 2 4 4 2 0
reject 3 3
reject 4 3
reject 5 3
stats 17 4 4 4 128 2 0
reject 5 3
frame 17 5 4 49 1 2 2 2 0 0
stats 17 5 5 5 64 1 0
handles 21 22 23 24
closed 17
stats 29 0 0 0 0 0 0
reject 1 3
frame 29 1 2 1 1 2 2 1 0 0
stats 29 1 1 1 0 0 0
fresh 30
closed 29
"""


def broken(text):
    rows = text.splitlines()
    for i, line in enumerate(rows):
        yield f"missing row {i}", "\n".join(rows[:i] + rows[i + 1:])
        yield f"extra row {i}", "\n".join(rows[:i+1] + rows[i:])
        fields = line.split()
        if fields[0] == "frame":
            for column in (1, 2, 3, 4, 5, 6, 7, 8, 9, 10):
                replacement = fields.copy()
                replacement[column] = "0" if int(fields[column]) else "1"
                yield f"frame {i} field {column}", "\n".join(rows[:i] + [" ".join(replacement)] + rows[i + 1:])
        elif fields[0] in ("reject", "stats"):
            fields[-1] = "1" if fields[0] == "stats" else "0"
            yield f"retirement or rejection {i}", "\n".join(rows[:i] + [" ".join(fields)] + rows[i + 1:])
        elif fields[0] == "handles":
            fields[-1] = fields[1]
            yield "handle reuse", "\n".join(rows[:i] + [" ".join(fields)] + rows[i + 1:])


class TestPreview(unittest.TestCase):
    def test_receipts(self):
        received = check.receipts(CONTROL)
        self.assertEqual(len(received["frames"]), 6)
        self.assertEqual(received["textures"], [21, 22, 23, 24, 30])
        for reason, text in broken(CONTROL):
            with self.subTest(reason=reason), self.assertRaises(RuntimeError):
                check.receipts(text)

    def test_slices(self):
        outputs = {key: check.expected(key) for key in check.IMAGES}
        self.assertEqual(len(set(outputs.values())), 4)
        for data in outputs.values():
            self.assertEqual(len(data), 64 * 48 * 4)
        self.assertEqual(outputs["pair"][:4], bytes((32, 80, 100, 255)))
        self.assertEqual(outputs["pair"][-4:], bytes((96, 160, 200, 255)))
        self.assertEqual(outputs["reused"][-4:], bytes((224, 160, 200, 255)))
        self.assertEqual(outputs["reopened"][:4], bytes((96, 80, 100, 255)))
        self.assertEqual(outputs["overlay"][112:116], bytes((17, 34, 51, 255)))
        offset = (24 * 64 + 32) * 4
        self.assertEqual(outputs["overlay"][offset:offset + 4], bytes((160, 160, 200, 255)))


def replay(capture, out):
    """Keep the original capture immutable. Write only to an isolated, user-selected test directory."""
    if out.exists() or out.is_relative_to(check.ROOT) or out.is_relative_to(capture):
        raise ValueError("use a new directory outside the checkout and capture")
    before = check.validate(capture)
    trial = out / "copy"
    shutil.copytree(capture, trial)
    failures = []

    def reject(path, reason, contents):
        original = path.read_bytes()
        try:
            path.write_bytes(contents)
            try:
                check.validate(trial)
            except RuntimeError as error:
                failures.append({"change": reason, "diagnosis": str(error)})
            else:
                raise RuntimeError("missed mutation: " + reason)
        finally:
            path.write_bytes(original)

    stdout = trial / "stdout.log"
    for reason, text in broken(stdout.read_text(encoding="ascii")):
        reject(stdout, reason, text.encode("ascii"))
    for name in check.IMAGES:
        file = trial / (name + ".rgba")
        data = bytearray(file.read_bytes())
        reject(file, name + " truncated", data[:-1])
        for offset in (0, (24 * 64 + 32) * 4 + 1, len(data) - 1):
            changed = data.copy()
            changed[offset] ^= 1
            reject(file, f"{name} byte {offset}", changed)
    reject(trial / "stderr.log", "nonempty diagnostic", b"failure")
    check.require(check.validate(trial) == before == check.validate(capture), "capture changed or recovery failed")
    check.write(out / "results.json", {"initial": before, "rejected": failures})
    print("detected", len(failures), check.digest(out / "results.json"))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--capture", type=Path)
    parser.add_argument("--out", type=Path)
    args = parser.parse_args()
    if args.capture or args.out:
        if not (args.capture and args.out):
            parser.error("--capture requires --out")
        replay(args.capture.resolve(strict=True), args.out.resolve())
    else:
        unittest.main()
