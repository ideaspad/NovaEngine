"""Public placement exercise. The selector can only propose a preview.

The caller reserves the RFEDIT-03 Windows resources and supplies one bounded
choice per display. The original 180-second host watchdogs remain in force.
"""
from copy import deepcopy
from hashlib import sha256
import json
import os
from pathlib import Path
import shutil
import sys
import time


HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
EDITS = HERE.parents[1] / "edits"
# The legacy preview driver imports load/run.py by its short name. Do not
# shadow the placement launcher when loaded by filename or unittest.
_launcher = sys.modules.pop("run", None)
sys.path[:0] = [str(EDITS), str(ROOT / "tools/qa_cli"), str(ROOT / "tools/asset_baker")]
try:
    import merge_live as host
    import placement_intent
    import verify_merge
finally:
    del sys.path[:3]
    sys.modules.pop("run", None)
    if _launcher is not None:
        sys.modules["run"] = _launcher

pair, require = host.pair, host.require
require(host.ROOT == ROOT and Path(host.__file__).resolve() == EDITS / "merge_live.py"
        and Path(verify_merge.__file__).resolve() == EDITS / "verify_merge.py"
        and Path(placement_intent.__file__).resolve() == ROOT / "tools/qa_cli/placement_intent.py",
        "unexpected placement drivers")


def _check_host_clock():
    # On older Windows Pythons monotonic_ns uses GetTickCount64, which can
    # repeat for a whole frame and does not share QPC's origin. Verify the
    # time base before starting even the first disposable edit.
    frequency = pair.drive.counter("QueryPerformanceFrequency")()
    require(frequency > 0, "invalid host counter frequency")
    read = pair.drive.counter("QueryPerformanceCounter")
    lower = read() * 1_000_000_000 // frequency
    stamp = time.perf_counter_ns()
    upper = read() * 1_000_000_000 // frequency
    require(lower <= stamp <= upper, "placement clock is outside the host QPC interval")


class _Log:
    def __init__(self, out, choose):
        self.out, self.choose = out, choose
        self.case, self.stage = "", "preflight"
        self.choices = []
        self.choices_pin = pair._write(out / "choices.json", self.choices)
        self.steps = out / "steps.jsonl"
        self.steps.touch(exist_ok=False)
        self.steps_hash = sha256()
        self.last_ns = 0

    def mark(self, step, pin):
        stamp = time.perf_counter_ns()
        row = dict(case=self.case, step=step, time_ns=stamp, pin=pin)
        line = (json.dumps(row, sort_keys=True, separators=(",", ":")) + "\n").encode()
        with self.steps.open("ab") as stream:
            stream.write(line)
        self.steps_hash.update(line)
        require(stamp > self.last_ns, "unordered step log")
        self.last_ns = stamp

    def _save(self):
        path = self.out / "choices.json"
        require(host.digest(path) == self.choices_pin, "changed choices")
        pending = self.out / "choices.next"
        pin = pair._write(pending, self.choices)
        pending.replace(path)
        self.choices_pin = pin

    def select(self, items):
        # Preserve the menu even if the callback times out without a decision.
        entry = dict(case=self.case, items=deepcopy(items), decision=None)
        self.choices.append(entry)
        self._save()
        self.mark("menu", host._pin(items))
        self.stage = "choose"
        decision = deepcopy(self.choose(deepcopy(items)))
        pin = host._pin(decision)
        entry["decision"] = decision
        self._save()
        self.mark("decision", pin)
        if decision in ({"action": "decline"}, {"action": "blocked"}):
            raise ValueError("selector stopped: " + decision["action"])
        return decision

    def pins(self):
        steps_pin = self.steps_hash.hexdigest()
        require(host.digest(self.out / "choices.json") == self.choices_pin
                and host.digest(self.steps) == steps_pin, "changed placement record")
        return dict(stepsPin=steps_pin, choicesPin=self.choices_pin)


