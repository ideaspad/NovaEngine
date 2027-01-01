"""Cold recovery and competing private processes for Starfall's prepared badge claims."""
import argparse
from concurrent.futures import ThreadPoolExecutor
from contextlib import ExitStack
from dataclasses import dataclass
import json
from pathlib import Path
import re
from runpy import run_path
import shutil
import subprocess

HERE = Path(__file__).resolve().parent
BASE = run_path(str(HERE.parent / "badge_latency/check.py"))
ROOT, SOURCE, SDK = BASE["ROOT"], BASE["SOURCE"], BASE["TARGET_SDK"]
require, sha, dump, encode = (BASE[k] for k in ("require", "sha", "dump", "encode"))
validate, snapshot, execute = (BASE[k] for k in ("validate", "snapshot", "execute"))
ORDER = BASE["ORDER"]
MIN = {"A": 6, "B": 8}
OPPOSITE = {"A": "B", "B": "A"}


@dataclass(frozen=True)
class Case:
    name: str
    version: str
    gems: int
    click: int
    kill: int = -1
    rival: str = ""
    damage: int = -1


def cases():
    for v in MIN:
        yield Case("no-click-" + v, v, 8, 0, 0)
        yield Case("discard-" + v, v, 8, 0)
        for gems in (6, 7, 8):
            yield Case(f"clean-{v}-{gems}", v, gems, gems)
            for step in range(1, 6):
                yield Case(f"cut-{v}-{gems}-{step}", v, gems, gems, step)
    for step in range(5):
        yield Case(f"damage-{step + 1}", "A", 8, 8, damage=step)
    yield Case("mismatch-reject", "B", 8, 6)
    yield Case("mismatch-credit", "B", 6, 8)
    yield Case("other-claimed", "A", 8, 8, rival="claimed")
    yield Case("other-rejected", "A", 8, 8, rival="rejected")
    yield Case("concurrent", "A", 8, 8, rival="race")


def sources():
    a = (ROOT / "games/Starfall" / SOURCE).read_bytes()
    b = (ROOT / "games/updates/Starfall/B" / SOURCE).read_bytes()
    marker = b"private const int Minimum = 6;"
    require(a.count(marker) == 1 and a.replace(marker, marker.replace(b"6", b"8")) == b,
            "expected only the A/B threshold to differ")
    return {"A": a, "B": b}


def build(out, net):
    (out / "global.json").write_bytes(dump(dict(sdk=dict(version=SDK, rollForward="disable"))))
    (out / "NuGet.Config").write_bytes(b"<configuration><packageSources><clear/></packageSources></configuration>")
    require(execute(out, "version", net, net, "--version") == SDK, "wrong SDK")
    # run_path loaded a private module. Reuse its unchanged project, compiler
    # options and source instrumentation, substituting only the probe entry.
    compile_probe = BASE["build"]
    namespace = compile_probe.__globals__
    prior = namespace["HERE"]
    try:
        namespace["HERE"] = HERE
        for version, raw in sources().items():
            original = out / (version + ".cs")
            original.write_bytes(raw)
            compile_probe(out, net, version, original)
    finally:
        namespace["HERE"] = prior


def build_info(out):
    result = {}
    for v, raw in sources().items():
        src = out / v
        patched = BASE["instrument"](raw, False)
        require((out / (v + ".cs")).read_bytes() == raw and
                (src / "BadgeAccount.cs").read_bytes() == patched and
                (src / "Probe.cs").read_bytes() == (HERE / "Probe.cs").read_bytes(),
                "changed product or probe")
        result[v] = dict(source=sha(raw), patched=sha(patched), program=sha((src / "bin/Latency.dll").read_bytes()))
    return result


