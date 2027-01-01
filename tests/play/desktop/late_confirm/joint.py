"""Stop a test-only CPU frame pump at Starfall's actual badge commit boundaries."""
from __future__ import annotations

import argparse
from base64 import b64decode, b64encode
import json
import os
from pathlib import Path
import re
from runpy import run_path
import shutil
import struct
import subprocess
import threading
from time import perf_counter_ns


HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
FLOW = ROOT / "tests/play/flow"
UPDATE = run_path(str(FLOW / "driver/update.py"))
BADGE = run_path(str(FLOW / "badge/replay.py"))
require, encode, sha = BADGE["require"], BADGE["encode"], BADGE["sha"]
ROUTES = {8: "LRLRLRLR", 6: "LRLRLRRL"}
EMPTY = dict(requestId="", won=False, crystals=0, minimum=0, state="unclaimed")
CLAIM, CHECK, OWNED, DENIED = 0xffd16bff, 0xafdaffff, 0x83f7bbff, 0xff98abff
STEPS = ("hold", "offline", "recover", "repeat")
CUTS = ("before", "credential", "delivery", "received", "progress", "complete")
LEGACY, SERIAL, CURRENT = "nova.late-confirm.cpu.v1", "nova.late-confirm.cpu.v2", "nova.late-confirm.cpu.v3"
BLOCKED = ("credential", "delivery", "received", "progress")


def pins(folder):
    return {p.relative_to(folder).as_posix(): sha(p.read_bytes())
            for p in sorted(folder.rglob("*")) if p.is_file()}


def write(path, data):
    with path.open("xb") as stream:
        stream.write(json.dumps(data, sort_keys=True, indent=2, allow_nan=False).encode() + b"\n")


def environment(dotnet, out):
    env = {k: os.environ[k] for k in ("SystemRoot", "SystemDrive", "WINDIR", "ProgramFiles",
                                     "ProgramFiles(x86)", "ProgramData", "ComSpec") if k in os.environ}
    env.update(PATH="", DOTNET_ROOT=str(dotnet.parent), DOTNET_CLI_HOME=str(out), TEMP=str(out), TMP=str(out),
               LOCALAPPDATA=str(out / "local"), APPDATA=str(out / "roaming"), USERPROFILE=str(out),
               DOTNET_MULTILEVEL_LOOKUP="0", DOTNET_NOLOGO="1", DOTNET_CLI_TELEMETRY_OPTOUT="1",
               DOTNET_CLI_WORKLOAD_UPDATE_NOTIFY_DISABLE="true")
    return env


def build(live, out, env):
    cfg = out / "NuGet.Config"
    cfg.write_text("<configuration><packageSources><clear /></packageSources></configuration>", encoding="utf-8")
    src = out / "source"
    src.mkdir()
    for item in ("Joint.cs", "Joint.csproj", "joint.py", "test_joint.py"):
        shutil.copyfile(HERE / item, src / item)
    command = [live.dotnet, "build", src / "Joint.csproj", "-c", "Release",
               "-o", out / "bin", "--artifacts-path", out / "obj", "-p:HostBin=" + str(live.app),
               "--configfile", cfg, "--disable-build-servers", "-p:UseSharedCompilation=false",
               "-p:ImportDirectoryBuildProps=false", "-p:ImportDirectoryBuildTargets=false",
               "-p:ImportDirectoryPackagesProps=false"]
    with (out / "build.log").open("xb") as log:
        subprocess.run(command, check=True, env=env, cwd=out, stdout=log, stderr=subprocess.STDOUT, timeout=120)
    require(not any((out / "bin").glob("Nova*.dll")), "do not copy host assemblies")


def records(save, store, *, blocked=False):
    # Read the real user store without taking the application's writer lock.
    folder = save / "badge"
    files = {name: folder / rel for name, rel in BADGE["KINDS"].items()}
    drafts = list(folder.rglob("*.tmp"))
    require(not list((save / "business").glob("health-*.json")), "unexpected health receipt")
    files["selection"] = store / "selection.json"
    if blocked:
        return ({k: p.read_bytes() for k, p in files.items()},
                {p.relative_to(folder).as_posix(): p.read_bytes() for p in drafts})
    require(len(drafts) <= 1, "multiple uncommitted files")
    if drafts:
        files["draft"] = drafts[0]
    return ({k: p.read_bytes() for k, p in files.items() if p.exists()},
            drafts[0].relative_to(folder).as_posix() if drafts else None)


