"""Keep one additional Starfall profile with an interrupted B and no issued reward."""
from __future__ import annotations

import argparse
from pathlib import Path
import shutil
import sys

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent / "recovery"))
from recovery_proof import ROOT, checks, digest, inventory, load_module, read, require, save

recovery = load_module("_play_recovery", HERE.parent / "recovery/run.py")
SCHEMA = "nova.desktop.repair.unclaimed.v1"


class Unclaimed(recovery.Exercise):
    def play(self, label, version, generation, reason=None, **kwargs):
        if label != "recovered":
            return super().play(label, version, generation, reason, **kwargs)
        folder = self.case / label
        after = self.clock
        with self.open(label, version) as window:
            result = self.actions.run(window, folder, version, None)
        capture, entry = self.check(label, version, reason, generation, None, after)
        require(version == "A" and result["outcome"] == "ready" and result["screen"] == "Hangar"
                and result["opening"] == result["requests"] == [] and result["balance"] == 0,
                "expected an unclaimed account in A")
        entry["game"] = {k: result[k] for k in ("requests", "balance", "outcome")}
        return capture

    def run(self):
        require(self.game == "starfall" and not self.info["preflight"], "Starfall preview history required")
        self.begin("no-credit")
        self.stage("first", "B")
        self.state("ready", 1, ready="B")
        self.interrupt(False)

    def result(self):
        return dict(super().result(), schema=SCHEMA)


def archive_inputs(args, previous, pin, schema, out):
    require(digest(previous / "report.json") == pin, "wrong previous report digest")
    data = read(previous / "report.json")
    require(data["schema"] == schema and not data["input"]["preflight"], "requires an actual recovery run")
    if schema == recovery.SCHEMA:
        recovery.replay(previous, pin)
    else:
        replay(previous, pin)
    prior = data["input"]
    require(digest(args.dotnet) == prior["dotnet"] and digest(args.issuer) == prior["issuer"],
            "issuer or runtime changed")
    args.sdk_pin, args.trust = prior["sdk"], prior["trust"]
    key = {"starfall": "fall-preview", "starport": "port-preview"}[data["game"]]
    app = checks.inspect(key, args.app, prior["pins"]["A"])
    require(app.trust == prior["trust"] and app.sdk == prior["sdk"], "different application")
    require(not out.exists() and not out.is_relative_to(ROOT) and not out.is_relative_to(args.app) and
            not out.is_relative_to(previous), "new separate output required")
    out.mkdir(parents=True)
    for version in prior["pins"]:
        src = previous / "sealed" / version
        require(inventory(src)["manifest.json"] == prior["pins"][version], "previous source changed")
        shutil.copytree(src, out / "sealed" / version, copy_function=shutil.copyfile)
    return data


def replay(out, pin):
    require(digest(out / "report.json") == pin, "wrong unclaimed report")
    data = read(out / "report.json")
    require(data["schema"] == SCHEMA and Unclaimed(out, data["input"]).result() == data,
            "missing or invalid unclaimed history")
    return dict(ok=True, pin=pin, windows=len(data["windows"]), events=len(data["events"]))


def main():
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument("--out", required=True, type=Path)
    parser.add_argument("--verify")
    for name in ("app", "dotnet", "issuer", "recovery"):
        parser.add_argument("--" + name, type=Path)
    parser.add_argument("--recovery-pin")
    args = parser.parse_args()
    out = args.out.resolve()
    if args.verify:
        if any(v for k, v in vars(args).items() if k not in ("out", "verify")):
            parser.error("--verify only takes --out and a pinned digest")
        pin = args.verify
    else:
        for key, value in vars(args).items():
            if key not in ("verify", "out"):
                if not value:
                    parser.error("missing --" + key.replace("_", "-"))
                if isinstance(value, Path):
                    setattr(args, key, value.resolve(strict=True))
        prev = archive_inputs(args, args.recovery, args.recovery_pin, recovery.SCHEMA, out)
        info = dict(prev["input"], out=str(out), previousPin=args.recovery_pin)
        data = Unclaimed(out, info, args).result()
        save(out / "report.json", data)
        pin = digest(out / "report.json")
    import json
    print(json.dumps(replay(out, pin)))


if __name__ == "__main__":
    main()