class Child:
    def __init__(self, stack, pool, net, root, role, version, *args):
        out = root.parent
        self.prefix = root / role
        self.pool = pool
        self.lines = []
        command = [net, out / version / "bin/Latency.dll", root / "live", *args]
        self.proc = stack.enter_context(subprocess.Popen(
            list(map(str, command)), cwd=out, env=BASE["_environment"](out, net),
            stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE))
        stack.callback(self.close)

    def close(self):
        if self.proc.poll() is None:
            self.proc.kill()
            self.proc.wait(timeout=10)

    def line(self, phase):
        raw = self.pool.submit(self.proc.stdout.readline).result(timeout=30)
        self.lines.append(raw)
        self.prefix.with_suffix(".stdout").write_bytes(b"".join(self.lines))
        if not raw:
            self.finish()
            raise ValueError(f"lost child at {phase}")
        require(json.loads(raw)["phase"] == phase, f"wrong process checkpoint {phase}")

    def go(self):
        self.proc.stdin.write(b"go\n")
        self.proc.stdin.flush()

    def prepare(self):
        self.line("opened")
        self.go()
        self.line("prepared")

    def finish(self, kill=False):
        if kill:
            self.proc.kill()
        code = self.proc.wait(timeout=30)
        self.prefix.with_suffix(".stdout").write_bytes(b"".join(self.lines) + self.proc.stdout.read())
        self.prefix.with_suffix(".stderr").write_bytes(self.proc.stderr.read())
        self.prefix.with_suffix(".json").write_bytes(dump(dict(command=self.proc.args, code=code, killed=kill)))
        require((code != 0) == kill, f"unexpected process exit at {self.prefix}")


def copies(live, destination):
    shutil.copytree(live / "badge", destination / "badge")


def collect(root, net, case, pool):
    root.mkdir()
    live = root / "live"
    with ExitStack() as stack:
        def child(*args):
            return Child(stack, pool, net, root, *args)

        first = child("first", case.version, case.gems, case.click, case.kill)
        first.line("opened")
        copies(live, root / "initial")
        first.go()
        first.line("prepared")
        copies(live, root / "draft")
        if case.damage >= 0:
            _, paths = draft(root / "draft", case.version, case.gems)
            target = live / paths[case.damage]
            raw = bytearray(target.read_bytes())
            raw[-3] = ord("0") if raw[-3] != ord("0") else ord("1")
            target.write_bytes(raw)
            copies(live, root / "damaged")
        if case.rival:
            gems = 6 if case.rival == "rejected" else 8
            other = child("rival", "B", gems, gems, -1)
            other.prepare()
            copies(live, root / "both")
            other.go()
            if case.rival == "race":
                first.go()
            other.finish()
            if case.rival != "race":
                copies(live, root / "prior")

        if case.kill != 0 and case.rival != "race":
            first.go()
        if case.kill > 0:
            first.line("cut")
        first.finish(case.kill >= 0)
        copies(live, root / "stopped")
        child("restart", OPPOSITE[case.version], "recover").finish()


def ticket(request, version, gems):
    require(re.fullmatch("[0-9a-f]{32}", request), "missing request id")
    minimum = MIN[version]
    return dict(requestId=request, won=True, crystals=gems, minimum=minimum,
                state="claimed" if gems >= minimum else "rejected")


def temps(save):
    return {f.relative_to(save).as_posix(): f.read_bytes() for f in sorted(save.rglob("*.tmp"))}


def draft(save, version, gems, exclude=None):
    validate(save, MIN[version], gems, 0)
    files = temps(save)
    for key, raw in (exclude or {}).items():
        require(files.pop(key) == raw, "another process's private image changed")
    require(len(files) == 5, "expected five new temporary files")
    client = next(json.loads(b)["data"] for b in files.values() if json.loads(b)["kind"] == "credential")
    request = client["requestId"]
    answer = ticket(request, version, gems)
    pending = dict(answer, state="pending")
    payload = [pending, dict(balance=0, requests=[pending]),
               dict(balance=int(answer["state"] == "claimed"), requests=[answer]), answer, answer]
    paths = []
    for kind, value in zip(ORDER, payload, strict=True):
        parent = "ledger" if kind == "ledger" else "client"
        prefix = f"badge/{parent}/{kind}.json."
        path, = [p for p, data in files.items() if p.startswith(prefix) and
                 re.fullmatch(r"[0-9a-f]{32}\.tmp", p[len(prefix):]) and data == encode(kind, value)]
        paths.append(path)
    require(len(set(paths)) == 5, "duplicate prepared images")
    return request, paths