def ticket(identifier, gems, minimum):
    require(re.fullmatch("[0-9a-f]{32}", identifier) is not None, "invalid request")
    return dict(requestId=identifier, won=True, crystals=gems, minimum=minimum,
                state="claimed" if gems >= minimum else "rejected")


def documents(requests):
    last = requests[-1] if requests else EMPTY
    return dict(credential=encode("credential", last), progress=encode("progress", last),
                ledger=encode("ledger", dict(balance=int(last["state"] == "claimed"), requests=requests)))


def saved(folder, expected):
    for key, data in expected.items():
        path = folder / (key + ".json")
        require(not path.exists() if data is None else path.read_bytes() == data, "wrong saved " + key)


class Boundary:
    """Derive the exact expected bytes from the observed id, never write them into a game save."""
    def __init__(self, folder, gems, cut, parallel=False):
        self.parallel = parallel
        self.gems, self.mode = gems, cut or "hold"  # v1 recorded only the blocked progress replacement.
        cut = cut or "progress"
        require(cut in CUTS, "unexpected cut")
        self.blocked = cut not in ("before", "complete")
        self.files = documents([])
        self.draft = self.draft_kind = self.request = None
        self.history = []
        if cut == "before":
            return
        source = "draft" if cut == "credential" else "credential"
        identifier = UPDATE["_parse"]((folder / (source + ".json")).read_bytes())["data"]["requestId"]
        self.request = identifier
        outcome = ticket(identifier, gems, 8)
        pending = dict(outcome, state="pending")
        settled, received = documents([outcome]), documents([pending])
        if cut in ("received", "progress", "complete"):
            self.history = [outcome]
        if cut == "complete":
            self.files = settled
            return
        if cut != "credential":
            self.files["credential"] = received["credential"]
        if cut == "received":
            self.files["ledger"] = received["ledger"]
        if cut == "progress":
            self.files["ledger"] = settled["ledger"]
        self.draft_kind = "ledger" if cut in ("delivery", "received") else cut
        self.draft = (received if cut in ("credential", "delivery") else settled)[self.draft_kind]
        writes = [received["credential"], received["ledger"], settled["ledger"],
                  settled["progress"], settled["credential"]]
        self.unpublished = writes[BLOCKED.index(cut):]

    @property
    def granted(self):
        return bool(self.history and self.history[0]["state"] == "claimed")

    def validate_draft(self, name):
        if self.draft_kind is None:
            require(name is None, "unexpected draft")
        else:
            prefix = re.escape(BADGE["KINDS"][self.draft_kind])
            require(name and re.fullmatch(prefix + r"\.[0-9a-f]{32}\.tmp", name), "wrong draft path")

    def check_failure(self, folder, event, draft_name):
        snapshot = UPDATE["_parse"]((folder / "failure.json").read_bytes())
        require(snapshot["pid"] == event["pid"] and snapshot["error"] in ("80070020", "80070005")
                and event["beginNs"] < snapshot["atNs"] < event["observedNs"], "wrong replacement failure")
        require(snapshot["published"] == {name: sha((folder / (name + ".json")).read_bytes())
                                          for name in (*BADGE["KINDS"], "selection")},
                "publication changed during cleanup")
        drafts = {name: b64decode(data, validate=True) for name, data in snapshot["drafts"].items()}
        require(sorted(drafts.values()) == sorted(self.unpublished), "wrong unpublished bytes")
        for name, data in drafts.items():
            prefix = re.escape(BADGE["KINDS"][UPDATE["_parse"](data)["kind"]])
            require(re.fullmatch(prefix + r"\.[0-9a-f]{32}\.tmp", name), "wrong unpublished path")
        require(drafts.get(draft_name) == self.draft, "wrong blocked draft")


