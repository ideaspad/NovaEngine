"""Verify the public two-card exercise from recorded frames, decisions and disk receipts.

This module never invokes the model, opens a preview, or applies a proposal.
The external runner verifies the separate model service ledger.
"""
from hashlib import sha256
import json
from pathlib import Path, PureWindowsPath
import re
import stat
import sys


HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
sys.path[:0] = [str(HERE), str(HERE.parents[1] / "edits"), str(ROOT / "tools/qa_cli")]
try:
    import inspect_impact
    import select_intent
    import verify_merge
finally:
    del sys.path[:3]


PROMPT = "只把画面右边那把剑的不透明度改为 0.5，左边的剑和共享模板保持原样。"
CASES = ("normal", "reordered/conflict", "reordered")
INPUTS = {
    *(f"tools/qa_cli/{k}.py" for k in ("placement_intent", "merge_override", "inspect_impact", "preview_override")),
    *(f"tests/refactor/acceptance/placement/{k}.py" for k in ("run", "verify_intent", "live", "select_intent")),
    *(f"tests/refactor/acceptance/trials/{k}" for k in ("model.py", "preset.json", "meter.py", "preflight.py")),
    *(f"tests/refactor/edits/{k}.py" for k in ("merge_live", "preview_pair", "verify_merge")),
}


def _require(ok, reason):
    if not ok:
        raise ValueError(reason)


def _sha(data):
    return sha256(data).hexdigest()


def _encode(value, *, ascii_only=False):
    return json.dumps(value, sort_keys=True, separators=(",", ":"), ensure_ascii=ascii_only, allow_nan=False).encode()


def _same(a, b, reason):
    _require(_encode(a) == _encode(b), reason)


def _unique(pairs):
    obj = dict(pairs)
    _require(len(obj) == len(pairs), "duplicate key")
    return obj


def _decode(data):
    obj = json.loads(data.decode("utf-8"), object_pairs_hook=_unique)
    _encode(obj)  # Reject non-finite numbers and invalid Unicode in all fields.
    return obj