def capture(root, role, args, kill=False):
    record = json.loads((root / (role + ".json")).read_bytes())
    require(record["killed"] is kill and (record["code"] != 0) == kill
            and record["command"][3:] == list(map(str, args))
            and (root / (role + ".stderr")).read_bytes() == b"", f"wrong process outcome {role}")
    return [json.loads(line) for line in (root / (role + ".stdout")).read_bytes().splitlines()]


def actor(root, role, version, gems, click, kill):
    rows = capture(root, role, [gems, click, kill], kill >= 0)
    require(rows[:2] == [dict(phase="opened", started=0, flushed=0, moved=[]),
                         dict(phase="prepared", started=5, flushed=5, moved=[])],
            "premature publication or missing durable temporary image")
    require(len(rows) == (2 if kill == 0 else 3), "unexpected console record")
    cmd = json.loads((root / (role + ".json")).read_bytes())["command"]
    require(Path(cmd[1]).parent.parent.name == version and Path(cmd[2]).name == "live", "wrong process command")
    final = rows[-1]
    if kill > 0:
        require(final == dict(phase="cut", started=5, flushed=5, moved=ORDER[:kill]),
                "wrong move order or flushed the same draft twice")
    elif kill < 0:
        require(final["phase"] == "done" and final["started"] == final["flushed"] >= 5 and
                final["moved"] in ([], ORDER), "partial result")
    return final


def result(items, credit=False):
    item = items[-1] if items else BASE["EMPTY"]
    return dict(Status=item["state"], RequestId=item["requestId"], Balance=int(item["state"] == "claimed"),
                Requests=len(items), Credited=credit)


def verify_store(save, items):
    last = items[-1] if items else BASE["EMPTY"]
    ledger = dict(balance=int(last["state"] == "claimed"), requests=items)
    expected = {k: encode(k, v) for k, v in dict(credential=last, ledger=ledger, progress=last).items()}
    require(snapshot(save) == expected, f"unexpected ledger or client history {save}")


