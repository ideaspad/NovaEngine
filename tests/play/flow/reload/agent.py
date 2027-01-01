"""PLTRACE-02 and PLRACE. Approve one source edit and one inverse on a disposable desktop installation."""
from __future__ import annotations

import argparse
from hashlib import sha256
import json
from pathlib import Path
import shutil
import subprocess
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
import edit_timing
from reload_case import (HERE, ROOT, HANGAR, PORT, VIEW, button, check_host, click, copy_app,
                         digest, hangar, inventory, read, require, save, scene, verify_window)


def address(game):
    number = "211" if game == "starfall" else "222"
    return dict(rootGuid=f"c{number}000000000001", placements=["18"], node="9", component="11",
                typeGuid=f"f{number}000000000001", stableId="1",
                field="speed" if game == "starfall" else "width")


def settings(game):
    return (HANGAR, 40, 80) if game == "starfall" else (PORT, 378, 420)


def binding(proposal, inventory_before, version, grant_pin):
    plan = proposal["plan"]
    expected = {k.removeprefix("project/"): pin for k, pin in inventory_before.items()
                if k.startswith("project/") and k.endswith(".json")}
    require(expected == {k: entry["sha256"] for k, entry in plan["readSet"]["files"].items()},
            "incomplete or unrelated read set")
    frame = plan["frame"]
    authority = plan["authority"]
    require(proposal["snapshot"] == plan["revision"] == frame["sourceRevision"] == version["version"]
            and frame["session"] == version["session"] and frame["contentRevision"] == version["content"]
            and all(frame[k] == v for k, v in version["selected"].items())
            and frame["runtime"] == version["value"], "wrong observation for the approval")
    require(authority["permissions"] == ["editSource"] and authority["actor"] == "qa-isolated-copy"
            and authority["grant"]["sha256"] == grant_pin and
            authority["observation"]["sha256"] == version["observation"], "wrong grant")


def review(game, report, raw, original, undo):
    """Only approve the independently specified placement, values and byte range."""
    plan = report["plan"]
    path, old, new = settings(game)
    name = path.removeprefix("project/")
    require(report["committed"] is False and plan["requireRecheck"] and plan["scope"] == "source"
            and plan["frame"]["hostBound"] and len(plan["frame"]["shared"]) == 1
            and plan["address"] == address(game), "unbound source or expanded scope")
    before, after = (new, old) if undo else (old, new)
    require((plan["before"]["effective"], plan["after"]["effective"]) == (before, after)
            and plan["after"]["overrideExists"] is (not undo or game == "starport"),
            "wrong value or inheritance")
    require(plan["target"]["file"] == name and plan["references"]["placement"] == 1
            and plan["target"]["placements"] == ["18"] and plan["dynamicUsers"] == "unknown"
            and plan["reload"] == dict(automatic=False, mode="explicit_reopen", progressLoss="unsaved_instance_state")
            and plan["readSet"]["files"][name]["sha256"] == sha256(raw).hexdigest(), "unsafe plan")
    patch = plan["change"]
    start, end = patch["start"], patch["end"]
    require(patch["file"] == name and 0 <= start <= end <= len(raw), patch)
    candidate = raw[:start] + patch["replacement"].encode() + raw[end:]
    require(plan["writeSet"] == {name: sha256(candidate).hexdigest()}, "write set mismatch")
    if undo:
        require(candidate == original, "inverse changed original bytes")
    else:
        expected = scene(original, game, new, first=game == "starfall")
        require(json.loads(candidate) == json.loads(expected), "unexpected edit outside placement 18")
        require((start == end) if game == "starfall" else (raw[start:end] == b"378" and
                patch["replacement"] == "420"), "unexpected replacement")
    return candidate


