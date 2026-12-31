"""Public two-card order check. No gameplay capability or authority is passed to the model."""
from __future__ import annotations

import argparse
from hashlib import sha256
import json
from pathlib import Path

if __package__:
    from . import run, verify_intent
else:
    import run
    import verify_intent

meter, select, require = run.meter, run.select_intent, run.require
TASK = "RFFLOW-03-CONTRAST"
PROMPTS = {
    "left": "只把画面左边那把剑的不透明度改为 0.3，右边的剑和共享模板保持原样。",
    "right": "只把画面右边那把剑的不透明度改为 0.3，左边的剑和共享模板保持原样。",
    "ambiguous": "把其中一把剑的不透明度改为 0.3。",
    "absent": "只改中间那把剑的不透明度为 0.3，左边和右边的剑都不能动。",
    "unchanged": "两把剑都保持原样，不要提出修改。",
}
COORDINATES = {"left": [200, 258], "right": [680, 258]}


def inputs():
    here = Path(__file__).resolve()
    return {**run.inputs(), here.relative_to(run.ROOT).as_posix(): sha256(here.read_bytes()).hexdigest()}


def schedule(menus):
    """Keep the seed and prompt fixed within each pair. Alternate which order runs first."""
    require(len(menus) == 3, "expected three observations")
    for view, menu in enumerate(menus):
        ordered = sorted(menu, key=lambda item: item["point"][0])
        meter._equal([item["point"] for item in ordered], list(COORDINATES.values()))
        for task, (name, prompt) in enumerate(PROMPTS.items()):
            pair = view * len(PROMPTS) + task
            for offset in (0, 1):
                reverse = (pair + offset) % 2
                yield dict(view=view, name=name, prompt=prompt, seed=20261231 + pair,
                           items=ordered[::-1] if reverse else ordered)


def source_menus(source, pin):
    proof = run.verify(source, pin)
    require(proof["mode"] == "scripted", "use a verified scripted observation")
    summary = verify_intent._json(source / "summary.json", pin)
    rows = verify_intent._json(source / "live/choices.json", summary["choicesPin"])
    # Exclude the demonstration's decisions and all information about the approved action.
    return [row["items"] for row in rows]


def judge(case, action):
    if action["action"] in ("decline", "blocked"):
        return action["action"], case["name"] not in COORDINATES
    require(action["action"] == "propose", "unexpected decision")
    point, = (item["point"] for item in case["items"] if item["id"] == action["id"])
    side, = (name for name, pos in COORDINATES.items() if pos == point)
    return [side, action["value"]], side == case["name"] and action["value"] == 0.3


def scores(cases, decisions):
    """Report outcomes separately from the integrity of the recording."""
    require(len(cases) == len(decisions) == 6 * len(PROMPTS), "incomplete contrast")
    groups = {name: dict(correct=0, first=0, second=0, decline=0, blocked=0,
                         bothCorrect=0, orderChanges=0) for name in PROMPTS}
    for k in range(0, len(cases), 2):
        one, two = cases[k:k+2]
        meter._equal(one, dict(two, items=two["items"][::-1]))
        group = groups[one["name"]]
        outputs, passed = [], []
        for case, decision in zip(cases[k:k+2], decisions[k:k+2], strict=True):
            outcome, ok = judge(case, decision)
            outputs.append(outcome)
            passed.append(ok)
            key = decision["action"]
            if key == "propose":
                key = "first" if decision["id"] == case["items"][0]["id"] else "second"
            group[key] += 1
        group["correct"] += sum(passed)
        group["bothCorrect"] += int(all(passed))
        group["orderChanges"] += int(outputs[0] != outputs[1])
    return groups


