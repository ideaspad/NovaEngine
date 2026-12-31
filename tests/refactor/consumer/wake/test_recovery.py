"""Exercise the actual game loop. Add --graphics to submit successful frames to the hidden Windows host."""
import argparse
from hashlib import sha256
from pathlib import Path
import re
import subprocess
import sys
import unittest

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent / "sourcekit"))
import replay

export = replay.export
base = replay.base
require = base.require
# Independently check total submissions, resubmissions and awards, in that order.
CASES = {
    "startup": (2, 2, 0),
    "escape": (1, 0, 0),
    "close": (0, 0, 0),
    "leave-on-retry": (1, 1, 0),
    "non-retryable": (1, 0, 0),
    "device-error": (2, 1, 0),
    "wrong-submit": (1, 0, 0),
    "wrong-count": (1, 0, 0),
    "wrong-readback": (1, 0, 0),
    "wrong-minimized": (1, 0, 0),
    "strict-hidden": (1, 0, 0),
    "strict-hidden-f6": (1, 0, 0),
    "cancel-press": (5, 1, 0),
    "single-grant": (4, 2, 1),
    "restart": (5, 1, 0),
    "stale-candidate": (5, 0, 1),
    "failed-f5": (5, 1, 1),
    "late-f6": (3, 1, 0),
    "late-open": (1, 1, 0),
    "late-click": (4, 1, 1),
    "fresh-click": (4, 1, 1),
    "cancel-f6": (2, 0, 0),
    "closing-after-publish": (3, 1, 0),
    "fatal-f6": (3, 1, 0),
}
LINE = re.compile(r"([a-z0-9-]+) submitted=(\d+) retries=(\d+) grants=(\d+)")


def results(output):
    rows = {}
    for line in output.decode("utf-8-sig").splitlines():
        match = LINE.fullmatch(line)
        require(match is not None, "unexpected test output")
        name, frame, retries, grants = match.groups()
        require(name not in rows, "duplicate case")
        rows[name] = dict(submitted=int(frame), retries=int(retries), grants=int(grants))
    require(list(rows) == list(CASES), "missing or reordered case")
    for key, counts in CASES.items():
        require(tuple(rows[key].values()) == counts, f"incorrect counters in {key}")
    return rows


def sources(build, pin):
    manifest = base.pinned(build / "build.json", pin)
    files, guide = export.portable.verified_inputs(build, pin)
    require(guide == "guide.txt", "expected the F6 development game")
    copied = export.game_files(manifest["inputs"]) | export.local_files()
    for path in ["project/" + key for key in base.PROJECT] + ["app/" + name for name in export.DLLS]:
        copied[path.replace("app/", "sdk/", 1)] = export.checked(build / "play" / path, files[path])
    original = copied["Display.cs"]
    marker = b"internal sealed unsafe class Display : IDisposable"
    require(original.count(marker) == 1, "unexpected display structure")
    ctor = b"internal Display(bool visible,"
    require(original.count(ctor) == 1, "unexpected display constructor")
    # Keep the installed window ABI, message pump and renderer intact. Only
    # rename the class/constructor to place the test driver in front of it.
    real = original.replace(marker, marker.replace(b"Display", b"WindowDisplay"))
    real = real.replace(ctor, ctor.replace(b"Display", b"WindowDisplay"))
    copied["Display.cs"] = real + b"\n" + (HERE / "recovery.cs").read_bytes()
    require(copied.keys() == export.names(), "incomplete sample")
    return copied


def exercise(build, pin, dotnet, out, *, graphics):
    copied = sources(build, pin)
    frozen = replay.tools() | {key: base.digest(HERE / key) for key in ("test_recovery.py", "recovery.cs")}
    root = base.output(out, build, dotnet.parent)
    app = root / "scripted-window"
    for name, contents in copied.items():
        dest = app / name
        dest.parent.mkdir(parents=True, exist_ok=True)
        with dest.open("xb") as target:
            target.write(contents)
    original = {key: sha256(value).hexdigest() for key, value in copied.items()}
    require(base.inventory(app) == original, "unexpected sample before build")
    env = replay.environment(root, dotnet)
    sdk = replay.build_version(dotnet, env, app)

    def invoke(label, tail):
        argv = [str(dotnet), *tail]
        base.write(root / (label + ".json"), argv)
        done = subprocess.run(argv, cwd=app, env=env, stdin=subprocess.DEVNULL,
                              capture_output=True, timeout=120)
        (root / (label + ".stdout")).write_bytes(done.stdout)
        (root / (label + ".stderr")).write_bytes(done.stderr)
        if done.returncode:
            raise RuntimeError(f"{label} exited {done.returncode}\n" +
                               (done.stdout + done.stderr).decode("utf-8", "replace")[-1100:])
        return done.stdout

    invoke("build", [*replay.BUILD, "-p:StartupObject=Recovery"])
    compiled = base.inventory(app / replay.BIN)
    require(compiled.keys() == replay.CLIENT | export.DLLS, "unexpected binary inventory")
    for item in export.DLLS:
        require(compiled[item] == original["sdk/" + item], f"changed library {item}")
    args = [replay.DLL, "project"]
    if graphics:
        directory = root / "graphics"
        directory.mkdir()
        args.append(str(directory))
    rows = results(invoke("cases", args))
    captures = base.inventory(directory) if graphics else {}
    if graphics:
        require({name for name in captures if name.endswith(".json")} == {key + ".json" for key in CASES},
                "incomplete window records")
    require(copied == sources(build, pin) and replay.inputs(app) == original, "project or test input changed")
    require(base.inventory(app / replay.BIN) == compiled, "program changed during execution")
    require(frozen == replay.tools() | {key: base.digest(HERE / key) for key in ("test_recovery.py", "recovery.cs")},
            "test runner changed")
    return base.write(root / "summary.json", dict(task="RFFLOW-02-WAKE", schema=2,
                      display="hidden-with-scripted-errors" if graphics else "scripted", captures=captures,
                      sdk=sdk, dotnet=base.digest(dotnet), pin=pin, tools=frozen, sources=original,
                      compiled=compiled, cases=rows, stdout=base.digest(root / "cases.stdout"),
                      stderr=base.digest(root / "cases.stderr")))


class Controls(unittest.TestCase):
    def test_exact_case_list(self):
        def log(keys):
            return "".join((key + " submitted=%s retries=%s grants=%s\n") % CASES.get(key, (0, 0, 0))
                           for key in keys).encode()
        names = list(CASES)
        self.assertEqual(list(results(log(names))), names)
        for malformed in (names[:-1], names + names[-1:], names[::-1], names + ["other"]):
            with self.assertRaises(ValueError):
                results(log(malformed))
        for line in (b"fatal", b"bad submitted=-1 retries=1 grants=0", b"late-click "):
            with self.assertRaises(ValueError):
                results(log(names) + line)
        for key in ("submitted", "retries", "grants"):
            marker = (key + "=").encode()
            with self.assertRaises(ValueError):
                results(log(names).replace(marker, marker + b"99", 1))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", required=True, type=Path)
    parser.add_argument("--pin", required=True)
    parser.add_argument("--dotnet", required=True, type=Path)
    parser.add_argument("--out", required=True, type=Path)
    parser.add_argument("--graphics", action="store_true", help="use a real hidden window for input and success")
    args = parser.parse_args()
    print(exercise(args.build.resolve(strict=True), args.pin, args.dotnet.resolve(strict=True), args.out,
                   graphics=args.graphics))
