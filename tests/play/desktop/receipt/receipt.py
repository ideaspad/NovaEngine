"""B02 recipient. Only the explicit live command starts games."""
import argparse
from hashlib import sha256
from io import BytesIO
import json
import os
from pathlib import Path
import subprocess
import sys
from zipfile import ZipFile

HERE = Path(__file__).resolve().parent
PLAY = HERE.parents[1]
GAMES = ("Starfall", "Starport")
TOOLS = "Nova-Update-Tools"
PIN = "24c14968a2b8a55a85d7fb2e0085394daf816ad85aa7d9b709ea0e4a5d0418f6"
PILOT = "9f3e2b0dc569bcca8d529956d3b1582899e0c44456bec9006954faee37db49c0"

# Both the original B02 recorder and the portable recorder use this timetable.
# Wave and victory deadlines are relative to the release of LAUNCH. Other
# captures follow the preceding button release, or window readiness for start.
FOCUS_WAIT = .2
HOLD = .06
WAVE = 3
VICTORY = 25.6
FRAME_WAIT = {"start": .3, "flight": .26, "denied": .65, "air": .84,
              "landed": .86, "switched": .35, "released": .87}


def frame_wait(name, phase):
    if name == "again":
        return .38 if phase else .83
    return FRAME_WAIT[name]


def require(ok, why):
    if not ok:
        raise ValueError(why)


def digest(raw):
    return sha256(raw).hexdigest()


def parse(raw):
    def fields(items):
        data = dict(items)
        require(len(items) == len(data), "duplicate JSON field")
        return data
    return json.loads(raw, object_pairs_hook=fields)


def read(path):
    return parse(path.read_bytes())


def save(path, obj):
    with path.open("x", encoding="utf8") as stream:
        json.dump(obj, stream, ensure_ascii=False, indent=2)


def inventory(root):
    return {p.relative_to(root).as_posix(): digest(p.read_bytes())
            for p in sorted(root.rglob("*")) if p.is_file()}


def load_review(path, pin):
    raw = path.read_bytes()
    require(digest(raw) == pin, "wrong review digest")
    value = parse(raw)
    if pin == PILOT:
        require(value["artifact"] == PIN, "unrelated pilot")
    else:
        require(value.get("release") == PIN and value.get("mode") == "live"
                and value.get("windowsLaunched") == 6, "expected a live receipt")
    require(value.get("physicalDisconnectionVerified") is False
            and value.get("independentHardwareVerified") is False, "unsupported hardware claim")
    rows = value["results"]
    require([row["game"] for row in rows] == list(GAMES), "expected both games in capture order")
    return rows


def match_review(rows, expected, pilot=False):
    require(len(rows) == len(expected) == len(GAMES), "incomplete review")
    for row, original in zip(rows, expected):
        require(row["game"] == original["game"] and row["rawFiles"] == original["rawFiles"],
                "changed evidence inventory")
        # The original capture used separate visual annotations. Every raw file
        # remains bound to that exact first review, including its three traces.
        if pilot:
            keys = ("phase", "pid", "generation", "version", "inputs", "frames")
            require(len(row["steps"]) == len(original["steps"]) == 3 and
                    all(step[k] == old[k] for step, old in zip(row["steps"], original["steps"]) for k in keys),
                    "inconsistent pilot steps")
        else:
            require(json.dumps(row, sort_keys=True) == json.dumps(original, sort_keys=True),
                    "inconsistent capture review")