class CLI:
    def __init__(self, args):
        self.args = args
        self.preview = args.copy / "preview"
        self.project = self.preview / "project"
        self.logs = args.out / "commands"
        self.logs.mkdir()
        self.calls = [] if getattr(args, "timing", False) else None

    def call(self, label, action, request=None, *, source=None, grant=None, approve=None, error=None):
        folder = self.logs / label
        folder.mkdir()
        cmd = [sys.executable, "-I", "-B", "-S", "-X", "utf8", self.args.agent,
               "--install-pin", self.args.agent_pin, action, "--project", self.project]
        if request is not None:
            save(folder / "request.json", request)
            cmd += ["--request", folder / "request.json"]
        if action != "status":
            cmd += ["--manifest-pin", self.args.manifest_pin]
        for key, data in ((("capture" if action in ("discover", "select") else "observation"), source),
                          ("grant", grant)):
            if data:
                cmd += ["--" + key, data[0], "--" + key + "-pin", data[1]]
        if approve:
            cmd += ["--approve", approve]
        if self.calls is not None and action == "commit" and error is None:
            binding = dict(command=label, operation=approve)
            result = edit_timing.measure(self.calls, binding, subprocess.run, cmd,
                                         cwd=folder, capture_output=True, timeout=45)
        else:
            result = subprocess.run(cmd, cwd=folder, capture_output=True, timeout=45)
        save(folder / "args.json", dict(argv=list(map(str, cmd)), exit=result.returncode,
                                        stderr=result.stderr.decode("utf8", "replace")))
        (folder / "reply.json").write_bytes(result.stdout)
        response = json.loads(result.stdout)
        require(result.returncode == (2 if error else 0) and response["ok"] is (error is None)
                and (not error or response["error"]["code"] == error), (folder, str(response)[:600]))
        return response


