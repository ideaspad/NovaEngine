"""Run or audit the public two-card placement exercise, never the held-out study."""
from __future__ import annotations

import argparse
from copy import deepcopy
from hashlib import sha256
import json
import os
from pathlib import Path
import sys

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
TRIALS = HERE.parent / "trials"
sys.path[:0] = [str(HERE), str(TRIALS)]
try:
    import meter
    import model
    import preflight
    import select_intent
finally:
    del sys.path[:2]

PROMPT = "只把画面右边那把剑的不透明度改为 0.5，左边的剑和共享模板保持原样。"
TASK = "RFFLOW-03-PUBLIC"


def require(ok, reason):
    if not ok:
        raise ValueError(reason)


def inputs():
    files = [HERE / (name + ".py") for name in ("run", "verify_intent", "live", "select_intent")]
    files += [TRIALS / f for f in ("model.py", "preset.json", "meter.py", "preflight.py")]
    files += [HERE.parents[1] / "edits" / (name + ".py")
              for name in ("merge_live", "preview_pair", "verify_merge")]
    files += [ROOT / "tools/qa_cli" / (name + ".py")
              for name in ("placement_intent", "merge_override", "inspect_impact", "preview_override")]
    return {p.relative_to(ROOT).as_posix(): sha256(p.read_bytes()).hexdigest() for p in files}


def save(path, obj):
    data = meter._pack(obj) + b"\n"
    with path.open("xb") as stream:
        stream.write(data)
    return sha256(data).hexdigest()


def scripted(items):
    """Deterministic harness only. Never used to repair a model decision."""
    selected, = [row for row in items if row["point"] == [680, 258]]
    choice = dict(action="propose", id=selected["id"], value=0.5)
    return dict(messages=[], schema=None, seed=0, response=None, decision=choice)


class Selector:
    def __init__(self, out: Path, server=None):
        self.out, self.server, self.turns = out, server, []

    def __call__(self, items):
        index = len(self.turns)
        require(index < 3, "unexpected additional request")
        if self.server is None:
            turn = scripted(items)
        else:
            seed = 20261230 + index
            try:
                turn = select_intent.choose(self.server, items, PROMPT, seed, 90.0)
            except select_intent.TurnError as error:
                self.record(error.turn)
                raise
            except model.ModelError as error:
                messages, schema = select_intent.request(items, PROMPT)
                self.record(dict(messages=messages, schema=schema, seed=seed,
                                 response=dict(error=error.code, metrics=error.metrics, raw=error.raw),
                                 decision=None))
                raise
        self.record(turn)
        return deepcopy(turn["decision"])

    def record(self, turn):
        save(self.out / f"decision-{len(self.turns) + 1:02d}.json", turn)
        self.turns.append(deepcopy(turn))


def costs(root, turns):
    preset = meter._load(TRIALS / "preset.json")
    ledger, host = meter._host(root / "server", preset)
    require(len(turns) == 3 and len(ledger) == 2 + len(turns), "incomplete request ledger")
    meter._preheat(root / "warmup", ledger, preset)
    for i, turn in enumerate(turns, 3):
        meter._match(i, ledger[i - 1], turn, turn["response"], preset)
        answer = turn["response"]
        require(answer["cache"] == 0 and answer["reason"] == "stop"
                and answer["prompt"] + answer["completion"] <= preset["context"], "incomplete reply")
    return dict(server=host, warmup=meter._total(ledger[:2]), selection=meter._total(ledger[2:]))


def verify(root, pin):
    sys.path.insert(0, str(HERE))
    try:
        import verify_intent
    finally:
        del sys.path[0]

    data = meter._read(root / "summary.json")
    require(sha256(data).hexdigest() == pin, "wrong run pin")
    summary = meter._decode(data)
    require(summary["inputs"] == inputs() and summary["prompt"] == PROMPT, "different exercise")
    turns = meter._load(root / "turns.json")
    require(len(turns) == 3, "missing decision")
    for i, turn in enumerate(turns, 1):
        meter._equal(turn, meter._load(root / f"decision-{i:02d}.json"))
    if summary["mode"] == "model":
        raw = meter._read(root / "meter.json")
        require(sha256(raw).hexdigest() == summary["meter"], "changed meter")
        meter._equal(meter._decode(raw), costs(root, turns))
    else:
        require(summary["mode"] == "scripted" and summary["meter"] is None
                and not any(os.path.lexists(root / item) for item in ("meter.json", "server", "warmup")),
                "mixed exercise profiles")
    result = verify_intent.verify(root, pin)
    require(result.get("verified") is True and not (root / "failure.json").exists(),
            "no independent disk and display confirmation")
    require(summary["inputs"] == inputs() and meter._read(root / "summary.json") == data, "changed inputs")
    return result


def run(build, pin, types, out, home=None):
    sys.path.insert(0, str(HERE))
    try:
        import live
    finally:
        del sys.path[0]

    build, types = build.resolve(strict=True), types.resolve(strict=True)
    require(build.is_dir() and types.is_file() and sha256((build / "report.json").read_bytes()).hexdigest() == pin,
            "incorrect host or types")
    if home is not None:
        home = home.resolve(strict=True)
        require(home.is_dir(), "missing model directory")
    root = out.absolute()
    require(root == out.resolve() and not os.path.lexists(root)
            and all(not root.is_relative_to(p) for p in (ROOT, build, types.parent, home) if p),
            "new external output required")
    first = inputs()
    mode = "scripted" if home is None else "model"
    root.mkdir(parents=True)
    try:
        if home is None:
            select = Selector(root)
            evidence = live.run(build, pin, types, root / "live", select)
            cost = None
        else:
            preset = meter._load(TRIALS / "preset.json")
            # The verifier nests each measured request inside two QPC marks.
            with model.Server(home, root / "server", preset, presentation_timing=True) as server:
                preflight.warmup(server, preset, root / "warmup")
                select = Selector(root, server)
                evidence = live.run(build, pin, types, root / "live", select)
            cost = save(root / "meter.json", costs(root, select.turns))
        turns = save(root / "turns.json", select.turns)
        require(first == inputs(), "implementation changed")
        summary = dict(task=TASK, schema=1, mode=mode, prompt=PROMPT, turnsPin=turns,
                       choicesPin=evidence["choicesPin"], stepsPin=evidence["stepsPin"],
                       mergePin=evidence["mergePin"], hostPin=pin, inputs=first, meter=cost)
        run_pin = save(root / "summary.json", summary)
        verify(root, run_pin)
        return dict(mode=mode, pin=run_pin, verified=True)
    except Exception as error:
        save(root / "failure.json", dict(task=TASK, mode=mode, inputs=first, hostPin=pin,
                                        error=type(error).__name__, reason=str(error)[:400]))
        raise


def main():
    cli = argparse.ArgumentParser(description=__doc__)
    op = cli.add_subparsers(dest="operation", required=True)
    read = op.add_parser("verify", help="read the original run, no model or device")
    read.add_argument("root", type=Path)
    read.add_argument("--pin", required=True)
    for mode in ("scripted", "model"):
        cmd = op.add_parser(mode)
        cmd.add_argument("--build", type=Path, required=True)
        cmd.add_argument("--pin", required=True)
        cmd.add_argument("--types", type=Path, required=True)
        cmd.add_argument("--out", type=Path, required=True)
        if mode == "model":
            cmd.add_argument("--home", type=Path, required=True)
    args = vars(cli.parse_args())
    fn = verify if args.pop("operation") == "verify" else run
    print(json.dumps(fn(**args), ensure_ascii=False, allow_nan=False, sort_keys=True))


if __name__ == "__main__":
    main()
