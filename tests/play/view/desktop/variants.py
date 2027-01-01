"""Export edited trial packs through the same installed SDK used for the live previews."""
from __future__ import annotations

import argparse
import json
from pathlib import Path
import shutil
import subprocess
import sys
from types import SimpleNamespace

sys.path.insert(0, str(Path(__file__).resolve().parent))
from build import CASES, ROOT, digest, inventory, require, save, session
from capture import Changes, disjoint
from flight_case import prepare
from ui_case import port_edits

PYTHON = (sys.executable, "-I", "-B", "-S", "-X", "utf8")
EXPECTED = {
    "Starfall": ("starfall:hangar", [("16", "Speed", 40, 20), ("17", "Speed", 40, 20),
                                    ("18", "Speed", 80, 40)]),
    "Starport": ("starport:port", [("16", "Width", 378, 0), ("16", "State", 0, 0),
                                   ("17", "Width", 378, 0), ("17", "State", 2, 0),
                                   ("18", "Width", 420, 0), ("18", "State", 1, 0)]),
}


def call(output, *cmd):
    result = subprocess.run([*PYTHON, *cmd], capture_output=True, cwd=output.parent, timeout=240)
    output.write_bytes(result.stdout)
    require(result.returncode == 0, (output, result.stdout[-1024:], result.stderr[-1024:]))
    data = json.loads(result.stdout)
    require(data["ok"], data)
    return data


def edit(game, dest, kit, kit_pin, source, work):
    context = SimpleNamespace(source=source, work=work, out=dest, kit=kit, kit_pin=kit_pin, profile="preview")
    if game == "Starfall":
        prepare(context)
    else:
        shutil.copytree(source, work)
        context.session = work
        change = Changes(context)
        split, update = port_edits()
        change.edit(update, reject="shared_state")
        change.edit(split)
        change.edit(update)
    before = inventory(source / "project")
    after = inventory(work / "project")
    diff = sorted(k for k in set(before) | set(after) if before.get(k) != after.get(k))
    expected = "hangar" if game == "Starfall" else "port"
    require(diff == ["Assets/" + expected + ".json", "assets.ids.json"], ("unexpected source changes", diff))
    save(dest / "changes.json", dict(before=before, after=after, changed=diff))
    return work / "project"


def export(args):
    disjoint(ROOT, args.out, args.matrix, args.build, args.work)
    require(not args.out.exists() and not args.work.exists(), "use new output and project folders")
    require(digest(args.build / "build.json") == args.build_pin, "wrong desktop build")
    build = json.loads((args.build / "build.json").read_bytes())
    pin, original = build["runtimePin"], inventory(args.matrix)
    require(original["RuntimeSDK/runtime-sdk.json"] == pin, "wrong runtime SDK")
    sdk, kit_pin = args.out / "RuntimeSDK", original["RuntimeSDK/Authoring/authoring.json"]
    shutil.copytree(args.matrix / "RuntimeSDK", sdk)
    kit = sdk / "Authoring"
    author = (kit / "nova.py", "--install-pin", kit_pin)
    runtime = (sdk / "runtime.py", "--runtime-pin", pin)
    doctor = call(args.out / "doctor.json", *runtime, "doctor")
    require(doctor["installPin"] == kit_pin, "wrong authoring SDK")
    results = {}
    for game, cases in CASES.items():
        label = "pack-" + game
        log = args.out / "receipts" / game
        log.mkdir(parents=True)
        source = args.matrix / ("preview-" + game)
        jobs = build["games"][game]["jobs"]
        base, libs = session(args.matrix, game, "pack", pin)
        require(jobs["pack/" + cases[0]]["sessionPin"] == base["pin"] and
                jobs["preview/" + cases[0]]["sessionPin"] == digest(source / "session.json"), "mismatched session")
        project = edit(game, log, kit, kit_pin, source, args.work / game)
        target = args.out / label
        data = call(args.out / (label + ".json"), *author, "export", "--project", project,
                    "--dotnet", args.dotnet, "--out", target)
        ref = ("--session", target, "--pin", data["pin"])
        key, expected = EXPECTED[game]
        read = call(log / "read.json", *author, "read", *ref, "--key", key, "--dotnet", args.dotnet)
        values = [("/".join(t["placement"]), t["member"], t["value"], t["dx"]) for t in read["items"]]
        require(sorted(values) == sorted(expected) and read["profile"] == "pack" and
                read["catalog"] == base["digest"], values)
        view = args.out / "presentation" / label
        view.parent.mkdir(exist_ok=True)
        shown = call(view.with_suffix(".json"), *runtime, "presentation", *ref,
                     "--dotnet", args.dotnet, "--out", view)
        verified = call(log / "check.json", *runtime, "check", *ref, "--libraries", view,
                        "--libraries-pin", shown["librariesPin"])
        tag, current = session(args.out, game, "pack", pin)
        require(verified == shown and current == libs and data == tag and
                tag["buildId"] == base["buildId"] and tag["contentRevision"] != base["contentRevision"],
                "expected only the content to change")
        results[game] = dict(original=base["pin"], edited=tag["pin"], content=tag["contentRevision"],
                             libraries=libs, values=values)
    require(original == inventory(args.matrix), "source matrix changed")
    save(args.out / "variants.json", dict(buildPin=args.build_pin, runtimePin=pin, games=results))
    return dict(ok=True, pin=digest(args.out / "variants.json"))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    for key in ("matrix", "build", "out", "work", "dotnet"):
        parser.add_argument("--" + key, type=lambda s: Path(s).resolve(), required=True)
    parser.add_argument("--build-pin", required=True)
    print(json.dumps(export(parser.parse_args())))
