"""PLROUND-02. Exercise and replay fixed Windows preview rollback using signed post-install candidates."""
from __future__ import annotations

import argparse
from contextlib import nullcontext
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
from time import perf_counter_ns

sys.path.insert(0, str(Path(__file__).resolve().parent))
from recovery_proof import (HERE, PLAY, ROOT, Journal, MANIFEST, MODULE, SIGNATURE, active, checks, digest,
                            inventory, load_module, packages, read, require, review_capture, save, snapshot)

driver = load_module("_round_recovery_driver", PLAY / "flow/driver/window.py")
SCHEMA = "nova.desktop.preview.recovery.v1"


class Interrupted(driver.Window):
    """Observe the real process failing its first confirmation, without inventing a normal shutdown."""

    def refuse_first(self):
        self._visible()
        self._write(dict(op="step", number=1, elapsed=0, sample=False, dropReadback=False, disconnect=False))
        reply = self._reply(allow_denial=True)
        require(not reply["ok"], "confirmation unexpectedly succeeded")
        self.returncode = self._child.wait(timeout=15)
        require(self.returncode == 2, "unexpected exit after refused confirmation")
        self.trace["refused"] = reply

    def _shutdown(self):
        if "refused" not in self.trace:
            return super()._shutdown()
        try:
            require(not self._child.stdout.read(1), "unexpected output after refused confirmation")
        finally:
            self._child.stdin.close()
            self._child.stdout.close()


