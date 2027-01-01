"""Replay the installed editor's own split, value change, undo and reorder on Starport."""
import argparse
from dataclasses import asdict
import json
from pathlib import Path
import shutil
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
from run import PYTHON, ROOT, _environment, digest, invoke, save
from cases import require, scenarios, verify
from operate import BUTTON, CHINESE_GROUND, INHERITED


def files(root):
    return {p.relative_to(root).as_posix(): digest(p) for p in root.rglob("*") if p.is_file()}


def replay(recording, editor, install_pin, dotnet, out):
    """Use a trusted local run.py recording. No project rebuild or editor imports in the child."""
    if any(out.is_relative_to(base) for base in (ROOT, editor.parent, recording, dotnet.parent)):
        raise ValueError("Use a new output outside the checkout, recording and installation")
    out.mkdir(parents=True)
    env = _environment(out, dotnet)
    reference = recording / "saved-snapshots"
    project = shutil.copytree(reference / "shared", out / "project")
    selection = dict(binding=asdict(BUTTON), state=CHINESE_GROUND)
    reports = {}

    def call(label, command, request, *options, status=0):
        # Approval binds the original request bytes. Preserve exactly those
        # bytes, including whitespace, for a repeatable audit of both calls.
        source = out / f"{label}-input.json"
        source.write_bytes(json.dumps(request, allow_nan=False).encode("utf-8"))
        return invoke(out, env, out / f"{label}.json", *PYTHON, editor, "--install-pin", install_pin,
                      command, "--project", project, "--request", source, *options, status=status)

    def edit(label, request):
        plan = call(label + "-plan", "plan", request)
        require(plan["ok"] and not plan["committed"], label + " preview failed")
        done = call(label + "-commit", "commit", request, "--approve", plan["plan"]["digest"],
                    "--if-snapshot", plan["snapshot"])
        require(done["ok"] and done["committed"] and done["plan"] == plan["plan"], label + " commit mismatch")
        return done

    def observe(name):
        inspection = call(name, "inspect", dict(op="inspect", **selection))
        original = json.loads((recording / f"{name}.json").read_bytes())
        require(inspection["ok"] and all(inspection[k] == original[k] for k in
                ("routes", "shared", "placement", "selector", "source")), name + " address changed")
        require(files(project) == files(reference / name), name + " source bytes differ")
        reports[name] = dict(inspection, width=inspection["source"]["runtime"])
        shutil.copytree(project, out / "snapshots" / name)
        return inspection

    before = observe("shared")
    target = dict(expected=INHERITED, **selection)
    change = dict(op="set", value=420, **target)
    denied = call("denied", "plan", change, status=2)
    require(denied["error"]["code"] == "shared_state", "shared-state guard")
    check = call("unchanged", "inspect", dict(op="inspect", **selection))
    require(check["snapshot"] == before["snapshot"], "rejected request changed source")
    edit("split", dict(op="split", **target))
    observe("split")
    widened = edit("widen", change)
    observe("widen")
    # Replay the CLI's inverse, independent of the reference run's restore-inheritance action.
    edit("undo", widened["undo"])
    routes = observe("restore")["routes"]
    edit("reorder", dict(op="reorder", scene=BUTTON.scene, order=[routes[k] for k in ("1", "2", "0")]))
    edit("resize", dict(op="set", value=400, **target))
    observe("moved")

    host = recording / "preview/bin/Release/net10.0/PortPlay.dll"
    sources = {name: dict(directory=str(out / "snapshots" / name)) for name in reports}
    events, checks = scenarios()
    frames = invoke(out, env, out / "preview.json", dotnet, host, data=dict(sources=sources, events=events))
    verify(frames, events, checks, reports)
    trace = digest(out / "preview.json")
    require(trace == digest(recording / "preview.json"), "installed editor changed rendered commands or interaction")
    result = dict(ok=True, editor=install_pin, snapshots={k: v["width"] for k, v in reports.items()},
                  undo=widened["undo"]["operation"], frames=len(frames), host=digest(host), trace=trace)
    save(out / "result.json", result)
    return result


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for key in ("recording", "editor", "dotnet", "out"):
        parser.add_argument("--" + key, type=lambda p: Path(p).resolve(), required=True)
    parser.add_argument("--install-pin", required=True)
    print(json.dumps(replay(**vars(parser.parse_args())), ensure_ascii=False))