def show(game, w, value):
    w.frame("opening")
    if game == "starfall":
        for i in range(5):
            frame = w.frame(f"advance-{i}", 100_000_000, sample=i == 4)
        hangar(frame, (40, 40, value), first=True)
        point = [320 + value // 2, 126]
    else:
        click(w.tap("switch", (270, 1530), sample=False)[1], "language")
        frame = w.frame("ready", sample=True)
        button(frame, True, value)
        point = [810, 1530]
    return frame, dict(viewport="main", frame=frame["number"], submission=frame["receipt"]["completion"],
                       point=point)


def previous_command(window, edge):
    """After remount, sequence 1 may name a different action or nothing at all."""
    previous, = [frame for frame in window.trace["frames"] if frame["name"] == "switch"]
    seq, origin = 1, previous["session"]
    current = window.query(seq)
    past = window.query(seq, session=origin)
    denied = window.supplement(seq, session=origin)
    return check_history(previous, edge, current, past, denied)


def check_history(previous, edge, current, past, denied):
    old, = previous["history"]
    seq, origin = old["seq"], previous["session"]
    require(seq == 1 and old["command"] == "language" and old["role"] == "read" and
            origin != edge["session"], "missing pre-edit language decision")
    require(past["ok"] and past["reply"] == old, "old decision changed on reload")
    require(denied["ok"] is False and denied["reason"] == "session_mismatch" and
            denied["reply"] is None, "stale capture was not refused")
    latest = current["reply"]
    require(current["ok"] and latest["session"] == edge["session"], "query in wrong session")
    if edge["history"]:
        require(edge["history"] == [latest] and latest["command"] == "flight" and latest["seq"] == seq,
                "new command confused with old language command")
    else:
        require(latest["result"] == "missing" and latest["state"] is None and
                latest["receipt"] is None, "empty session inherited a prior action")
    return dict(seq=seq, previous=origin, priorCommand=old["command"], current=edge["session"],
                currentCommand=latest["command"], staleCapture=denied["reason"])


def exercise(game, args, before):
    sys.path.insert(0, str(HERE.parent / "driver"))
    from window import Window

    cli = CLI(args)
    file, baseline, changed = settings(game)
    source = cli.preview / file
    # An explicit manual rearrangement prepares the input only. Both authorizations
    # are restricted to the same source object at the top of the resulting list.
    if game == "starfall":
        source.write_bytes(scene(source.read_bytes(), game, first=True))
    original = source.read_bytes()
    (args.out / "prepared.json").write_bytes(original)
    fixed = inventory(cli.preview)
    versions, approved = [], []
    undo, snapshot = None, None
    for stage, value in (("initial", baseline), ("edited", changed), ("restored", baseline)):
        def run(command, *a, suffix="", **kw):
            return cli.call(stage + "-" + command + suffix, command, *a, **kw)

        discovery = run("discover")
        require(discovery["buildId"] == args.manifest_pin and discovery["sourceRevision"]
                and discovery["permissions"]["writeSource"] is False
                and discovery["mode"] == "offline", "expected fresh, read-only discovery with USN")
        if snapshot:
            require(snapshot == discovery["sourceRevision"], "approval no longer describes current bytes")
        canvas, divisor = VIEW[game]
        path = args.out / stage
        with Window(cli.preview, path, canvas=canvas, divisor=divisor, discovery=discovery) as w:
            check_host(w.start, before)
            frame, selection = show(game, w, value)
            payload = dict(start=w.start, frames=[frame], queries=[])
            record = args.out / (stage + "-frame.json")
            stream = record, save(record, payload)
            selected = run("select", selection, source=stream)
            require(selected["status"] == "selected" and selected["hostBound"] and
                    selected["address"] == address(game) and selected["selected"]["runtime"] == value
                    and selected["permissions"]["writeSource"] is False and not selected["writesAuthorized"],
                    "wrong runtime source")
            observed = run("discover", source=stream, suffix="-live")["observation"]
            obs_file = args.copy / (stage + "-observation.json")
            obs = obs_file, save(obs_file, observed)
            versions.append(dict(stage=stage, version=discovery["sourceRevision"], content=discovery["contentRevision"],
                                 observation=obs[1], capture=stream[1], selected=selection, value=value,
                                 session=observed["session"], image=frame["screen"]))
            if stage == "restored":
                if game == "starport":
                    click(w.tap("undo-check", (1010, 1530))[1], None)
                continue
            req = (dict(undo, selection=selection) if undo else
                   dict(op="set", selection=selection, address=address(game), scope="source", value=changed,
                        expected=dict(effective=baseline, overrideExists=game == "starport")))
            raw = source.read_bytes()
            review_before = inventory(cli.preview)
            run("plan", req, source=obs, error="grant_required", suffix="-no-grant")
            grant_file = args.copy / (stage + "-grant.json")
            grant = grant_file, save(grant_file, dict(schema="nova.agent.grant.v1", actor="qa-isolated-copy",
                                project=str(cli.project), scope="source", address=address(game),
                                permissions=["editSource"], observationPin=obs[1]))
            proposal = run("plan", req, source=obs, grant=grant)
            binding(proposal, review_before, versions[-1], grant[1])
            candidate = review(game, proposal, raw, original, undo is not None)
            run("commit", req, source=obs, grant=grant, approve=approved[-1] if undo else "0" * 64,
                error="already_submitted" if undo else "approval_required", suffix="-wrong-approval")
            require(inventory(cli.preview) == review_before, "approval refusal wrote to the application")
            op = proposal["plan"]["digest"]
            committed = run("commit", req, source=obs, grant=grant, approve=op)
            require(committed["committed"] and committed["plan"]["digest"] == op and
                    source.read_bytes() == candidate, "unexpected write")
            state = run("status", dict(operation=op))["receipt"]
            snapshot = committed["snapshot"]
            require(state["state"] == "committed" and state["after"] == snapshot, "receipt mismatch")
            undo = committed["undo"]
            approved.append(op)
            run("plan", req, source=obs, grant=grant, error="stale", suffix="-expired")
            recorded = inventory(cli.preview)
            require({k: v for k, v in recorded.items() if not k.startswith(".nova-edit-")} ==
                    fixed | {file: sha256(candidate).hexdigest()}, "a different input changed")
            # An approved commit changes the source only. Verify the live game
            # still displays the original frame, then reload explicitly.
            current = w.frame("unchanged", sample=True)
            require(current["screen"] == frame["screen"] and current["sha256"] == frame["sha256"],
                    "commit forced a reload")
            refreshed = w.frame("reload", f5=True, sample=True)
            require(not refreshed.get("reloadError") and refreshed["session"] != current["session"] and
                    refreshed["contentRevision"] != current["contentRevision"], "F5 failed")
            target = changed if stage == "initial" else baseline
            if game == "starfall":
                for i in range(5):
                    refreshed = w.frame(f"after-{i}", 100_000_000, sample=i == 4)
                hangar(refreshed, (40, 40, target), first=True)
            else:
                button(refreshed, True, target)
                edge = w.tap("edge-check", (1010, 1530))[1]
                click(edge, "flight" if target == 420 else None)
                versions[-1]["history"] = previous_command(w, edge)
            versions[-1]["reloaded"] = refreshed["screen"]
            versions[-1]["reloadedContent"] = refreshed["contentRevision"]
    for k in ("content", "image"):
        require(versions[0][k] == versions[2][k] != versions[1][k], k)
    require(len({row["version"] for row in versions}) == len({row["session"] for row in versions}) == 3,
            "stale source or reused session")
    for a, b in zip(versions, versions[1:]):
        require(a["reloaded"] == b["image"] and a["reloadedContent"] == b["content"],
                "fresh open differs from same-process F5")
    require(source.read_bytes() == original and inventory(args.app) == before, "undo or original changed")
    if cli.calls is not None:
        save(args.out / edit_timing.FILE, cli.calls)
    return dict(game=game, operations=approved, versions=versions, manifestPin=args.manifest_pin,
                agentPin=args.agent_pin, restored=True, passed=True)


def run(args):
    require(args.agent.name == "nova_agent.py" and digest(args.agent.parent / "agent-sdk.json") == args.agent_pin,
            "unexpected installed Agent")
    require(args.manifest_pin == digest(args.app / "business/manifest.json"), "different installed A")
    require(not args.copy.exists() and not args.copy.is_relative_to(ROOT) and
            not args.out.is_relative_to(args.copy) and not args.copy.is_relative_to(args.out),
            "separate fresh external output and USN workspace required")
    app = args.copy / "preview"
    game, before = copy_app(args.app, app, args.out)
    result = exercise(game, args, before)
    # Preserve all input grants, observations and transaction receipts. Repeated
    # trials do not need to retain a redundant copy of the .NET framework.
    complete = inventory(args.copy)
    keep = args.out / "evidence"
    for relative, expected in complete.items():
        path = args.copy / relative
        require(path.resolve(strict=True).is_relative_to(args.copy) and digest(path) == expected, "changed file")
        if relative.startswith("preview/runtime/"):
            require(before[relative.removeprefix("preview/")] == expected, "changed runtime")
            path.unlink()
        else:
            dest = keep / relative
            dest.parent.mkdir(exist_ok=True, parents=True)
            shutil.copyfile(path, dest)
            require(digest(dest) == expected, "archive copy mismatch")
    result["artifacts"] = inventory(args.out)
    if edit_timing.FILE in result["artifacts"]:
        result["timing"] = edit_timing.summarize(args.out, result, agent=True)
    return save(args.out / "report.json", result)


def verify(out, expected):
    """Check a pinned record offline. Do not open the installed app or contact the Agent."""
    from run import revision

    files = inventory(out)
    require(files.pop("report.json") == expected, "unexpected report")
    report = read(out / "report.json")
    require(report["passed"] and report["restored"] and files == report["artifacts"], "archive differs")
    game = report["game"]
    path, base, changed = settings(game)
    inputs = read(out / "inputs.json")
    original = raw = (out / "prepared.json").read_bytes()
    require((out / "evidence/preview" / path).read_bytes() == original and
            report["manifestPin"] == inputs["business/manifest.json"], "wrong game or incomplete rollback")
    versions, ops = report["versions"], report["operations"]
    require(len(versions) == 3 and len(set(ops)) == len(ops) == 2, "incomplete edit and undo")
    for i, stage in enumerate(("initial", "edited", "restored")):
        def command(name):
            return read(out / "commands" / (stage + "-" + name) / "reply.json")

        v = versions[i]
        frame = read(out / (stage + "-frame.json"))["frames"][0]
        take = read(out / stage / "capture.json")
        verify_window(out / stage, take)
        check_host(take["start"], inputs)
        require(v["stage"] == stage and v["value"] == (changed if i == 1 else base)
                and v["capture"] == files[stage + "-frame.json"] and v["image"] == frame["screen"]
                and frame == take["frames"][frame["number"] - 1] and take["closed"] and take["returncode"] == 0
                and v["content"] == frame["contentRevision"] == revision(inputs, {path: raw})
                and v["session"] == frame["session"] and v["observation"] ==
                files[f"evidence/{stage}-observation.json"], "wrong frame or project version")
        if game == "starfall":
            hangar(frame, (40, 40, v["value"]), first=True)
        else:
            button(frame, True, v["value"])
        selected = command("select")
        require(selected["hostBound"] and not selected["writesAuthorized"] and
                selected["address"] == address(game) and selected["selected"]["runtime"] == v["value"],
                "selection mismatch")
        if i == 2:
            if game == "starport":
                click(take["frames"][-1], None)
            continue
        for name, code in (("plan-no-grant", "grant_required"), ("plan-expired", "stale"),
                           ("commit-wrong-approval", "already_submitted" if i else "approval_required")):
            negative = command(name)
            require(negative["ok"] is False and negative["error"]["code"] == code, name)
        proposal = command("plan")
        binding(proposal, inputs | {path: sha256(raw).hexdigest()}, v, files[f"evidence/{stage}-grant.json"])
        raw = review(game, proposal, raw, original, i == 1)
        receipt = command("status")["receipt"]
        committed = command("commit")
        by_name = {f["name"]: f for f in take["frames"]}
        updated = by_name["after-4" if game == "starfall" else "reload"]
        require(by_name["unchanged"]["screen"] == v["image"] and updated["screen"] == v["reloaded"]
                and updated["session"] != v["session"] and updated["contentRevision"] == v["reloadedContent"],
                "F5 frame mismatch")
        if game == "starport":
            edge = by_name["edge-check"]
            click(edge, "flight" if i == 0 else None)
            require(v["history"] == check_history(by_name["switch"], edge, *take["queries"]),
                    "cross-session result mismatch")
        require(committed["committed"] and committed["plan"] == proposal["plan"]
                and proposal["plan"]["digest"] == ops[i] and receipt["state"] == "committed"
                and committed["snapshot"] == receipt["after"] == versions[i + 1]["version"]
                and v["reloaded"] == versions[i + 1]["image"]
                and v["reloadedContent"] == versions[i + 1]["content"], "unconfirmed operation")
    require(raw == original, "inverse incomplete")
    if edit_timing.FILE in files or "timing" in report:
        require(edit_timing.FILE in files and "timing" in report, "incomplete timing evidence")
        edit_timing.equal(edit_timing.summarize(out, report, agent=True), report["timing"])
    return expected


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument("--out", type=lambda p: Path(p).resolve(), required=True)
    parser.add_argument("--verify", metavar="REPORT_SHA256")
    parser.add_argument("--timing", action="store_true", help="record or display commit-to-screen observations")
    for option in ("app", "copy", "agent"):
        parser.add_argument("--" + option, type=lambda p: Path(p).resolve())
    parser.add_argument("--agent-pin")
    parser.add_argument("--manifest-pin")
    args = parser.parse_args()
    setup = (args.app, args.copy, args.agent, args.agent_pin, args.manifest_pin)
    if args.verify is not None:
        if any(value is not None for value in setup):
            parser.error("verification accepts only --out, --verify and optional --timing")
        print(edit_timing.output(args.out, verify(args.out, args.verify), args.timing))
    elif not all(setup):
        parser.error("supply --app, --copy, --agent, --agent-pin and --manifest-pin")
    else:
        print(run(args))
