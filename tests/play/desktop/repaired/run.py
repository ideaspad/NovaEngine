"""Apply an independently signed correction to actual failed Windows preview profiles."""
from __future__ import annotations

import argparse
import json
from pathlib import Path
import shutil
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
import unclaimed
from unclaimed import recovery
from history import History, correction, tickets, verify_reward
from recovery_proof import (MANIFEST, MODULE, ROOT, active, checks, digest, identifier,
                            inventory, read, require, save, snapshot)

SCHEMA = "nova.desktop.preview.repaired.v1"
CASES = {"recovery": ("denied-confirm", "later-write"), "unclaimed": ("no-credit",)}


class Repair(recovery.Exercise):
    def __init__(self, out, source, pins, args=None):
        prior = out / "before-report.json"
        require(digest(prior) == pins[source], "predecessor report mismatch")
        self.before, self.kind = read(prior), source
        super().__init__(out, self.before["input"], args)
        schema = recovery.SCHEMA if source == "recovery" else unclaimed.SCHEMA
        require(self.before["schema"] == schema and not self.info["preflight"]
                and self.game == self.before["game"], "not a completed predecessor")
        if source == "unclaimed":
            require(self.game == "starfall" and self.info["previousPin"] == pins["recovery"],
                    "unrelated unclaimed report")
        self.files["D"] = correction(self.source / "D", self.original, self.files, pins["D"], self.info["trust"])
        self.profiles = {}

    def mark(self, name):
        row = self.event("disk-" + name, lambda: snapshot(self.root))
        require(set(row["health"].values()) == self.receipts and len(row["health"]) == len(self.receipts),
                "unobserved or missing health confirmation")
        self.history.check(row, name)

    def start(self, case):
        later = case == "later-write"
        previous = Path(self.info["out"])
        self.case, self.local = self.out / case, previous / case / "local"
        save_dir = Path("Nova") / self.game / "preview"
        self.save = self.local / save_dir
        business = save_dir / "business" / self.original["baselineSha256"]
        self.root = self.local / business
        checkpoint = "disk-stable.json" if later else "disk-quarantined.json"
        fault = "disk-locked.json" if later else "disk-first-entry.json"
        old, aborted = self.case / checkpoint, self.case / fault
        backup = self.case / "before"
        if self.live:
            print(f"{self.game}: {case}", flush=True)
            require(previous == getattr(self.args, self.kind) and not previous.is_relative_to(ROOT)
                    and not previous.is_relative_to(self.args.app), "unrelated or unsafe user profile")
            checks.plain(previous / case)
            table = inventory(self.local)
            self.case.mkdir()
            shutil.copyfile(previous / case / checkpoint, old)
            shutil.copyfile(previous / case / fault, aborted)
            shutil.copytree(self.local, backup, copy_function=shutil.copyfile)
            require(inventory(backup) == table == inventory(self.local), "profile changed during backup")
        require(digest(old) == self.before["events"][case + "/" + checkpoint]
                and digest(aborted) == self.before["events"][case + "/" + fault], "wrong prior checkpoint")
        prior = read(old)
        self.profiles[case] = inventory(backup)
        require(dict(snapshot(backup / business), observed=prior["observed"]) == prior,
                "not the quarantined profile")
        self.clock = max(self.clock, prior["observed"])
        failed = read(aborted)
        require(failed["observed"] < prior["observed"], "reversed failure and quarantine")
        if later:
            proposal, = [json.loads(v) for k, v in failed["pending"].items() if k.startswith("attempt-")]
        else:
            proposal = json.loads(failed["journal"])
        previous_attempts = {proposal["Attempt"]}
        for name in prior["health"]:
            attempt = read((backup / business).parent / name)["attempt"]
            if attempt:
                previous_attempts.add(attempt)
        self.history = History(prior, self.files, later, previous_attempts)
        self.receipts = set(prior["health"].values())
        if self.game == "starfall":
            last = "same-launch" if later else "recovered"
            self.requests = tickets(self.before["windows"][case + "/" + last]["game"]["requests"])
            known = self.actions.account_files(self.requests)
            for name, path in self.actions.FILES.items():
                require((backup / save_dir / "badge" / path).read_bytes() == known[name],
                        "wrong predecessor badge history")
        self.mark("prior")

    def flight(self, label, version, generation, *, first=False, recovery_reason=None):
        after = self.clock
        folder = self.case / label
        attempt = None
        with self.open(label, version) as window:
            if first:
                self.mark("attempt")
                attempt = str(self.history.attempt)
            if self.game == "starfall":
                proof = self.actions.run(window, folder, version, "eight")
                self.requests = verify_reward(proof, self.requests)
            elif window:
                self.actions.drive(window, version, case="quick")
        capture, row = self.check(label, version, recovery_reason, generation, attempt, after)
        if self.game == "starfall":
            require(proof["session"] == capture["start"]["session"], "different gameplay instance")
            row["game"] = {k: proof[k] for k in ("balance", "gems", "outcome", "requests")}
        else:
            row["game"] = self.actions.audit(folder, active(self.files, version), case="quick")

    def move_module(self, version, uid, *, restore=False):
        original, held = self.root / uid.hex / MODULE, self.case / (version + ".held")
        if self.live:
            if restore:
                require(not original.exists(), "unexpected replacement module")
                shutil.copyfile(held, original)
            else:
                require(digest(original) == self.files[version][MODULE], "wrong module to withhold")
                original.rename(held)
        require(digest(held) == self.files[version][MODULE], "withheld module changed")

    def run(self):
        for case in CASES[self.kind]:
            self.start(case)
            h = self.history
            self.stage("corrected", "D")
            self.mark("stage")
            self.flight("first-d", "D", h.base + 2, first=True)
            self.mark("confirmed")
            self.flight("cold-d", "D", h.base + 3)
            self.mark("cold")
            self.stage("retired", h.refused, "update_ineligible")
            self.mark("restage")
            if h.prior:
                b = identifier(h.prior["Id"])
                self.move_module("D", h.slot)
                self.mark("lose-d")
                self.flight("back-b", "B", h.base + 4, recovery_reason="confirmed_changed")
                self.mark("back-b")
                self.move_module("B", b)
                self.mark("lose-b")
                self.flight("back-a", "A", h.base + 5, recovery_reason="confirmed_changed")
                self.mark("back-a")
                self.move_module("D", h.slot, restore=True)
                self.move_module("B", b, restore=True)
                self.mark("restored")
                self.play("no-auto-retry", "A", h.base + 5, short=True)
                self.mark("isolated")

    def result(self):
        self.run()
        return dict(profiles=self.profiles, windows=self.windows, events=self.events)