def _trial(build, pin, root, project, log, *, reordered=False, conflict=False):
    """Use RFEDIT-03's copy and approval rules, with a fresh proposal from the selector."""
    log.case = "reordered/conflict" if conflict else ("reordered" if reordered else "normal")
    log.stage = "register"
    require(root == log.out / "merge" / log.case and project == (root.parent if conflict else root) / "p/work"
            and project.resolve(strict=True) == project and not project.is_relative_to(ROOT), "wrong test copy")
    journal = root / "journal"
    journal.mkdir(parents=True)
    host.merge.register_test_copy(project, journal)
    baseline = host.merge.capture(project)
    a, b = root / "a", root / "b"
    shutil.copytree(project, a / "project")
    require(host.frame.snapshot(a / "project") == baseline[0], "wrong initial snapshot")
    log.stage = "observe"
    with pair._recording(a, build, pin, reordered) as live:
        proof = live.observe()
        log.mark("observe", live.pin)
        log.stage = "menu"
        menu = placement_intent.PlacementMenu(live, proof, locate=pair.frame.locate)
        decision = log.select(menu.items)
        log.stage = "request"
        request = menu.prepare(decision)
        log.mark("request", host._pin(request))
        log.stage = "preview"
        with host.merge.stage(project, journal, live, proof, request, live.preview) as pending:
            log.mark("preview", host._pin(pending.review))
            log.stage = "apply"
            pins = host._apply(root, project, journal, live, proof, request, pending, baseline, reordered, conflict)
            if conflict:
                log.mark("rejected", pins["rejection"])
            else:
                log.mark("committed", pins["result"])
        log.stage = "recheck"
        live.recheck(proof)
    log.stage = "compare"
    pins.update(a=host.digest(a / "summary.json"), b=host.digest(b / "summary.json"))
    host.trace.compare(a, b, a_pin=pins["a"], b_pin=pins["b"])
    return pins


def _case(build, pin, types, log, name):
    log.case, log.stage = name, "source"
    root = log.out / "merge" / name
    project = root / "p/work"
    reordered = name == "reordered"
    require(not root.exists(), "use a new disposable copy")
    pair._source(project, types, False)
    if reordered:
        conflict = _trial(build, pin, root / "conflict", project, log, conflict=True)
        log.stage = "preserve"
        refusal = host.frame.decode((root / "conflict/rejection.json").read_bytes())
        require(host.merge.capture(project)[1] == refusal["preserved"], "concurrent edit lost before restart")
    pins = _trial(build, pin, root, project, log, reordered=reordered)
    if reordered:
        log.stage = "preserve"
        review = host.frame.decode((root / "review.json").read_bytes())
        require(review["versions"] == refusal["preserved"], "previewed a different concurrent edit")
        pins["conflict"] = conflict
    log.stage = "reload"
    pins["p"] = host._reload(build, pin, root, pins, reordered)
    log.mark("reload", pins["p"])
    return pins


def run(build: Path, pin: str, types: Path, out: Path, choose) -> dict:
    """Return evidence pins only after the original verifier replays all eight displays."""
    require(out.absolute() == out.resolve() and not os.path.lexists(out), "new external output required")
    build, types, out = pair._output(build, types, out)
    out.mkdir(parents=True)
    log = _Log(out, choose)
    try:
        require(callable(choose), "missing selector")
        scripts = host._tools()
        host.current.host(build, pin)
        _check_host_clock()
        root = out / "merge"
        root.mkdir()
        cases = {name: _case(build, pin, types, log, name) for name in ("normal", "reordered")}
        log.stage = "verify"
        require(host._tools() == scripts, "changed experiment")
        summary = dict(task=host.TASK, build=pin, scripts=scripts, cases=cases)
        merge_pin = pair._write(root / "summary.json", summary)
        replay = verify_merge.verify(root, pin=merge_pin)
        require(replay["pin"] == merge_pin and host._tools() == scripts, "changed verification inputs")
        return dict(mergePin=merge_pin, **log.pins())
    except Exception as error:
        pair._write(out / "failure.json", dict(case=log.case, stage=log.stage, build=pin,
                                             error=type(error).__name__, reason=str(error)))
        raise
