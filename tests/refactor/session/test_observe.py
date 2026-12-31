"""TEST-011-10 / RFOBS-01. Negative unit cases and an independent CLI consumer.

Run with no arguments for protocol checks. After running run.py, add
--runs PATH --dotnet EXE --out NEW to exercise the four developer builds.
"""

import argparse
import hashlib
import importlib.util
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[3]
OBSERVER = ROOT / "tools/qa_cli/nova_observe.py"
FIXTURES = ROOT / "tests/refactor/fixtures"
spec = importlib.util.spec_from_file_location("nova_observe", OBSERVER)
observer = importlib.util.module_from_spec(spec)
spec.loader.exec_module(observer)


def hello():
    return dict(protocol=1, op="hello", seq=0, generation=1, frame=0, timeNs=0,
                buildId="a" * 64, session="b" * 32, result="ok", reason="none", execution="read",
                project="Other", role="control", hit="unknown", presented="unknown",
                business="unknown", state=None, observation="not_requested", capabilities=dict(
                    path="managed-game-frame", starts=["room"], inputs=["North"], maxElapsedNs=21,
                    commands=["query", "reset", "step"], graphics=False, pointer=False, business=True,
                    fields=["location", "reward"]))


def check(condition, message):
    if not condition:
        raise ValueError(message)


def check_state(actual, fixture, key):
    # Compare types too: in Python a bool otherwise compares equal to zero or one.
    # The socket is fixed throughout one level and declared only at the start.
    expected = dict(fixture[key], level=fixture["level"], socket=fixture["initial"]["socket"])
    check(json.dumps(actual, sort_keys=True) == json.dumps(expected, sort_keys=True), f"{key}: {actual!r}")


class SessionTests(unittest.TestCase):
    def test_untrusted_batches(self):
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder) / "commands.jsonl"
            for bad in (b"", b'{"op":"step","input":"North","elapsedNs":true}',
                        b'{"op":"query","seq":3}', b'{"op":"query","op":"reset"}',
                        b'{"op":"reset","start":"\\ud800"}', b'{"op":"query"}\n\n'):
                path.write_bytes(bad)
                with self.assertRaises(ValueError):
                    observer.read_commands(path, True)
            path.write_bytes(b'{"op":"reset","start":"room"}')
            with self.assertRaises(ValueError):
                observer.read_commands(path, False)

    def test_hello_and_permissions(self):
        initial = hello()
        for wrong in (dict(role="read"), dict(seq=False), dict(session="x"), dict(frame=1),
                      dict(buildId="bad"), dict(capabilities={}), dict(execution="applied"),
                      dict(capabilities=dict(initial["capabilities"], pointer=True)),
                      dict(capabilities=dict(initial["capabilities"], fields=[])),
                      dict(capabilities=dict(initial["capabilities"], fields=["reward", "reward"]))):
            with self.assertRaises(ValueError):
                observer.Session(initial | wrong, initial["buildId"], True)
        session = observer.Session(initial, initial["buildId"], True)
        for cmd in (dict(op="step", input="Right", elapsedNs=2), dict(op="step", input="North", elapsedNs=22),
                    dict(op="reset", start="bad")):
            with self.assertRaises(ValueError):
                session.preflight([{"op": "query"}, cmd])
        session.preflight([dict(op="reset", start="room"), dict(op="step", input="North", elapsedNs=21)])

    def test_no_promotion_of_partial_or_foreign_receipts(self):
        initial = hello()
        session = observer.Session(initial, initial["buildId"], True)
        cmd = dict(op="step", input="North", elapsedNs=20)
        ok = dict(initial, **cmd, seq=1, frame=1, timeNs=20, execution="applied", capabilities=None,
                  observation="failed")
        for wrong in (dict(project="another"), dict(role="read"), dict(protocol=True), dict(seq=True),
                      dict(seq=2), dict(op="query"), dict(execution="unknown"), dict(input="South"),
                      dict(elapsedNs=19), dict(timeNs=99), dict(session="c" * 32), dict(buildId="d" * 64),
                      dict(generation=2), dict(frame=2), dict(hit="known"), dict(presented="yes"),
                      dict(result="denied"), dict(state={"done": True}), dict(business="known"),
                      dict(observation="available"), dict(observation="unregistered"), dict(start="room"),
                      dict(business="known", state={"location": 5, "reward": True}),
                      dict(business="known", observation="available", state={"location": 5}),
                      dict(business="known", observation="available", state={"location": 5, "reward": None})):
            with self.subTest(wrong=wrong), self.assertRaises(ValueError):
                session.accept(cmd, ok | wrong)
            self.assertEqual((session.frame, session.seq), (0, 0))
        # A project can lose observation even when the command executed.
        self.assertFalse(session.accept(cmd, ok))
        self.assertEqual((session.frame, session.seq), (1, 1))
        self.assertEqual(session.request(dict(op="query"))["seq"], 2)
        read = dict(ok, op="query", seq=2, input=None, elapsedNs=None, execution="read",
                    business="known", observation="available", state={"location": 5, "reward": False})
        self.assertTrue(session.accept(dict(op="query"), read))

    def test_business_assertions_are_independent(self):
        fixture = json.loads((FIXTURES / "circuit.json").read_bytes())
        valid = dict(fixture["afterSecondPress"], level=1, socket=fixture["initial"]["socket"])
        check_state(valid, fixture, "afterSecondPress")
        for change in (dict(won=True), dict(won=0), dict(matched=1), dict(socket=[5, 3])):
            with self.assertRaises(ValueError):
                check_state(valid | change, fixture, "afterSecondPress")