class Exercise:
    def __init__(self, out, info, args=None):
        self.out, self.info, self.args = out, info, args
        self.live = args is not None
        self.source = out / "sealed"
        self.original, self.files = packages(self.source, info["pins"], info["sdk"], info["trust"])
        self.game = self.original["baseline"]["application"]
        self.sessions = set()
        self.events = {}
        self.windows = {}
        self.clock = 0
        if not info["preflight"]:
            if self.game == "starfall":
                self.actions = load_module("_round_badge_flight", HERE.parent / "fall_play/badge_flight.py")
            else:
                self.actions = load_module("_round_port_check", HERE.parent / "port_play/port_check.py")

    def event(self, label, collect):
        path = self.case / (label + ".json")
        if self.live:
            data = collect()
            save(path, dict(data, observed=perf_counter_ns()))
        self.events[str(path.relative_to(self.out).as_posix())] = digest(path)
        data = read(path)
        require(type(data["observed"]) is int and self.clock < data["observed"], "out-of-order evidence")
        self.clock = data["observed"]
        return data

    def begin(self, case):
        self.case = self.out / case
        self.local = self.case / "local"
        self.save = self.local / "Nova" / self.game / "preview"
        self.root = self.save / "business" / self.original["baselineSha256"]
        self.journal = Journal(self.files)
        self.receipts = set()
        self.requests = []
        if self.live:
            self.case.mkdir()
            print(f"{self.game}: {case}", flush=True)
        if not self.info["preflight"]:
            self.play("baseline", "A", 0, short=True)

    def stage(self, label, version, error=None):
        previous = self.clock

        def execute():
            # The application never receives this source path. Withdraw the exact directory
            # used by the issuer before attempting a restart.
            source = self.case / ("supply-" + label)
            shutil.copytree(self.source / version, source, copy_function=shutil.copyfile)
            if error == "manifest_signature":
                shutil.copyfile(self.source / "A" / SIGNATURE, source / SIGNATURE)
            elif error == "module_digest":
                shutil.copyfile(self.source / "A" / MODULE, source / MODULE)
            elif error == "module_missing":
                (source / MODULE).rename(self.case / (label + ".held"))
            args = self.args
            command = [args.dotnet, args.issuer, "stage", "--app", args.app, "--sdk", args.sdk_pin,
                       "--trust", args.trust, "--save", self.save, "--candidate", source]
            env = dict(os.environ, DOTNET_CLI_HOME=str(self.out / "cli"), DOTNET_NOLOGO="1",
                       DOTNET_CLI_TELEMETRY_OPTOUT="1")
            begin = perf_counter_ns()
            result = subprocess.run(command, env=env, cwd=self.case, timeout=45, capture_output=True)
            source.rename(self.case / ("withdrawn-" + label))
            return dict(begin=begin, end=perf_counter_ns(), exit=result.returncode, stdout=result.stdout.decode(),
                        stderr=result.stderr.decode(),
                        journal=(self.root / "selection.json").exists())

        call = self.event("issuer-" + label, execute)
        require(previous < call["begin"] < call["end"] < self.clock, "invalid stage timing")
        supplied = dict(self.files[version])
        if error == "manifest_signature":
            supplied[SIGNATURE] = self.files["A"][SIGNATURE]
        elif error == "module_digest":
            supplied[MODULE] = self.files["A"][MODULE]
        elif error == "module_missing":
            del supplied[MODULE]
            require(digest(self.case / (label + ".held")) == self.files[version][MODULE], "held module changed")
        require(not (self.case / ("supply-" + label)).exists()
                and inventory(self.case / ("withdrawn-" + label)) == supplied, "changed issuer input")
        if error:
            require(call["exit"] == 2 and not call["stdout"]
                    and json.loads(call["stderr"]) == {"ok": False, "error": error}, "wrong stage refusal")
            require(call["journal"] is (error == "update_ineligible"), "unexpected journal after rejection")
        else:
            require(call["exit"] == 0 and not call["stderr"] and call["journal"]
                    and json.loads(call["stdout"]) == {"ok": True, "ready": self.files[version][MANIFEST]},
                    "issuer did not stage expected bytes")

    def state(self, label, generation, **expected):
        row = self.event("disk-" + label, lambda: snapshot(self.root))
        require(set(row["health"].values()) == self.receipts and len(row["health"]) == len(self.receipts),
                "unobserved or missing first-present confirmation")
        return self.journal.check(row, generation, **expected)

    def withhold(self, version):
        slot = self.journal.slots[version].hex
        held = self.case / (version + "-missing.dll")
        if self.live:
            (self.root / slot / MODULE).rename(held)
        require(digest(held) == self.files[version][MODULE], "wrong withheld bytes")

    def locked(self):
        # Windows permits readers but refuses atomic replacement for the lifetime of the handle.
        return (self.root / "selection.json").open("rb") if self.live else nullcontext()

    def viewport(self, label):
        if self.game == "starfall":
            # The first floating window is normally centered. Leave it fully
            # visible while the second process alone presents a sampled frame.
            return (960, 540), 2 if label == "other" else 1
        return (1080, 1800), 2

    def open(self, label, version, fail=False):
        if not self.live:
            return nullcontext()
        size, divisor = self.viewport(label)
        window = Interrupted if fail else driver.Window
        return window(self.args.app, self.case / label, size, divisor, local=self.local, floating=True,
                      expected_business=active(self.files, version))

    def check(self, label, version, recovery, generation, attempt, after, refusal=None):
        folder = self.case / label
        capture = review_capture(folder, self.original, active(self.files, version), recovery,
                                 generation, attempt, refusal=refusal)
        start = capture["start"]
        canvas, divisor = self.viewport(label)
        require(tuple(capture["canvas"]) == (start["logicalWidth"], start["logicalHeight"]) == canvas
                and tuple(capture["size"]) == (start["width"], start["height"]) ==
                tuple(n // divisor for n in canvas) and start["divisor"] == divisor
                and start["phaseX"] == start["phaseY"] == 0 and start["passive"] is True,
                "wrong presentation transform")
        require(after < capture["launchNs"] < capture["endNs"] and self.clock < capture["endNs"]
                and (self.clock == after or capture["launchNs"] < self.clock), "launch reordered")
        self.clock = capture["endNs"]
        require(start["session"] not in self.sessions and Path(start["saveRoot"]) ==
                Path(self.info["out"]) / self.case.name / "local" / "Nova" / self.game / "preview",
                "reused session or cross-user save")
        self.sessions.add(start["session"])
        if not refusal:
            self.receipts.add(capture["healthPin"])
        entry = dict(pin=digest(folder / "capture.json"), version=version, recovery=recovery,
                     refusal=refusal, pid=start["pid"], frames=len(capture["frames"]),
                     samples=sum(f["sample"] for f in capture["frames"]))
        self.windows[self.case.name + "/" + label] = entry
        return capture, entry

    def play(self, label, version, generation, recovery=None, *, short=False, confirm=False):
        folder = self.case / label
        attempt = None
        after = self.clock
        with self.open(label, version) as window:
            if confirm:
                attempt = self.state(label + "-entered", generation, ready=version, trying=True)["Attempt"]
            if short:
                if window:
                    window.frame("first", sample=True)
            elif self.game == "starfall":
                outcome = self.actions.run(window, folder, version, "six")
                require(outcome["opening"] == self.requests, "lost claim history")
                self.requests = outcome["requests"]
            elif window:
                self.actions.drive(window, version, case="quick")
        capture, entry = self.check(label, version, recovery, generation, attempt, after)
        if short:
            frame, = capture["frames"]
            replies = (folder / "replies.jsonl").read_bytes().splitlines()
            require(len(replies) == 3 and all(frame[k] == v for k, v in json.loads(replies[1]).items())
                    and frame["name"] == "first" and frame["frame"] == 1 and frame["sample"]
                    and not frame["edges"] and Path(frame["file"]).name == frame["file"],
                    "wrong initial presentation")
            start = capture["start"]
            driver._measure(frame, folder, (folder / "output").resolve(), capture["canvas"], start["divisor"],
                            (start["phaseX"], start["phaseY"]), True)
        elif self.game == "starfall":
            require(outcome["gems"] == 6 and outcome["screen"] == "Won" and
                    outcome["balance"] == int(version == "A") and
                    outcome["outcome"] == ("claimed" if version == "A" else "rejected"),
                    "six-gem check selected the wrong business")
            entry["game"] = {key: outcome[key] for key in ("outcome", "gems", "balance", "requests")}
        else:
            entry["game"] = self.actions.audit(folder, active(self.files, version), case="quick")
        return capture

    def interrupt(self, race, later=False):
        refusal = "stale" if race else "locked"
        candidate, current, recovered, generation = ("C", "B", "B", 5) if later else ("B", None, "A", 2)
        after = self.clock
        with self.open("held", candidate, fail=True) as held:
            attempted = self.state("first-entry", generation, current=current, ready=candidate, trying=True)
            with self.locked():
                if race:
                    other = self.play("other", "A", 2, "unconfirmed", short=True)
                    self.state("blocked-revocation", 2, ready="B", trying=True, unchanged=True,
                               revoked=True, pending=("quarantine",))
                elif held:
                    held.refuse_first()
            if race and held:
                held.refuse_first()
        failed, _ = self.check("held", candidate, None, generation, attempted["Attempt"], after, refusal)
        if race:
            require(failed["launchNs"] < other["launchNs"] < other["endNs"] < failed["endNs"]
                    and failed["pid"] != other["pid"], "missing competing writer")
            x, y = failed["start"]["origin"]
            w, h = failed["size"]
            u, v = other["start"]["origin"]
            a, b = other["size"]
            require(x + w <= u or u + a <= x or y + h <= v or v + b <= y,
                    "competing clients overlap")
        self.state("failed", generation, current=current, ready=candidate, trying=True, unchanged=True, revoked=race,
                   pending=() if race else ("confirm",))
        self.play("recovered", recovered, generation + 1, "unconfirmed")
        self.state("quarantined", generation + 1, current=current, denied=candidate, revoked=True)
        self.stage("no-automatic-retry", candidate, "update_ineligible")

    def confirmed(self):
        self.play("first-b", "B", 2, short=True, confirm=True)
        self.state("confirmed-b", 3, current="B")
        self.play("cold-b", "B", 3)
        self.state("cold-b", 3, current="B", unchanged=True)
        self.stage("later", "C")
        self.state("ready-c", 4, current="B", ready="C")

    def run(self):
        self.begin("rejected")
        self.stage("truncated", "B", "module_missing")
        self.stage("mixed-bytes", "B", "module_digest")
        self.stage("wrong-signature", "B", "manifest_signature")
        if "X" in self.files:
            self.stage("foreign", "X", "baseline_mismatch")
        self.stage("good", "B")
        self.state("ready", 1, ready="B")
        if self.info["preflight"]:
            self.begin("issuer-c")
            self.stage("clean", "C")
            self.state("ready", 1, ready="C")
            return
        self.withhold("B")
        self.state("missing", 1, ready="B", lost="B", unchanged=True)
        self.play("same-launch", "A", 2, "candidate_changed")
        self.state("quarantined", 2, denied="B", lost="B", revoked=True)
        self.stage("no-retry", "B", "update_ineligible")

        self.begin("denied-attempt")
        self.stage("first", "B")
        self.state("ready", 1, ready="B")
        with self.locked():
            self.play("same-launch", "A", 1, "attempt_write")
            self.state("locked", 1, ready="B", revoked=True, unchanged=True, pending=("attempt", "quarantine"))
        self.play("reopened", "A", 2, "unconfirmed", short=True)
        self.state("quarantined", 2, denied="B", revoked=True)

        for case in ("denied-confirm", "late-confirm"):
            self.begin(case)
            self.stage("first", "B")
            self.state("ready", 1, ready="B")
            self.interrupt(case == "late-confirm")

        self.begin("later-confirm")
        self.stage("first", "B")
        self.state("ready", 1, ready="B")
        self.confirmed()
        self.interrupt(False, later=True)

        self.begin("later-write")
        self.stage("first", "B")
        self.state("ready", 1, ready="B")
        self.confirmed()
        with self.locked():
            self.play("same-launch", "B", 4, "attempt_write")
            self.state("locked", 4, current="B", ready="C", revoked=True, unchanged=True,
                       pending=("attempt", "quarantine"))
        self.play("second-cold", "B", 5, "unconfirmed", short=True)
        self.state("isolated", 5, current="B", denied="C", revoked=True)
        self.stage("no-retry", "C", "update_ineligible")
        self.play("third-cold", "B", 5, short=True)
        self.state("stable", 5, current="B", denied="C", revoked=True, unchanged=True)

        self.begin("later-missing")
        self.stage("first", "B")
        self.state("ready", 1, ready="B")
        self.confirmed()
        self.withhold("C")
        self.state("missing", 4, current="B", ready="C", unchanged=True, lost="C")
        self.play("same-launch", "B", 5, "candidate_changed")
        self.state("isolated", 5, current="B", denied="C", lost="C", revoked=True)
        self.withhold("B")
        self.state("lost-current", 5, current="B", denied="C", lost="BC", revoked=True, unchanged=True)
        self.play("damaged-current", "A", 6, "confirmed_changed")
        self.state("back-to-a", 6, denied="CB", lost="BC", revoked=True)

    def result(self):
        self.run()
        return dict(schema=SCHEMA, input=self.info, game=self.game, events=self.events, windows=self.windows)


def replay(out, pin):
    report = out / "report.json"
    require(digest(report) == pin, "wrong report digest")
    data = read(report)
    require(data["schema"] == SCHEMA, "wrong evidence type")
    actual = Exercise(out, data["input"]).result()
    require(json.loads(json.dumps(actual, allow_nan=False)) == data, "incomplete or changed recovery evidence")
    return dict(ok=True, pin=pin, game=data["game"], preflight=data["input"]["preflight"],
                events=len(data["events"]), windows=len(data["windows"]),
                frames=sum(w["frames"] for w in data["windows"].values()),
                samples=sum(w["samples"] for w in data["windows"].values()))


def record(args):
    out, app = args.out, args.app
    versions = {"A": (app / "business", args.a_pin), "B": (args.candidate, args.b_pin),
                "C": (args.candidate_c, args.c_pin)}
    if args.other_candidate:
        versions["X"] = (args.other_candidate, args.other_pin)
    require(sys.platform == "win32" and not out.exists() and not out.is_relative_to(ROOT) and
            not app.is_relative_to(ROOT) and not out.is_relative_to(app)
            and not any(out.is_relative_to(p) for p, _ in versions.values()), "fresh, separate Windows output required")
    game = read(app / "business" / MANIFEST)["baseline"]["application"]
    key = {"starfall": "fall-preview", "starport": "port-preview"}[game]
    baseline = checks.inspect(key, app, args.a_pin)
    require(baseline.sdk == args.sdk_pin and baseline.trust == args.trust, "wrong SDK or trusted identity")
    out.mkdir(parents=True)
    for version, (source, pin) in versions.items():
        require(inventory(source)[MANIFEST] == pin, f"{version} manifest mismatch")
        shutil.copytree(source, out / "sealed" / version, copy_function=shutil.copyfile)
    info = dict(out=str(out), preflight=args.preflight, sdk=args.sdk_pin, trust=args.trust,
                pins={v: p for v, (_, p) in versions.items()}, issuer=digest(args.issuer), dotnet=digest(args.dotnet))
    evidence = Exercise(out, info, args).result()
    require(checks.inspect(key, app, args.a_pin) == baseline, "application changed during capture")
    for version, (source, _) in versions.items():
        require(inventory(source) == inventory(out / "sealed" / version), "source changed during capture")
    save(out / "report.json", evidence)
    return replay(out, digest(out / "report.json"))


def main():
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--verify", metavar="REPORT_SHA256")
    parser.add_argument("--preflight", action="store_true", help="CPU-only issuance, no game launched")
    for key in ("app", "candidate", "candidate-c", "issuer", "dotnet", "other-candidate"):
        parser.add_argument("--" + key, type=Path)
    for key in ("sdk-pin", "trust", "a-pin", "b-pin", "c-pin", "other-pin"):
        parser.add_argument("--" + key)
    args = parser.parse_args()
    args.out = args.out.resolve()
    inputs = [k for k in vars(args) if k not in ("out", "verify", "preflight")]
    if args.verify:
        if args.preflight or any(getattr(args, k) for k in inputs):
            parser.error("--verify only takes the report pin and --out")
        result = replay(args.out, args.verify)
    else:
        if bool(args.other_candidate) != bool(args.other_pin):
            parser.error("foreign B takes both --other-candidate and --other-pin")
        for key in inputs:
            value = getattr(args, key)
            if not value and not key.startswith("other_"):
                parser.error("missing --" + key.replace("_", "-"))
            if isinstance(value, Path):
                setattr(args, key, value.resolve(strict=True))
        result = record(args)
    print(json.dumps(result))


if __name__ == "__main__":
    main()