def recompute(out, game, pins, args=None):
    sources = ["recovery"] + (["unclaimed"] if game == "starfall" else [])
    require(set(pins) == {"D", *sources}, "wrong predecessor set")
    rows = {}
    for source in sources:
        exercise = Repair(out / source, source, pins, args)
        require(exercise.game == game, "wrong game")
        rows[source] = exercise.result()
    return dict(schema=SCHEMA, game=game, pins=pins, histories=rows)


def replay(out, pin):
    report = out / "report.json"
    require(digest(report) == pin, "wrong correction digest")
    data = read(report)
    result = recompute(out, data["game"], data["pins"])
    require(json.loads(json.dumps(result, allow_nan=False)) == data, "incomplete or changed correction evidence")
    runs = list(data["histories"].values())
    shots = [w for run in runs for w in run["windows"].values()]
    return dict(ok=True, game=data["game"], pin=pin, events=sum(len(r["events"]) for r in runs),
                windows=len(shots), frames=sum(w["frames"] for w in shots), samples=sum(w["samples"] for w in shots))


def record(args):
    require(sys.platform == "win32" and not args.out.exists() and not args.out.is_relative_to(ROOT)
            and not args.out.is_relative_to(args.candidate_d) and not args.out.is_relative_to(args.app)
            and not args.out.is_relative_to(args.recovery), "fresh Windows output required")
    game = read(args.app / "business" / MANIFEST)["baseline"]["application"]
    sources = {"recovery": recovery.SCHEMA}
    if game == "starfall":
        require(args.unclaimed and args.unclaimed_pin and not args.out.is_relative_to(args.unclaimed),
                "missing independent unclaimed profile")
        sources["unclaimed"] = unclaimed.SCHEMA
    else:
        require(game == "starport" and not args.unclaimed and not args.unclaimed_pin, "unexpected inputs")
    pins = {"D": args.d_pin}
    before = inventory(args.app)
    d = inventory(args.candidate_d)
    for section, schema in sources.items():
        previous, dest = getattr(args, section), args.out / section
        require(previous.drive == dest.drive, "use the same volume for user profiles and evidence")
        pins[section] = getattr(args, section + "_pin")
        old = unclaimed.archive_inputs(args, previous, pins[section], schema, dest)
        require(old["game"] == game and Path(old["input"]["out"]) == previous
                and (section == "recovery" or old["input"]["previousPin"] == pins["recovery"]),
                "unrelated prior run")
        shutil.copyfile(previous / "report.json", dest / "before-report.json")
        shutil.copytree(args.candidate_d, dest / "sealed/D", copy_function=shutil.copyfile)
        require(inventory(dest / "sealed/D") == d, "changed D input")
    report = recompute(args.out, game, pins, args)
    require(inventory(args.app) == before and inventory(args.candidate_d) == d, "changed installation or source")
    save(args.out / "report.json", report)
    return replay(args.out, digest(args.out / "report.json"))


def main():
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument("--out", required=True, type=Path)
    parser.add_argument("--verify")
    for name in ("app", "dotnet", "issuer", "recovery", "unclaimed", "candidate-d"):
        parser.add_argument("--" + name, type=Path)
    for name in ("recovery-pin", "unclaimed-pin", "d-pin"):
        parser.add_argument("--" + name)
    args = parser.parse_args()
    args.out = args.out.resolve()
    if args.verify:
        if any(v for k, v in vars(args).items() if k not in ("out", "verify")):
            parser.error("--verify only takes --out and a pinned digest")
        result = replay(args.out, args.verify)
    else:
        for key, value in vars(args).items():
            if key not in ("verify", "out"):
                if not value and not key.startswith("unclaimed"):
                    parser.error("missing --" + key.replace("_", "-"))
                if isinstance(value, Path):
                    setattr(args, key, value.resolve(strict=True))
        result = record(args)
    print(json.dumps(result))


if __name__ == "__main__":
    main()