def pause(child, line, save, store, target, cut):
    """Copy the live, closed temporary files before the game's finally unwinds."""
    match = re.fullmatch(rb"REPLACE ([0-9]+) (80070020|80070005)\r?\n", line)
    require(match and int(match[1]) == child.pid, "no replacement failure")
    published, drafts = records(save, store, blocked=True)
    write(target / "failure.json", dict(pid=child.pid, atNs=perf_counter_ns(), error=match[2].decode(),
                                        published={name: sha(raw) for name, raw in published.items()},
                                        drafts={name: b64encode(raw).decode() for name, raw in drafts.items()}))
    kind = "ledger" if cut in ("delivery", "received") else cut
    candidates = []
    for name, raw in drafts.items():
        doc = UPDATE["_parse"](raw)
        if doc["kind"] != kind:
            continue
        item = doc["data"]["requests"][0] if kind == "ledger" else doc["data"]
        if (item["state"] == "pending") == (cut in ("credential", "delivery")):
            candidates.append(name)
    require(len(candidates) == 1, "missing or ambiguous blocked draft")
    name = candidates[0]
    (target / "draft.json").write_bytes(drafts[name])
    child.stdin.write(b"\n")
    child.stdin.flush()
    return name


def check_draws(encoded, count, face, stars):
    raw = b64decode(encoded, validate=True)
    protocol, _, size = struct.unpack_from("<3I", raw)
    require(protocol == 0x4e470002 and len(raw) == 12 + size * 40, "invalid draw list")
    draws = [row[6:9] for row in struct.iter_unpack("<10I", raw[12:])]
    require([texture for _, tag, texture in draws if tag == 3001] == [9], "missing victory panel")
    gems = [(color, tag, texture) for color, tag, texture in draws if 3010 <= tag < 3018]
    require(gems == [(0xffffffff, i, 2) for i in range(3010, 3016)] +
            [(0xffd16bff, i, 5) for i in range(3016, 3010 + count)], "wrong crystal count")
    require([color for color, tag, _ in draws if 3406 <= tag < 3412] == [face] * 6,
            "wrong entitlement button")
    require([(tag, texture) for _, tag, texture in draws if 3500 <= tag < 3512]
            == [(i, 5) for i in range(3500, 3500 + stars)], "unexpected reward sparks")


def inspect_step(folder, inputs, step, boundary, history, attempt, previous, draft_name):
    frame = UPDATE["_parse"]((folder / "frame.json").read_bytes())
    event = UPDATE["_parse"]((folder / "process.json").read_bytes())
    hold, offline = step == "hold", step == "offline"
    version = "B" if hold else "A"
    burst = not boundary.granted and step == "recover"
    before = CLAIM if hold or burst else CHECK if offline else OWNED
    mode = boundary.mode if hold else "offline" if offline else "play"
    require(frame["pid"] == event["pid"] and frame["cpuOnly"] is True and frame["confirmed"] is False
            and frame["mode"] == mode
            and frame["entry"] == "Project.Game" and frame["version"] == version
            and frame["manifest"] == inputs[version]["manifestPin"] and frame["module"] == inputs[version]["modulePin"]
            and frame["recovery"] == ("unconfirmed" if offline else None), "wrong game entry or recovery")
    require(all(type(event[k]) is int for k in ("pid", "beginNs", "observedNs", "endNs", "exit"))
            and event["pid"] > 0 and previous < event["beginNs"] < event["observedNs"] < event["endNs"]
            and event["terminated"] is hold and event["exit"] == int(hold), "wrong process boundary")
    if boundary.mode != "hold":
        require(frame["blocked"] is (hold and boundary.blocked), "wrong read barrier")
        expected_name = draft_name if hold or not boundary.parallel else None
        require(event["draftFile"] == expected_name, "draft replaced during restart")
    count = boundary.gems if hold else 6
    require(frame["route"] == ROUTES[count] and frame["Gems"] == count
            and frame["Frames"] == (2503 if mode == "before" else 2505 if hold else 2507),
            "wrong flight or gesture count")
    check_draws(frame["before"], count, before, 0)
    if mode == "before":
        require(frame["after"] is None, "unexpected claim")
    elif mode == "complete":
        check_draws(frame["after"], count, OWNED if boundary.granted else DENIED, 12 if boundary.granted else 0)
    else:
        check_draws(frame["after"], count, CHECK if hold or offline else OWNED, 12 if burst else 0)
    if hold:
        require(frame["duplicate"] is None, "expected termination before further input")
    else:
        check_draws(frame["duplicate"], count, CHECK if offline else OWNED, 12 if burst else 0)

    disconnected = dict(boundary.files, ledger=None)
    start = {"hold": documents([]), "offline": disconnected,
             "recover": documents(boundary.history), "repeat": documents(history)}[step]
    require(frame["start"] == {k: sha(v) if v is not None else None for k, v in start.items()},
            "startup did not reconcile the original request")
    final = boundary.files if hold else disconnected if offline else documents(history)
    saved(folder, dict(final, draft=boundary.draft if hold or not boundary.parallel else None))
    if boundary.parallel:
        require(event["remaining"] == [], "unpublished files survived cleanup")
        if hold and boundary.blocked:
            boundary.check_failure(folder, event, draft_name)
        else:
            require(not (folder / "failure.json").exists(), "unexpected replacement failure")
    selection = UPDATE["_parse"]((folder / "selection.json").read_bytes())
    quarantine = dict(Generation=3, Current=None, Previous=None, Ready=None, Attempt=None,
                      Quarantined=[inputs["B"]["manifestPin"]])
    require(selection == (attempt if hold else quarantine), "unexpected quarantine or confirmation")
    return event["endNs"]