def check(root, c):
    require(not temps(root / "initial"), "leftover files before preparing")
    validate(root / "initial", MIN[c.version], c.gems, 0)
    request, files = draft(root / "draft", c.version, c.gems)
    first = actor(root, "first", c.version, c.gems, c.click, c.kill)
    stopped, live = root / "stopped", root / "live"
    remaining = temps(stopped)
    items = []
    if c.kill >= 0:
        recorded = validate(stopped, MIN[c.version], c.gems, c.kill)
        require(recorded == (request if c.kill else ""), "different request after kill")
        require(remaining == {f: (root / "draft" / f).read_bytes() for f in files[c.kill:]},
                "wrong private images after interrupted publication")
        if c.kill >= 2:
            items.append(ticket(request, c.version, c.gems))
    elif c.rival:
        gems = 6 if c.rival == "rejected" else 8
        peer_id, _ = draft(root / "both", "B", gems, temps(root / "draft"))
        require(peer_id != request, "same request used by both writers")
        peer = actor(root, "rival", "B", gems, gems, -1)
        other = ticket(peer_id, "B", gems)
        if c.rival == "race":
            winner, = [a for a in (first, peer) if a["answer"]["Credited"]]
            loser = peer if winner is first else first
            items = [other if winner is peer else ticket(request, "A", 8)]
            observed = loser["answer"]
            require(winner["moved"] == ORDER and winner["answer"] == result(items, True)
                    and loser["moved"] == [] and (observed == result(items) or
                    (observed["Status"] == "pending" and observed["Balance"] == observed["Requests"] == -1
                     and observed["Credited"] is False)), "wrong concurrent settlement")
        else:
            verify_store(root / "prior", [other])
            require(temps(root / "prior") == temps(root / "draft"), "rival modified an unrelated draft")
            require(peer["moved"] == ORDER and peer["answer"] == result([other], gems == 8),
                    "wrong prior answer")
            items = [other]
            if gems == 6:
                current = json.loads(snapshot(stopped)["credential"])["data"]["requestId"]
                require(current != peer_id and first["flushed"] > 5, "prior rejection overwritten")
                items.append(ticket(current, "A", 8))
            require(first["moved"] == (ORDER if gems == 6 else []) and first["answer"] == result(items, gems == 6),
                    "stale claim did not converge")
    elif c.click == 0:
        require(first["answer"] is None and first["moved"] == [], "unrequested credit")
    else:
        if c.damage >= 0:
            validate(root / "damaged", MIN[c.version], c.gems, 0)
            expected = temps(root / "draft")
            victim = files[c.damage]
            raw = bytearray(expected[victim])
            raw[-3] = ord("0") if raw[-3] != ord("0") else ord("1")
            expected[victim] = bytes(raw)
            require(temps(root / "damaged") == expected, "missing same-size mutation")
        answer = first["answer"]
        if c.damage >= 0 and answer["Status"] == "pending":
            require(first["moved"] == [] and not answer["Credited"] and answer["Balance"] == -1,
                    "tamper generated feedback")
        else:
            actual = validate(stopped, MIN[c.version], c.click, 5)
            if c.gems == c.click and c.damage < 0:
                require(actual == request and first["flushed"] == 5, "did not reuse exact draft")
            else:
                require(first["flushed"] > 5, "unexpected reuse of wrong draft")
            items = [ticket(actual, c.version, c.click)]
            require(first["moved"] == ORDER and answer == result(items, c.click >= MIN[c.version]),
                    "wrong result on click")

    if c.kill < 0:
        require(not remaining, "normal exit leaked temporary files")
        verify_store(stopped, items)
    verify_store(live, items)
    restart = capture(root, "restart", ["recover"])
    cmd = json.loads((root / "restart.json").read_bytes())["command"]
    require(Path(cmd[1]).parent.parent.name == OPPOSITE[c.version] and restart == [[result(items)] * 2],
            "cold lookup changed result or replayed feedback")
    return dict(name=c.name, version=c.version, reader=OPPOSITE[c.version],
                published=first["moved"], flushes=first["flushed"], final=result(items))


def report(out):
    rows = []
    for c in cases():
        try:
            rows.append(check(out / c.name, c))
        except Exception as exc:
            raise ValueError(f"{c.name}: {exc}") from exc
    pins = {}
    for root in [out / c.name for c in cases()]:
        for path in sorted(root.rglob("*")):
            if path.is_file():
                pins[path.relative_to(out).as_posix()] = sha(path.read_bytes())
    for path in [out / "global.json", out / "NuGet.Config", out / "commands.jsonl", *sorted(out.glob("*.log"))]:
        pins[path.name] = sha(path.read_bytes())
    return dict(cpuOnly=True, sdk=SDK, builds=build_info(out), probe=sha((HERE / "Probe.cs").read_bytes()),
                cases=rows, pins=pins)


def main():
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument("--out", type=Path, required=True)
    group = parser.add_mutually_exclusive_group(required=True)
    group.add_argument("--dotnet", type=Path)
    group.add_argument("--verify")
    args = parser.parse_args()
    out = args.out.resolve()
    path = out / "summary.json"
    if args.dotnet:
        net = args.dotnet.resolve(strict=True)
        require(not out.exists() and not any(out.is_relative_to(p) for p in (ROOT, net.parent)),
                "choose a fresh external output")
        out.mkdir(parents=True)
        build(out, net)
        with ThreadPoolExecutor(max_workers=1) as pool:
            for c in cases():
                root = out / c.name
                try:
                    collect(root, net, c, pool)
                    check(root, c)
                except Exception as exc:
                    raise ValueError(f"{c.name}: {exc}") from exc
        path.write_bytes(dump(report(out)))
    else:
        require(args.verify and sha(path.read_bytes()) == args.verify, "incorrect report pin")
    require(path.read_bytes() == dump(report(out)), "evidence does not match report")
    print(json.dumps(dict(cpuOnly=True, cases=len(list(cases())), kills=sum(c.kill >= 0 for c in cases()),
                          pin=sha(path.read_bytes()))))


if __name__ == "__main__":
    main()