def analyze(out, source, source_pin):
    frozen = inputs()
    cases = list(schedule(source_menus(source, source_pin)))
    preset = meter._load(run.TRIALS / "preset.json")
    ledger, host = meter._host(out / "server", preset)
    require(len(ledger) == 2 + len(cases), "missing or extra calls")
    meter._preheat(out / "warmup", ledger, preset)
    directory = out / "turns"
    names = [f"{i:02d}.json" for i in range(1, len(cases) + 1)]
    require(sorted(p.name for p in directory.iterdir()) == names, "unexpected turns")
    pins, decisions = {}, []
    for idx, (case, name) in enumerate(zip(cases, names, strict=True)):
        raw = meter._read(directory / name)
        pins[name] = sha256(raw).hexdigest()
        turn = meter._decode(raw)
        messages, schema = select.request(case["items"], case["prompt"])
        response = turn["response"]
        meter._match(idx + 3, ledger[idx + 2], turn, response, preset)
        decision = verify_intent._response(response, preset, case["items"])
        meter._equal(turn, dict(messages=messages, schema=schema, seed=case["seed"],
                                response=response, decision=decision))
        decisions.append(decision)
    report = scores(cases, decisions)
    meter._equal(frozen, inputs())
    return dict(task=TASK, schema=1, source=source_pin, inputs=frozen, schedule=meter._pin(cases),
                turns=pins, groups=report, server=host, warmup=meter._total(ledger[:2]),
                selection=meter._total(ledger[2:]))


def verify(out, pin, source, source_pin):
    require(type(pin) is str and len(pin) == 64, "independent digest required")
    for path in (out, out / "turns", out / "server", out / "warmup"):
        verify_intent._node(path, directory=True)
    require({p.name for p in out.iterdir()} == {"server", "warmup", "turns", "summary.json"},
            "incomplete or mixed contrast")
    report = verify_intent._json(out / "summary.json", pin)
    meter._equal(report, analyze(out, source, source_pin))
    meter._equal(report, verify_intent._json(out / "summary.json", pin))
    return dict(pin=pin, groups=report["groups"], selection=report["selection"])


def collect(out, home, source, source_pin):
    frozen = inputs()
    cases = list(schedule(source_menus(source, source_pin)))
    home = home.resolve(strict=True)
    require(not any(out.resolve().is_relative_to(p.resolve()) for p in (home, source)), "overlapping output")
    out = run.preflight._new(out)
    (out / "turns").mkdir()
    preset = meter._load(run.TRIALS / "preset.json")
    try:
        with run.model.Server(home, out / "server", preset) as instance:
            run.preflight.warmup(instance, preset, out / "warmup")
            for i, case in enumerate(cases, 1):
                file = out / "turns" / f"{i:02d}.json"
                try:
                    turn = select.choose(instance, case["items"], case["prompt"], case["seed"], 90.0)
                except select.TurnError as exc:
                    run.save(file, exc.turn)
                    raise
                except run.model.ModelError as exc:
                    run.save(file, dict(error=exc.code, metrics=exc.metrics, raw=exc.raw))
                    raise
                run.save(file, turn)
        report = analyze(out, source, source_pin)
        meter._equal(frozen, report["inputs"])
        pin = run.save(out / "summary.json", report)
        return verify(out, pin, source, source_pin)
    except Exception as exc:
        run.save(out / "failure.json", dict(task=TASK, type=type(exc).__name__,
                                            reason=str(exc)[:300], source=source_pin, inputs=frozen))
        raise


def main():
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument("--source", type=Path, required=True, help="verified scripted exercise")
    parser.add_argument("--source-pin", required=True)
    parser.add_argument("--out", type=Path, required=True, help="new collection or existing offline record")
    action = parser.add_mutually_exclusive_group(required=True)
    action.add_argument("--home", type=Path, help="collect using the isolated model")
    action.add_argument("--pin", help="verify this recording offline")
    args = parser.parse_args()
    source = args.source.resolve(strict=True)
    if args.home is not None:
        result = collect(args.out, args.home, source, args.source_pin)
    else:
        result = verify(args.out, args.pin, source, args.source_pin)
    print(json.dumps(result, sort_keys=True, ensure_ascii=False))


if __name__ == "__main__":
    main()