def examine(folder, inputs, gems, cut=None, parallel=False):
    ready = UPDATE["publish"](inputs, None, folder)
    pending = UPDATE["snapshot"](inputs, None, folder, "before")
    require(pending["generation"] == 2 and pending["journal"]["Ready"] == ready["journal"]["Ready"],
            "candidate was not attempted exactly once")
    boundary = Boundary(folder / "hold", gems, cut, parallel)
    draft_name = None
    if cut is not None:
        draft_name = UPDATE["_parse"]((folder / "hold/process.json").read_bytes())["draftFile"]
        boundary.validate_draft(draft_name)
    history = boundary.history.copy()
    second = None
    if not boundary.granted:
        entries = UPDATE["_parse"]((folder / "recover/ledger.json").read_bytes())["data"]["requests"]
        require(len(entries) == len(history) + 1, "expected a single new A grant")
        second = ticket(entries[-1]["requestId"], 6, 6)
        require(boundary.request != second["requestId"], "reused a declined request")
        history.append(second)
    previous = ready["endNs"]
    for step in STEPS:
        previous = inspect_step(folder / step, inputs, step, boundary, history, pending["journal"], previous, draft_name)
    result = dict(result=boundary.history[0]["state"] if boundary.history else "unclaimed",
                  request=boundary.request, balance=1, newRequestAfterRecovery=second["requestId"] if second else None)
    if cut is not None:
        book = UPDATE["_parse"](boundary.files["ledger"])["data"]
        result.update(atStop=book["requests"][0]["state"] if book["requests"] else "unclaimed",
                      balanceAtStop=book["balance"], balanceAfterLookup=int(boundary.granted))
    return result


def launch(live, out, env, save, folder, step, gems, cut, parallel):
    hold = step == "hold"
    mode = cut if hold else "offline" if step == "offline" else "play"
    version = "B" if hold else "A"
    target = folder / step
    target.mkdir()
    cmd = [live.dotnet, out / "bin/Joint.dll", live.app, save, ROUTES[gems if hold else 6],
           mode, live.inputs[version]["manifestPin"]]
    observe = parallel and hold and cut in BLOCKED
    if observe:
        cmd.append("observe")
    store = save / "business" / live.inputs["baselinePin"]
    begin = perf_counter_ns()
    with (target / "error.log").open("xb") as log, subprocess.Popen(
            cmd, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=log, cwd=out, env=env) as child:
        guard = threading.Timer(60, child.kill)
        guard.start()
        try:
            line = child.stdout.readline()
            if observe:
                blocked_name = pause(child, line, save, store, target, cut)
                line = child.stdout.readline()
            (target / "frame.json").write_bytes(line)
            require(line and json.loads(line)["pid"] == child.pid, f"no child receipt, see {log.name}")
            if not hold:
                require(child.wait(timeout=10) == 0, f"bad recovery, see {log.name}")
            state, draft = records(save, store)
            if parallel:
                require(draft is None, "unpublished files survived cleanup")
            draft_name = blocked_name if observe else draft
            for name, raw in state.items():
                (target / (name + ".json")).write_bytes(raw)
            if hold:
                observed = UPDATE["snapshot"](live.inputs, save, folder, "before", live)
                boundary = Boundary(target, gems, cut, parallel)
                require(observed["generation"] == 2, "not at the attempted generation")
                boundary.validate_draft(draft_name)
                saved(target, dict(boundary.files, draft=boundary.draft))
            stamp = perf_counter_ns()
            event = dict(pid=child.pid, terminated=hold, draftFile=draft_name, beginNs=begin, observedNs=stamp)
            if parallel:
                event["remaining"] = [] if draft is None else [draft]
            if observe:
                boundary.check_failure(target, event, draft_name)
            if hold:
                require(child.poll() is None, "child did not survive to fault boundary")
                child.kill()
                require(child.wait(timeout=10) == 1 and records(save, store) == (state, draft), "unexpected termination")
            write(target / "process.json", dict(event, exit=child.returncode, endNs=perf_counter_ns()))
        finally:
            guard.cancel()
            if child.poll() is None:
                child.kill()
                child.wait(timeout=10)