def invoke(args, label, project, commands, expected, *, control=False, wrong_pin=False):
    host = args.runs / project / "app/SessionGame.dll"
    out = args.out / label
    pin = hashlib.sha256(host.read_bytes()).hexdigest()
    argv = [sys.executable, "-I", "-B", str(OBSERVER), "--host", str(host), "--dotnet", str(args.dotnet),
            "--pin", "0" * 64 if wrong_pin else pin, "--out", str(out)]
    if control:
        argv.append("--allow-control")
    if commands:
        batch = args.out / (label + ".jsonl")
        batch.write_text("".join(json.dumps(row) + "\n" for row in commands), encoding="utf-8")
        argv += ["--requests", str(batch)]
    process = subprocess.run(argv, cwd=args.out, capture_output=True, timeout=45)
    (args.out / (label + ".stderr")).write_bytes(process.stderr)
    summary = json.loads(process.stdout)
    check(process.returncode == expected, f"{label}: {summary!r}")
    check(summary == json.loads((out / "summary.json").read_bytes()), "CLI summary mismatch")
    check(summary["hit"] == summary["presented"] == "unknown", "unexpected hardware evidence")
    if expected == 2:
        check(summary["result"] == "failed" and summary["accepted"] == 0, f"bad rejection {label}")
        return summary, []
    check(summary["project"] == "Circuit" and summary["buildId"] == pin, "wrong project or build")
    check(summary["role"] == ("control" if control else "read"), "wrong grant")
    check(summary["accepted"] == len(commands), "missing or extra receipt")
    replies = [json.loads(row) for row in (out / "received.jsonl").read_bytes().splitlines()]
    requests = [json.loads(row) for row in (out / "sent.jsonl").read_bytes().splitlines()]
    check(len(replies) == len(requests) == len(commands) + 1, "missing or extra transaction")
    check(requests[0] == {"op": "hello", "protocol": 1}, "control before handshake")
    check(replies[0]["capabilities"] == summary["capabilities"], "capability mismatch")
    frame, generation, elapsed = 0, 1, 0
    for i, (command, sent, reply) in enumerate(zip(commands, requests[1:], replies[1:], strict=True), 1):
        check(sent == dict(command, generation=generation, session=summary["session"], buildId=pin, seq=i),
              f"bad wire command {i}")
        op = command["op"]
        if op == "step":
            frame += 1
            elapsed += command["elapsedNs"]
        elif op == "reset":
            frame, generation, elapsed = 0, generation + 1, 0
        check(reply["execution"] == ("read" if op == "query" else "applied") and reply["op"] == op
              and reply["generation"] == generation and reply["frame"] == frame and reply["timeNs"] == elapsed
              and reply["session"] == summary["session"] and reply["seq"] == i and reply["buildId"] == pin
              and reply["hit"] == reply["presented"] == "unknown", f"bad wire receipt {i}")
    return summary, replies[1:]