class Release:
    def __init__(self, source, pins):
        self.source = source.resolve(strict=True)
        raw = pins.read_bytes()
        require(digest(raw) == PIN, "wrong B02 release receipt")
        self.pins = parse(raw)

    def archive(self, name):
        path = self.source / name
        require(path.resolve(strict=True) == path, "redirected archive")
        data = path.read_bytes()
        require(digest(data) == self.pins["files"][name], "changed archive " + name)
        return data

    def tools(self):
        data = self.archive(TOOLS + ".zip")
        with ZipFile(BytesIO(data)) as z:
            require(digest(z.read(TOOLS + "/receipt.json")) == self.pins["receiptPin"], "tool receipt")
            return data, {k: digest(z.read(k)) for k in z.namelist()}

    def original(self, game):
        data = self.archive(f"A/{game}-pack-win-x64.zip")
        with ZipFile(BytesIO(data)) as z:
            files = {k.removeprefix(game + "/"): digest(z.read(k)) for k in z.namelist()}
            require(len(files) == 213, "A inventory")
            return data, files, parse(z.read(game + "/business/manifest.json"))

    def verify(self):
        self.tools()
        for game in GAMES:
            _, _, a = self.original(game)
            with ZipFile(BytesIO(self.archive(f"B/{game}-B.zip"))) as z:
                b = z.read("manifest.json")
                require(digest(b) == self.pins["manifestPins"][game], "B manifest")
                module = digest(z.read("Game.Business.dll"))
                require(module != a["moduleSha256"] and parse(b) == dict(a, version="B", moduleSha256=module),
                        "unexpected B")


def fresh(path, release):
    target = path.absolute()
    require(target.parent.resolve(strict=True) == target.parent and not os.path.lexists(target)
            and target.name not in ("", ".", ".."), "choose a new ordinary directory")
    protected = [release.source, HERE]
    if os.environ.get("LOCALAPPDATA"):
        protected.append(Path(os.environ["LOCALAPPDATA"]).resolve())
    require(not any(target.is_relative_to(p) for p in protected)
            and not any((p / ".git").exists() for p in target.parents), "choose a separate workspace")
    target.mkdir()
    return target


def main():
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument("action", choices=("verify", "prepare", "live", "replay"))
    for option in ("release", "pins", "out", "dotnet", "evidence", "review"):
        parser.add_argument("--" + option, type=Path, required=option in ("release", "pins"))
    parser.add_argument("--review-pin", help="SHA-256 of the independently received live review")
    parser.add_argument("--exclusive-desktop", action="store_true")
    args = parser.parse_args()
    release = Release(args.release, args.pins)
    live = args.action == "live"
    require(live == args.exclusive_desktop, "only live requires --exclusive-desktop")
    if args.action != "replay":
        require(not (args.review or args.review_pin or args.evidence), "replay arguments on wrong action")
    if args.action == "verify":
        release.verify()
        print(json.dumps(dict(release=PIN, archives=5, windowsLaunched=0)))
        return
    out = None
    if args.action == "replay":
        require(args.evidence and args.review and args.review_pin and not args.out and not args.dotnet,
                "replay requires --evidence, --review and --review-pin")
        expected = load_review(args.review, args.review_pin)
        evidence = args.evidence.resolve(strict=True)
    else:
        require(args.out and args.dotnet and not args.evidence and os.name == "nt", "Windows, --out and --dotnet required")
        dotnet = args.dotnet.resolve(strict=True)
        require(dotnet.is_file() and dotnet.name.lower() == "dotnet.exe", "choose a trusted x64 dotnet.exe")
        out = fresh(args.out, release)
        evidence = out / "evidence"
        sys.path.insert(0, str(HERE))
        from capture import Session
        for game in GAMES:
            session = Session(release, game, out, dotnet)
            session.install()
            if live:
                session.play()
        if not live:
            print(json.dumps(dict(release=PIN, installations=2, windowsLaunched=0)))
            return
    rows = []
    recorder = "pilot" if args.review_pin == PILOT else "portable"
    for game in GAMES:
        # Both existing game oracles have a module named 'review'. Isolate their imports.
        child = [sys.executable, "-I", "-B", "-S", "-X", "utf8"]
        if sys.flags.optimize:
            child.append("-O")
        reply = subprocess.check_output([*child, HERE / "audit.py", args.release, args.pins, evidence, game, recorder])
        rows.append(parse(reply))
    report = dict(release=PIN, mode=args.action, results=rows, windowsLaunched=6 if live else 0,
                  physicalDisconnectionVerified=False, independentHardwareVerified=False)
    if out:
        save(out / "review.json", report)
        report["reviewPin"] = digest((out / "review.json").read_bytes())
    else:
        match_review(rows, expected, args.review_pin == PILOT)
        report["reviewPin"] = args.review_pin
    print(json.dumps(report, indent=2))


if __name__ == "__main__":
    main()