def exercise(live, out, env, cut, gems, parallel):
    folder = out / "trace" / cut / str(gems)
    save = out / "storage" / cut / str(gems) / "Nova/starfall" / live.inputs["profile"]
    save.mkdir(parents=True)
    UPDATE["publish"](live.inputs, save, folder, live)
    launch(live, out, env, save, folder, "hold", gems, cut, parallel)
    local = save / "badge/ledger/ledger.json"
    away = save.parent / "disconnected.json"
    local.rename(away)
    try:
        launch(live, out, env, save, folder, "offline", gems, cut, parallel)
    finally:
        require(not local.exists(), "missing ledger was recreated")
        away.rename(local)
    for step in ("recover", "repeat"):
        launch(live, out, env, save, folder, step, gems, cut, parallel)
    result = examine(folder, live.inputs, gems, cut, parallel)
    live.check()
    return result


def capture(live, out, parallel):
    require(os.name == "nt" and not out.exists() and not any(out.is_relative_to(p)
            for p in [ROOT, live.app, live.candidate, live.dotnet.parent, live.issuer.parent,
                      Path(os.environ["LOCALAPPDATA"]).resolve()]),
            "use an empty external destination on Windows")
    out.mkdir(parents=True)
    env = environment(live.dotnet, out)
    build(live, out, env)
    cases = {cut: {str(n): exercise(live, out, env, cut, n, parallel) for n in ROUTES} for cut in CUTS}
    report = dict(schema=CURRENT if parallel else SERIAL, inputs=live.inputs, cases=cases,
                  evidence=pins(out / "trace"), source=pins(out / "source"), binaries=pins(out / "bin"))
    write(out / "report.json", report)
    return sha((out / "report.json").read_bytes())


def replay(out, pin):
    raw = (out / "report.json").read_bytes()
    require(sha(raw) == pin, "wrong report digest")
    report = UPDATE["_parse"](raw)
    inputs = report["inputs"]
    UPDATE["verify_inputs"](inputs)
    require(report["schema"] in (LEGACY, SERIAL, CURRENT) and inputs["application"] == "starfall"
            and report["source"] == pins(out / "source") and report["binaries"] == pins(out / "bin")
            and report["evidence"] == pins(out / "trace"), "changed test inputs or results")
    if report["schema"] == LEGACY:
        expected = {str(n): examine(out / "trace" / str(n), inputs, n) for n in ROUTES}
    else:
        expected = {cut: {str(n): examine(out / "trace" / cut / str(n), inputs, n, cut, report["schema"] == CURRENT)
                          for n in ROUTES} for cut in CUTS}
    require(report["cases"] == expected, "wrong result")
    return report["cases"]


def main():
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--verify", help="original SHA-256 of report.json")
    parser.add_argument("--serial", action="store_true", help="capture older B with one persistent draft (v2)")
    for key in ("app", "candidate", "dotnet", "issuer", "trust", "sdk-pin", "a-pin", "b-pin"):
        parser.add_argument("--" + key)
    args = parser.parse_args()
    out = args.out.resolve()
    rest = [value for key, value in vars(args).items() if key not in ("verify", "out", "serial")]
    if args.verify is not None:
        require(not args.serial and not any(x is not None for x in rest), "do not mix verification and live arguments")
        pin = args.verify
    else:
        require(all(rest), "supply the app, B, SDK, issuer, trust, dotnet and original manifest digests")
        live = UPDATE["Live"](args.app, args.candidate, args.dotnet, args.issuer, args.trust, args.sdk_pin)
        require(live.inputs["application"] == "starfall" and live.inputs["A"]["manifestPin"] == args.a_pin
                and live.inputs["B"]["manifestPin"] == args.b_pin, "wrong input")
        pin = capture(live, out, not args.serial)
    print(json.dumps(dict(ok=True, cpuOnly=True, pin=pin, cases=replay(out, pin))))


if __name__ == "__main__":
    main()