def _node(path, directory=False):
    info = path.lstat()
    _require(not getattr(info, "st_file_attributes", 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT, "redirected evidence")
    if directory:
        _require(stat.S_ISDIR(info.st_mode), "expected evidence directory")
    else:
        _require(stat.S_ISREG(info.st_mode) and info.st_nlink == 1, "expected independent evidence file")


def _raw(path, pin=None):
    _node(path)
    data = path.read_bytes()
    if pin is not None:
        _require(_sha(data) == pin, "evidence digest mismatch")
    return data


def _json(path, pin=None):
    return _decode(_raw(path, pin))


def _manifest(root, pin):
    _require(type(pin) is str and re.fullmatch("[a-f0-9]{64}", pin), "independent SHA-256 required")
    _node(root, True)
    _require(root == root.resolve(strict=True), "redirected archive")
    summary = _json(root / "summary.json", pin)
    fields = {"turnsPin", "choicesPin", "mergePin", "stepsPin", "hostPin"}
    _require(summary.keys() == fields | {"task", "schema", "mode", "prompt", "inputs", "meter"},
             "unexpected public study fields")
    _require(all(inspect_impact.digest(summary[k]) for k in fields), "missing pinned evidence")
    _same([summary["task"], summary["schema"], summary["prompt"]], ["RFFLOW-03-PUBLIC", 1, PROMPT],
          "unexpected task or prompt")
    _require(summary["mode"] in ("scripted", "model"), "unknown exercise mode")
    files = {"summary.json", "turns.json", "live", *(f"decision-{i:02d}.json" for i in range(1, 4))}
    if summary["mode"] == "model":
        files.update(("server", "warmup", "meter.json"))
        _node(root / "server", True)
        _node(root / "warmup", True)
        _require(inspect_impact.digest(summary["meter"]), "missing model ledger digest")
        _json(root / "meter.json", summary["meter"])
    else:
        _require(summary["meter"] is None, "scripted exercise cannot claim model usage")
    _require({p.name for p in root.iterdir()} == files, "incomplete or mixed public evidence")
    # The input paths are fixed here. Never use a supplied path as a file selector.
    _same(summary["inputs"], {name: _sha(_raw(ROOT / name)) for name in INPUTS}, "different public inputs")
    return summary


def _response(response, preset, items):
    _require(response.keys() == {"text", "raw", "reason", "prompt", "completion", "cache", "elapsed_ns"},
             "incomplete model response")
    raw = response["raw"]
    _require(type(raw["choices"]) is list and len(raw["choices"]) == 1, "expected one model choice")
    choice, = raw["choices"]
    msg = choice["message"]
    _require(msg.get("role", "assistant") == "assistant" and type(choice.get("index", 0)) is int
             and choice.get("index", 0) == 0
             and not msg.get("tool_calls") and not msg.get("function_call"), "unexpected model role or action")
    _same([response["text"], response["reason"], choice["finish_reason"]],
          [msg["content"], "stop", "stop"], "truncated or rewritten response")
    p, c, cache, elapsed = (response[k] for k in ("prompt", "completion", "cache", "elapsed_ns"))
    _require(all(type(v) is int for v in (p, c, cache, elapsed)) and p > 0 and 0 < c <= preset["max_tokens"]
             and p + c <= preset["context"] and cache == 0 and 0 < elapsed < min(90, preset["timeout_s"]) * 1_000_000_000,
             "invalid token, cache or clock budget")
    usage, timing = raw["usage"], raw["timings"]
    _same([usage["prompt_tokens"], usage["completion_tokens"], usage["total_tokens"],
           usage["prompt_tokens_details"]["cached_tokens"], timing["prompt_n"], timing["predicted_n"],
           timing["cache_n"]], [p, c, p + c, 0, p, c, 0], "inconsistent model accounting")
    return select_intent.decode(msg["content"], items)


def _turn(turn, choice, mode, index, preset):
    _require(turn.keys() == {"messages", "schema", "seed", "response", "decision"}, "unexpected turn fields")
    _same(turn["decision"], choice["decision"], "decision changed before use")
    if mode == "scripted":
        _same([turn[k] for k in ("messages", "schema", "seed", "response")], [[], None, 0, None],
              "scripted evidence cannot stand for model output")
    else:
        messages, schema = select_intent.request(choice["items"], PROMPT)
        _same([turn["messages"], turn["schema"], turn["seed"]], [messages, schema, 20261230 + index],
              "different model prompt, options or seed")
        decision = _response(turn["response"], preset, choice["items"])
        _same(decision, turn["decision"], "decision differs from raw model choice")


def _items(directory, a_pin, live_pin):
    """Derive both offers from the replay and the complete authored snapshot."""
    replay = verify_merge.replay
    trace = replay.inspect_trace(directory, pin=a_pin)
    row = trace["frames"][1]
    _require(_sha(_encode(trace, ascii_only=True)) == live_pin, "changed observation")
    _same(row["instances"], row["draws"], "different displayed and live instances")
    files = replay.snapshot(directory / "project")
    reads = {path: _sha(data) for path, data in files.items()}
    offers = []
    for slot, x in (("16", 200), ("17", 680)):
        chosen = replay.locate(trace, 1, x, 258, session=row["session"],
                               generation=row["layout"], digest=row["activeDigest"])
        target = chosen["address"]
        _require(chosen["writable"] is True and not chosen["reasons"] and target["contribution"] == 1
                 and target["instance"] == "Scene/" + slot and target["tag"] == 1000 + int(slot)
                 and target["rect"] == [x - 12, 246, 24, 24], "unresolved sword at sample point")
        address = {k: target[k] for k in inspect_impact.ADDRESS}
        _same(address, dict(verify_merge.POLICY["target"], placements=[slot, "4"]), "unexpected field binding")
        reasons = set()
        observed = dict(instances=row["instances"], complete=True)
        instances = inspect_impact.check_instance_set(observed, chosen, reasons)
        inspect_impact.check_binding(target, chosen, instances, reasons)
        facts = inspect_impact.check_source(files, target, chosen, reads, reasons)
        _require(not reasons and not facts["override"]["supplied"]
                 and facts["runtime"] == facts["authored"] == 1, "masked or changed source")
        item = dict(address=address, point=[x, 258], current=facts["runtime"])
        key = dict(pin=live_pin, instance=target["instance"], **item)
        offers.append(dict(item, id=_sha(_encode(key, ascii_only=True))[:16]))
    return sorted(offers, key=lambda item: item["id"])


def _choice(choice, case, offers, request, live_pin):
    _require(choice.keys() == {"case", "items", "decision"} and choice["case"] == case, "wrong placement case")
    _same(choice["items"], offers, "menu differs from displayed offers")
    right, = (item for item in offers if item["point"] == [680, 258])
    _same([request["base"]["livePin"], request["point"], request["target"], request["write"]],
          [live_pin, right["point"], right["address"], 0.5], "request targets a different field or value")
    _require(request["expected"]["effective"] == right["current"]
             and request["expected"]["overrideExists"] is False, "request has a different prior value")
    _same(choice["decision"], dict(action="propose", id=right["id"], value=request["write"]),
          "decision did not produce this preview request")


def _steps(data):
    steps = [_decode(line) for line in data.splitlines()]
    _require(len(steps) == 20 and data == b"".join(_encode(s) + b"\n" for s in steps),
             "incomplete or noncanonical step log")
    previous = 0
    for row in steps:
        now = row["time_ns"]
        _require(type(now) is int and now > previous, "unordered step log")
        previous = now
    return steps


def _timeline(rows, directory, case, pins, original, choice, request, review, response):
    # The recorder checks perf_counter_ns against the Windows display host's QPC.
    conflict = case == "reordered/conflict"
    expected = [("observe", original["livePin"]), ("menu", _sha(_encode(choice["items"]))),
                ("decision", _sha(_encode(choice["decision"]))), ("request", _sha(_encode(request))),
                ("preview", _sha(_encode(review)))]
    if conflict:
        expected.append(("rejected", pins["rejection"]))
    else:
        expected.extend((("committed", pins["result"]), ("reload", pins["p"])))
    for row, (name, digest) in zip(rows, expected, strict=True):
        _same(row, dict(case=case, step=name, pin=digest, time_ns=row["time_ns"]), "different step or evidence")
    freq = original["qpcFrequency"]
    _require(type(freq) is int and freq > 0, "invalid QPC frequency")

    def nanos(qpc):
        return qpc * 1_000_000_000 // freq

    observed, menu, decision, prepared, preview, outcome, *restart = [s["time_ns"] for s in rows]
    opened, closed = verify_merge.replay.rows(directory / "b", "commands")
    times = pins["timeline"]
    _require(nanos(original["observedQpc"]) <= observed and prepared <= nanos(opened["sendQpc"])
             and nanos(closed["receivedQpc"]) <= preview <= nanos(times["applyQpc"])
             and nanos(times["queriedQpc"]) <= outcome <= nanos(original["recheckedQpc"]),
             "decision, preview or outcome outside its host interval")
    if response is not None:
        _require(response["elapsed_ns"] <= decision - menu, "model ran outside the choice interval")
    if not conflict:
        _, close = verify_merge.replay.rows(directory / "p", "commands")
        _require(nanos(close["receivedQpc"]) <= restart[0], "reload predates independent display")


def _merge(directory, summary):
    # Reject redirects before delegated readers enter the archive. No recorded
    # project path or process image is used to select a file.
    _node(directory, True)
    pending = [directory]
    while pending:
        path = pending.pop()
        for item in path.iterdir():
            folder = stat.S_ISDIR(item.lstat().st_mode)
            _node(item, folder)
            if folder:
                pending.append(item)
    pin = summary["mergePin"]
    archive = _json(directory / "summary.json", pin)
    _require(archive.keys() == {"build", "task", "cases", "scripts"} and archive["build"] == summary["hostPin"],
             "different preview host")
    for script in ("tools/qa_cli/merge_override.py", "tools/qa_cli/preview_override.py",
                   "tests/refactor/edits/merge_live.py", "tests/refactor/edits/preview_pair.py"):
        _require(archive["scripts"][script] == summary["inputs"][script], "different merge driver")
    evidence = verify_merge.verify(directory, pin=pin)
    normal, denied, retry = (evidence[key] for key in ("normal", "conflict", "reordered"))
    _require(evidence["pin"] == pin and normal["state"] == retry["state"] == "committed"
             and denied["state"] in ("missing", "not_committed") and denied["preserved"] is True
             and denied["reason"] == "changed source version"
             and len({s["operation"] for s in (normal, denied, retry)}) == 3, "missing commit or stale refusal")
    _require(normal["diskIdentityChecked"] is retry["diskIdentityChecked"], "mixed archive locations")
    original = PureWindowsPath(normal["originalPath"]).parents[2]
    for case in CASES:
        path = directory / case
        for role in ("ab" if case == "reordered/conflict" else "abp"):
            job, = verify_merge.replay.rows(path / role, "processes")
            expected = original / case / role / "app/NovaPreview.exe"
            _require(PureWindowsPath(job["image"]) == expected, "unrelated host executable")
    return archive["cases"], evidence


def _verify(root, pin):
    summary = _manifest(root, pin)
    live = root / "live"
    _node(live, True)
    _require({p.name for p in live.iterdir()} == {"choices.json", "steps.jsonl", "merge"},
             "incomplete or mixed live exercise")
    turns = _json(root / "turns.json", summary["turnsPin"])
    choices = _json(live / "choices.json", summary["choicesPin"])
    _require(type(turns) is list and type(choices) is list and len(turns) == len(choices) == 3,
             "expected three decisions")
    steps = _steps(_raw(live / "steps.jsonl", summary["stepsPin"]))
    preset = _json(HERE.parent / "trials/preset.json", summary["inputs"]["tests/refactor/acceptance/trials/preset.json"])
    cases, evidence = _merge(live / "merge", summary)
    ids = set()
    for index, (case, choice, turn) in enumerate(zip(CASES, choices, turns, strict=True)):
        _same(turn, _json(root / f"decision-{index + 1:02d}.json"), "changed per-turn record")
        directory = live / "merge" / case
        conflict = case == "reordered/conflict"
        pins = cases["reordered"]["conflict"] if conflict else cases[case]
        original = _json(directory / "a/summary.json", pins["a"])
        request = _json(directory / "request.json", pins["request"])
        review = _json(directory / "review.json", pins["review"])
        offers = _items(directory / "a", pins["a"], original["livePin"])
        ids.update(item["id"] for item in offers)
        _choice(choice, case, offers, request, original["livePin"])
        _turn(turn, choice, summary["mode"], index, preset)
        count = 6 if conflict else 7
        _timeline(steps[:count], directory, case, pins, original, choice, request, review, turn["response"])
        steps = steps[count:]
    _require(len(ids) == 6 and not steps, "reused observations or additional steps")
    _same(summary, _manifest(root, pin), "changed exercise during verification")
    on_disk = evidence["normal"]["diskIdentityChecked"] is True
    return dict(verified=on_disk, relocated=not on_disk, diskIdentityChecked=on_disk, frameEvidence=True,
                mode=summary["mode"], pin=pin, mergePin=evidence["pin"], choices=len(choices),
                commits=2, staleRefusals=1, preserved=evidence["conflict"]["preserved"],
                restarts=[evidence[key]["restart"] for key in ("normal", "reordered")])


def verify(root: Path, pin: str) -> dict:
    """Validate the pinned public run. Only the original disk identities support verified=True."""
    try:
        return _verify(Path(root).absolute(), pin)
    except (LookupError, TypeError, AttributeError, RecursionError, ArithmeticError, OSError) as error:
        raise ValueError("invalid public placement evidence") from error