def integration(args):
    args.runs = args.runs.resolve(strict=True)
    args.out = args.out.resolve()
    args.dotnet = args.dotnet.resolve(strict=True)
    check(not args.out.is_relative_to(ROOT) and not args.out.is_relative_to(args.runs),
          "store independent results outside the workspace and build outputs")
    args.out.mkdir(parents=True, exist_ok=False)
    manifest = (args.runs / "report.json").read_bytes()
    build = json.loads(manifest)
    check(build["task"] == "RFOBS-01" and build["status"] == "passed", "need a completed producer run")
    fixtures = {}
    for name in ("circuit.json", "circuit-b.json"):
        path = FIXTURES / name
        data = path.read_bytes()
        check(hashlib.sha256(data).hexdigest() == build["inputs"][path.relative_to(ROOT).as_posix()],
              f"changed independent fixture: {name}")
        fixtures[name] = json.loads(data)
    for project in ("original", "moved", "missing", "observation"):
        app = args.runs / project / "app"
        artifact = build["projects"][project]
        files = {p.name: hashlib.sha256(p.read_bytes()).hexdigest() for p in app.iterdir() if p.is_file()}
        check(files == artifact["files"] and files["SessionGame.dll"] == artifact["assembly"],
              f"changed session deployment: {project}")
    report = {}
    discover, _ = invoke(args, "discovery", "original", [], 0)
    caps = discover["capabilities"]
    check(discover["result"] == "discovered" and caps["commands"] == ["query"]
          and set(caps["fields"]) == {"player", "level", "box", "socket", "steps", "matched", "won"}
          and caps["business"] and not caps["graphics"] and not caps["pointer"], "read-only discovery")
    query = dict(op="query")
    reset = dict(op="reset", start="level1")
    readonly, snapshot = invoke(args, "readonly", "original", [query], 0)
    check(readonly["session"] != discover["session"] and readonly["role"] == "read", "bad read session")
    check_state(snapshot[0]["state"], fixtures["circuit.json"], "initial")
    for label, commands, why in (("no-control", [reset], "control requires"),
                                 ("bad-pin", [query], "pin mismatch"),
                                 ("bad-start", [reset, dict(op="reset", start="missing")], "unknown start")):
        refused, _ = invoke(args, label, "original", commands, 2, control=label == "bad-start",
                            wrong_pin=label == "bad-pin")
        check(why in refused["reason"], f"{label}: wrong refusal")
    check(len((args.out / "bad-start/sent.jsonl").read_bytes().splitlines()) == 1,
          "partial batch mutated before preflight")
    for project, name in (("original", "circuit.json"), ("moved", "circuit-b.json"), ("missing", "circuit.json")):
        fixture = fixtures[name]
        steps = [dict(op="step", input=key, elapsedNs=16666667) for key in fixture["keyPairs"]]
        commands = [query, reset, *steps[:2], query, steps[2], query, reset, query]
        missing = project == "missing"
        summary, rows = invoke(args, project, project, commands, 3 if missing else 0, control=True)
        report[project] = summary
        check(summary["capabilities"]["business"] is (not missing), "wrong available evidence")
        if missing:
            check(summary["result"] == "incomplete" and summary["missingBusiness"] == list(range(1, len(rows) + 1))
                  and summary["missingReasons"] == {str(i): "unregistered" for i in range(1, len(rows) + 1)}
                  and all(row["business"] == "unknown" and row["state"] is None for row in rows),
                  "business inferred from an applied command")
            continue
        check(summary["result"] == "observed" and not summary["missingBusiness"]
              and all(r["business"] == "known" for r in rows), "missing observation")
        for i in (0, 1, 7, 8):
            check_state(rows[i]["state"], fixture, "initial")
        for i in (3, 4):
            check_state(rows[i]["state"], fixture, "afterSecondPress")
        for i in (5, 6):
            check_state(rows[i]["state"], fixture, "afterUndo")
        summary["afterSecondPress"] = rows[3]["state"]
    a, b = [report[key]["afterSecondPress"] for key in ("original", "moved")]
    check(a["box"] == b["box"] and a["won"] is False and b["won"] is True, "counterexample lost")
    # A failed observation is not a failed step. Query the exact same frame;
    # repeating the move would already have advanced the box to the next tile.
    fixture = fixtures["circuit.json"]
    first = dict(op="step", input=fixture["keyPairs"][0], elapsedNs=16666667)
    summary, rows = invoke(args, "observation", "observation", [reset, first, query], 3, control=True)
    report["observation"] = summary
    check(summary["result"] == "incomplete" and summary["missingBusiness"] == [2]
          and summary["missingReasons"] == {"2": "failed"}
          and summary["capabilities"]["business"] is True and rows[1]["execution"] == "applied"
          and rows[1]["business"] == "unknown" and rows[1]["state"] is None
          and rows[2]["business"] == "known" and rows[2]["frame"] == rows[1]["frame"] == 1,
          "missing evidence replayed the step or erased its receipt")
    check_state(rows[0]["state"], fixture, "initial")
    # Undoing the second Right returns precisely the board after the first.
    check_state(rows[2]["state"], fixture, "afterUndo")
    check(len({row["session"] for row in report.values()}) == 4, "reused session")
    evidence = dict(task="RFOBS-01-CLI", scope="managed-game-frame", argv=sys.orig_argv, python=sys.version,
                    producerRun=build["run"], producerSha256=hashlib.sha256(manifest).hexdigest(),
                    observerSha256=hashlib.sha256(OBSERVER.read_bytes()).hexdigest(),
                    verifierSha256=hashlib.sha256(Path(__file__).read_bytes()).hexdigest(), projects=report)
    (args.out / "results.json").write_text(json.dumps(evidence, indent=2) + "\n", encoding="utf-8")
    print(f"RFOBS-01 independent managed session checks passed: {args.out}")


if __name__ == "__main__":
    if "--runs" in sys.argv:
        parser = argparse.ArgumentParser(description=__doc__)
        parser.add_argument("--runs", type=Path, required=True)
        parser.add_argument("--out", type=Path, required=True)
        parser.add_argument("--dotnet", type=Path, required=True)
        integration(parser.parse_args())
    else:
        unittest.main()
