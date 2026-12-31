"""RFFLOW-01. Prepare a movable Windows game, capture, or independently replay.

The prepare command and the verify command do not open a device. Reserve the
Windows host and GPU before capture or all. Use a new external output each time.
"""
from __future__ import annotations

import argparse
from contextlib import contextmanager
from hashlib import file_digest, sha256
import importlib.util
import json
import os
from pathlib import Path
import platform
from queue import Empty, Queue
import shutil
import stat
import subprocess
import sys
from threading import Thread
from time import perf_counter_ns as now
import traceback

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
TASK = "RFFLOW-01"
POINT = (680, 258)
SCENE = "assets/scene.json"
ORDERS = ("normal", "reordered")
MODES = ("source", "pack")
TYPES = "78940a00adbb5d51a612ef85c7b8e723a7eb34e3a7e66eb3cdc6e0f830c77ab8"
BINDINGS = "6811948e3e7294e2634c0ac461cf9d78bf6b40cc3a375123f58bf7bb3a9bd45d"
PROJECT = {"types.json", "assets.ids.json", "nova.project.json", "art/blade.png", "art/blade.png.meta",
           *("assets/" + name + ".json" for name in ("card", "panel", "scene", "sword", "stars", "health"))}
MANAGED = {"Counter.dll", "Counter.deps.json", "Counter.runtimeconfig.json", "Game.Types.dll",
           *("Nova." + name + ".dll" for name in ("Language", "Scene", "SceneAssets", "Assets", "Ui",
                                                "Effects", "Composition"))}
NATIVE = {"NovaCounter.dll", "NovaGlyphs.dll", "NovaUiBinding.dll", "NovaEffects.dll"}
PREVIEW = "NovaDirectPreview.dll"
PACK = {"catalog.json", "startup.pack", "onDemand.pack"}
CONTENT = {"catalog.json", "startup.pack", "delivery.json"}
FIRST = ("initial", "frame")
STEPS = (FIRST, ("broken", "reload"), ("repaired", "reload"), ("stale", "reload"),
         ("restored", "reload"), ("occluded", "occlude"), ("clear", "frame"), ("applied", "reload"))


def require(ok, message):
    if not ok:
        raise ValueError(message)


def load(name):
    path = (HERE / (name + ".py")).resolve(strict=True)
    spec = importlib.util.spec_from_file_location("flow_" + path.stem, path)
    module = importlib.util.module_from_spec(spec)
    sys.modules[spec.name] = module
    spec.loader.exec_module(module)
    return module


def digest(path):
    with path.open("rb") as stream:
        return file_digest(stream, "sha256").hexdigest()


def inventory(root):
    require(root.is_dir() and root.resolve() == root, f"missing or indirect directory: {root}")
    result = {}
    for path in sorted(root.rglob("*")):
        meta = path.lstat()
        require(not path.is_symlink() and not getattr(meta, "st_file_attributes", 0) &
                stat.FILE_ATTRIBUTE_REPARSE_POINT, f"indirect path: {path}")
        if not path.is_dir():
            require(path.is_file() and meta.st_nlink == 1, f"expected regular file: {path}")
            result[path.relative_to(root).as_posix()] = digest(path)
    return result


def encode(value):
    return (json.dumps(value, ensure_ascii=False, sort_keys=True, allow_nan=False, separators=(",", ":"))
            + "\n").encode()


def write(path, value):
    raw = encode(value)
    with path.open("xb") as stream:
        stream.write(raw)
    return sha256(raw).hexdigest()


def decode(raw):
    def unique(pairs):
        result = {}
        for key, value in pairs:
            require(key not in result, f"duplicate field {key}")
            result[key] = value
        return result
    value = json.loads(raw.decode("utf-8"), object_pairs_hook=unique)
    require(type(value) is dict, "expected JSON object")
    encode(value)
    return value


def pinned(path, pin):
    raw = path.read_bytes()
    require(sha256(raw).hexdigest() == pin, f"wrong pin: {path}")
    return decode(raw)


def output(out, *protected):
    target = out.resolve()
    require(not os.path.lexists(out) and not target.exists()
            and not any(target.is_relative_to(p.resolve()) for p in (ROOT, *protected) if p),
            "use a new output outside the checkout and inputs")
    target.mkdir(parents=True)
    return target


def inputs():
    scripts = [HERE / name for name in ("run.py", "native.py", "sdk.py", "project.py")]
    files = scripts + [f for name in ("native", "game") for f in (HERE / name).iterdir() if f.is_file()]
    return {path.relative_to(ROOT).as_posix(): digest(path) for path in files}


def checks():
    files = [HERE / "edit.py", HERE / "run.py", HERE / "project.py",
             HERE.parent / "acceptance/source.py", HERE.parent / "acceptance/visual.py"]
    return {p.relative_to(ROOT).as_posix(): digest(p) for p in files}


def runtime(dotnet, root):
    # The playable copy only needs the host and Microsoft.NETCore.App, not the developer kit.
    for folder in ("host/fxr", "shared/Microsoft.NETCore.App"):
        shutil.copytree(dotnet.parent / folder, root / folder)
    for file in ("dotnet.exe", "LICENSE.txt", "ThirdPartyNotices.txt"):
        shutil.copyfile(dotnet.parent / file, root / file)
    files = inventory(root)
    require(all(files[name] == digest(dotnet.parent / name) for name in files), "runtime copy mismatch")
    require(any(name.endswith("/hostfxr.dll") for name in files) and
            any(name.endswith("/coreclr.dll") for name in files), "missing runtime")
    return files


LAUNCHER = ('@echo off\r\nsetlocal\r\ncd /d "%~dp0app" || exit /b 1\r\n'
            'set "DOTNET_ROOT=%~dp0runtime"\r\nset "DOTNET_MULTILEVEL_LOOKUP=0"\r\n'
            '"%~dp0runtime\\dotnet.exe" Counter.dll --play --input "%~dp0project"\r\n'
            'exit /b %ERRORLEVEL%\r\n').encode("ascii")


def check_manifest(doc):
    require(doc["task"] == TASK and doc["schema"] == 1 and set(doc["apps"]) == set(MODES),
            "wrong build type")
    for mode, files in doc["apps"].items():
        native = NATIVE | ({PREVIEW} if mode == "source" else set())
        require(set(files) == MANAGED | native, f"wrong {mode} runtime inventory")
    source, pack = doc["apps"]["source"], doc["apps"]["pack"]
    require(pack["Counter.dll"] == doc["buildId"] and {n for n in pack if source[n] != pack[n]}
            == {"Counter.dll", "NovaCounter.dll", "Nova.Assets.dll", "Nova.SceneAssets.dll"},
            "wrong source/pack profile")
    require(doc["dotnet"] == doc["runtime"]["dotnet.exe"], "different runtime")
    require(set(doc["variants"]) == {"normal", "reordered", "broken", "stale"}, "wrong fixture set")
    for variant in doc["variants"].values():
        require(set(variant) == PROJECT and variant["types.json"] == TYPES, "unexpected source inventory")
        require(all(variant[key] == doc["variants"]["normal"][key] for key in PROJECT - {SCENE}),
                "fixture variation outside Scene")
    require(len({v[SCENE] for v in doc["variants"].values()}) == 4, "missing fixture variant")


def build_check(root, pin):
    doc = pinned(root / "build.json", pin)
    check_manifest(doc)
    require(all(digest(root / path) == checksum for path, checksum in doc["reports"].items()),
            "changed builder receipt")
    for key, expected in (("play/app", doc["apps"]["source"]), ("pack/app", doc["apps"]["pack"]),
                          ("play/runtime", doc["runtime"]), ("play/project", doc["variants"]["normal"])):
        require(inventory(root / key) == expected, f"changed {key}")
    require((root / "play/Play.cmd").read_bytes() == LAUNCHER, "changed play launcher")
    require(inventory(root / "project") == doc["projects"], "changed fixture receipt or project")
    return doc


def prepare(out, dotnet, types, vs_root, dxc=None, ui_root=None):
    bindings = types.with_name("Nova.Types.g.cs")
    require(digest(types) == TYPES and digest(bindings) == BINDINGS, "unexpected type inputs")
    require(dotnet.name.lower() == "dotnet.exe", "use the .NET 10 SDK executable")
    started = now()
    sources = inputs()
    runtime_files = runtime(dotnet, out / "play/runtime")
    native = load("native").build(out / "native", vs_root, dxc, ui_root)
    native_done = now()
    sdk = load("sdk").build(out / "sdk", dotnet, types, ui_root)
    sdk_done = now()
    project = load("project").prepare(out / "project", types, sdk["buildId"])
    apps = {}
    for mode, root in (("source", out / "play"), ("pack", out / "pack")):
        installed = {}
        app = root / "app"
        app.mkdir(parents=True)
        for provider, expected in (("native", native[mode]["app"]), ("sdk", sdk["files"][mode])):
            origin = out / provider / mode / "app"
            require(inventory(origin) == expected and not installed.keys() & expected.keys(),
                    f"{mode}: changed or overlapping application files")
            for name in expected:
                shutil.copyfile(origin / name, app / name)
            installed.update(expected)
        require(inventory(app) == installed, f"{mode}: installation drift")
        apps[mode] = installed
    shutil.copytree(out / "project/normal/project", out / "play/project")
    (out / "play/Play.cmd").write_bytes(LAUNCHER)
    require(inputs() == sources and digest(types) == TYPES and digest(bindings) == BINDINGS,
            "changed build inputs")
    reports = {path: digest(out / path) for path in ("native/report.json", "sdk/summary.json",
                                                      "project/summary.json")}
    for item in (native, sdk, project):
        for key, value in item["inputs"].items():
            require(digest(ROOT / key) == value, f"changed installation input: {key}")
            sources[key] = value
    manifest = dict(schema=1, task=TASK, buildId=sdk["buildId"], apps=apps, reports=reports,
                    variants=project["variants"], projects=inventory(out / "project"),
                    dotnet=digest(dotnet), runtime=runtime_files, inputs=sources, argv=sys.orig_argv,
                    platform=platform.platform(), python=sys.version, types=TYPES, bindings=BINDINGS,
                    times=dict(startedNs=started, nativeNs=native_done, sdkNs=sdk_done, finishedNs=now()))
    check_manifest(manifest)
    pin = write(out / "build.json", manifest)
    build_check(out, pin)
    return pin


def matching(obj, **fields):
    return all(type(obj.get(k)) is type(v) and obj[k] == v for k, v in fields.items())


def receipt(row, mode, previous):
    item = row["receipt"]
    require(matching(item, presented=1, submitted=1, readback=1, status=0) and
            all(type(item[k]) is int and item[k] > 0 for k in
                ("device", "epoch", "completion", "frame", "records", "drawCalls", "vendor", "adapter")) and
            item["endQpc"] >= item["beginQpc"] > 0 and
            (item["mount"] == 0 if mode == "source" else item["mount"] > 0),
            f"{row['name']}: missing draw, readback or presentation")
    if previous:
        require(all(previous[k] == item[k] for k in ("device", "epoch", "vendor", "adapter", "mount"))
                and previous["completion"] < item["completion"] and previous["frame"] < item["frame"]
                and previous["endQpc"] <= item["beginQpc"], "receipt order or device changed")
    return item


def frame(evidence, reply, mode, index, pid, name, action):
    require(matching(reply, name=name, file=name + ".json"), "unexpected acknowledgement")
    row = pinned(evidence / reply["file"], reply["sha256"])
    require(matching(row, schema=1, mode=mode, sequence=index, pid=pid, name=name, action=action,
                     width=960, height=540, file=name + ".rgba"), f"{name}: frame identity mismatch")
    raw = (evidence / row["file"]).read_bytes()
    require(len(raw) == 960 * 540 * 4 and row["sha256"] == sha256(raw).hexdigest(), f"{name}: wrong image")
    require(bool(row["fault"]) == (name in ("broken", "stale")), f"{name}: unexpected reload result")
    return row, raw


def command(app, project, folder, bundle=None, play=False):
    args = [app / "runtime/dotnet.exe", "Counter.dll", "--play" if play else "--capture",
            "--input", project, "--out", folder / "evidence"]
    if bundle:
        args += ["--revision", bundle["contentRevision"], "--build-id", bundle["buildId"],
                 "--content", app / "content", "--compatibility", bundle["gpu"]["compatibility"],
                 "--delivery", bundle["gpu"]["delivery"]]
    return list(map(str, args))


def environment(app):
    return dict(os.environ, DOTNET_ROOT=str(app / "runtime"), DOTNET_MULTILEVEL_LOOKUP="0",
                DOTNET_CLI_TELEMETRY_OPTOUT="1", DOTNET_NOLOGO="1")


@contextmanager
def session(app, project, folder, bundle=None):
    """One process. A frame is usable only after its exact bytes and render receipt arrive."""
    evidence = folder / "evidence"
    folder.mkdir(exist_ok=True)
    argv = command(app, project, folder, bundle)
    cwd = app / "app"
    mode = "pack" if bundle else "source"
    replies = Queue()
    info = dict(argv=argv, cwd=str(cwd), startedNs=now(), session=None, frames=0)
    latest = None

    def read():
        for raw in process.stdout:
            stdout.write(raw)
            replies.put(raw)
        replies.put(None)

    def send(name, action):
        nonlocal latest
        request = dict(name=name, action=action)
        sent = now()
        if not bundle:
            process.stdin.write(encode(request))
            process.stdin.flush()
        try:
            raw = replies.get(timeout=60)
        except Empty:
            raise TimeoutError(f"no reply from {mode}/{name}") from None
        received = now()
        require(raw, f"{name}: unexpected end of process, see {folder / 'stderr.log'}")
        reply = decode(raw)
        commands.write(encode(dict(**request, sentNs=sent, receivedNs=received, reply=reply)))
        info["frames"] += 1
        row, rgba = frame(evidence, reply, mode, info["frames"], process.pid, name, action)
        latest = receipt(row, mode, latest)
        if not info["session"]:
            info["session"] = row["session"]
        require(info["session"] and info["session"] == row["session"], "session changed")
        return row, rgba

    with (folder / "stderr.log").open("xb") as stderr, (folder / "stdout.log").open("xb") as stdout, \
            (folder / "commands.jsonl").open("xb") as commands:
        process = subprocess.Popen(argv, env=environment(app), cwd=cwd, stdout=subprocess.PIPE,
                                   stdin=subprocess.DEVNULL if bundle else subprocess.PIPE, stderr=stderr)
        info["pid"] = process.pid
        thread = Thread(target=read, daemon=True)
        thread.start()
        try:
            yield send
        finally:
            if process.stdin:
                try:
                    process.stdin.close()
                except BrokenPipeError:
                    pass
            try:
                process.wait(timeout=15)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait()
            thread.join(timeout=5)
            process.stdout.close()
            info.update(exit=process.returncode, finishedNs=now())
            write(folder / "process.json", info)
        require(info["exit"] == 0 and not thread.is_alive() and replies.qsize() == 1 and
                replies.get_nowait() is None, f"unclean {mode} process, see {folder}")


def reject(action, expected):
    try:
        action()
    except ValueError as error:
        require(getattr(error, "code", None) == expected, f"expected {expected}, got {error}")
        return dict(code=error.code, detail=error.detail)
    raise ValueError("missed refusal: " + expected)


def swap(work, source, old, new):
    """Only the runner's new disposable copy is mutable. Verify both complete inventories."""
    require(inventory(work) == old and old.keys() == new.keys() == PROJECT and
            {name for name in old if old[name] != new[name]} == {SCENE}, "unexpected scene baseline or edit")
    scratch = work.parent / "scene.tmp"
    with scratch.open("xb") as temp:
        temp.write((source / SCENE).read_bytes())
    require(digest(scratch) == new[SCENE] and inventory(work) == old, "changed scene during staging")
    os.replace(scratch, work / SCENE)
    require(inventory(work) == new, "unexpected write set")


def authorize(first, preview, work, candidate, ticket, proposed, verified):
    """Project consent covers this fixture only. Neither editor report by itself grants a write."""
    before, after = inventory(work), inventory(candidate)
    require(first[0]["pid"] != preview[0]["pid"] and first[0]["session"] != preview[0]["session"],
            "candidate reused the working process")
    require(proposed == verified and verified["ticketId"] == ticket["ticketId"] and
            verified["writesAuthorized"] is False and verified["readSet"] == before == first[0]["hashes"] and
            preview[0]["hashes"] == after and verified["writeSet"] == {SCENE: after[SCENE]},
            "unexpected read or write set")
    expected = decode((work / SCENE).read_bytes())
    right, = [item for item in expected["children"] if item["localId"] == "17"]
    require(expected["guid"] == "c300000000000021" and "overrides" not in right, "invalid original placement")
    right["overrides"] = [dict(placements=["4"], node="9", component="11", field="opacity", value=.5)]
    require(encode(expected) == encode(decode((candidate / SCENE).read_bytes())), "unexpected candidate")
    for (row, _), value in ((first, 1), (preview, .5)):
        game = row["game"]
        require(game["left"]["opacity"] == 1 and game["right"]["opacity"] == value and
                matching(game, requests=0, grants=0, bursts=0), "wrong preview value or side effect")
    a, b = first[1], preview[1]
    target = 4 * (POINT[1] * 960 + POINT[0])
    require(a[target:target + 4] != b[target:target + 4], "selection has no visible change")
    for y in range(540):
        lo = y * 960 * 4
        hi = lo + 960 * 4
        start, end = (lo + 668 * 4, lo + 692 * 4) if 246 <= y < 270 else (hi, hi)
        require(a[lo:start] == b[lo:start] and a[end:hi] == b[end:hi], "pixel change outside selection")
    return dict(file=SCENE, before=before[SCENE], after=after[SCENE], approvedNs=now(),
                scope="disposable-test-copy", ticketId=ticket["ticketId"])


def trial(record, order, doc, edit):
    folder = record / order
    work, initial, candidate = (folder / name for name in ("work", "initial", "candidate"))
    app = record / "source"
    shutil.copytree(record / "project" / order / "project", initial)
    shutil.copytree(initial, work)
    before = doc["variants"][order]
    failures = {}
    with session(app, work, folder) as send:
        first = send(*FIRST)
        original = edit.locate(work, *first, point=POINT)
        for fault, restore in (("broken", "repaired"), ("stale", "restored")):
            bad = doc["variants"][fault]
            swap(work, record / "project" / fault / "project", before, bad)
            rejected = send(fault, "reload")
            failures[fault] = reject(lambda: edit.locate(work, *rejected, point=POINT), "faulted_frame")
            swap(work, initial, bad, before)
            repaired = send(restore, "reload")
            require(first[1] == rejected[1] == repaired[1], "failure or recovery changed the image")
        covered = send("occluded", "occlude")
        failures["occluded"] = reject(lambda: edit.locate(work, *covered, point=POINT), "occluded")
        clear = send("clear", "frame")
        require(clear[1] == first[1] != covered[1], "occlusion not removed")
        failures["old"] = reject(lambda: edit.propose(work, *clear, original, candidate), "stale_ticket")
        require(not candidate.exists(), "stale frame created a preview")
        ticket = edit.locate(work, *clear, point=POINT)
        proposal = edit.propose(work, *clear, ticket, candidate)
        with session(app, candidate, folder / "preview") as display:
            preview = display(*FIRST)
        verified = edit.verify(work, *clear, ticket, candidate)
        approved = authorize(clear, preview, work, candidate, ticket, proposal, verified)
        after = inventory(candidate)
        swap(work, candidate, before, after)
        approved["appliedNs"] = now()
        applied = send("applied", "reload")
        failures["duplicate"] = reject(lambda: edit.propose(work, *applied, ticket, folder / "duplicate"),
                                       "stale_ticket")
        require(not (folder / "duplicate").exists() and inventory(work) == after, "duplicate changed project")
    with session(app, work, folder / "restart") as restart:
        fresh = restart(*FIRST)
    require(inventory(work) == after and inventory(initial) == before and preview[1] == applied[1] == fresh[1],
            "preview, applied and reopened projects disagree")
    write(folder / "edit.json", dict(original=original, ticket=ticket, proposal=proposal, verified=verified,
                                     rejected=failures, write=approved))


PLAY_FRAMES = ("initial", "hover", "pressed", "cancelled", "disabled", "denied", "success",
               "expired", "reset", "reloaded")


def play_check(folder):
    evidence = folder / "evidence"
    doc = decode((evidence / "play.json").read_bytes())
    proc = decode((folder / "process.json").read_bytes())
    require(matching(doc, schema=1, width=960, height=540, pid=proc["pid"]) and doc["session"] and
            matching(proc, exit=0, session=doc["session"]), "wrong play session")
    require(set(inventory(evidence)) == {"play.json", *(n + ".rgba" for n in PLAY_FRAMES)},
            "incomplete play recording")
    expected = [(512, 704, 262), (513, 704, 262), (514, 420, 200)]
    for key in (49, 50, 51):
        expected.extend([(256, key, 0), (513, 704, 262), (514, 704, 262)])
    expected.extend([(256, 82, 0), (256, 116, 0)])
    for i, (item, (message, x, y)) in enumerate(zip(doc["inputs"], expected, strict=True), 1):
        details = dict(key=x) if message == 256 else dict(x=x, y=y)
        require(matching(item, serial=i, injected=1, message=message, **details), "wrong play input")
    previous = None
    for i, (row, name) in enumerate(zip(doc["frames"], PLAY_FRAMES, strict=True)):
        grant = int(name in ("success", "expired"))
        require(matching(row, name=name, file=name + ".rgba", mode={4: 1, 5: 2}.get(i, 3),
                         inputCount=(0, 1, 2, 3, 6, 9, 12, 12, 13, 14)[i], grants=grant, bursts=grant,
                         requests=grant + int(name == "denied"), live=12 if name == "success" else 0),
                f"unexpected play frame: {name}")
        previous = receipt(row, "source", previous)
        image = evidence / row["file"]
        require(image.stat().st_size == 960 * 540 * 4 and digest(image) == row["sha256"],
                f"play readback differs: {name}")
    return dict(session=doc["session"], inputs=len(expected), frames=len(PLAY_FRAMES))


def play(record, *, edited=False):
    app, folder = record / "source", record / ("play-b" if edited else "play")
    project = folder / "project"
    shutil.copytree(record / ("normal/work" if edited else "normal/initial"), project)
    argv = command(app, project, folder, play=True)
    cwd = app / "app"
    started = now()
    with (folder / "stderr.log").open("xb") as stderr, (folder / "stdout.log").open("xb") as stdout:
        with subprocess.Popen(argv, cwd=cwd, stdin=subprocess.DEVNULL, stdout=stdout, stderr=stderr,
                              env=environment(app)) as process:
            try:
                process.wait(timeout=90)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait()
                raise
    require(process.returncode == 0, f"play failed, see {folder / 'stderr.log'}")
    evidence = decode((folder / "evidence/play.json").read_bytes())
    write(folder / "process.json", dict(pid=process.pid, session=evidence["session"], argv=argv, cwd=str(cwd),
                                         startedNs=started, finishedNs=now(), exit=process.returncode))
    play_check(folder)


def region(image, x, y, w, h):
    return b"".join(image[4 * (960 * line + x):4 * (960 * line + x + w)] for line in range(y, y + h))


def play_pair(record):
    """The decorated game may change the right weapon and crystal, never the left card."""
    a, b = (record / name / "evidence" for name in ("play", "play-b"))
    first, second = (decode((path / "play.json").read_bytes()) for path in (a, b))
    require(first["inputs"] == second["inputs"], "play inputs drifted")
    changes = {}
    for src, dst in zip(first["frames"], second["frames"], strict=True):
        name = src["name"]
        for row, amount in ((src, 1), (dst, .5)):
            game = row["game"]
            require(game["left"]["opacity"] == 1 and game["right"]["opacity"] == amount and
                    all(row[k] == game[k] for k in ("requests", "grants", "bursts")),
                    "play snapshot disagrees with loaded game")
        require(src["revision"] != dst["revision"] and src["game"]["left"] == dst["game"]["left"]
                and all(src[k] == dst[k] for k in ("name", "mode", "hover", "pressed", "feedback")),
                "different play state")
        original, changed = (path.joinpath(name + ".rgba").read_bytes() for path in (a, b))
        require(region(original, 0, 0, 460, 540) == region(changed, 0, 0, 460, 540),
                "left play image changed")
        results = {}
        masked = bytearray(changed)
        for label, area in (("sword", (640, 138, 130, 92)), ("button", (660, 238, 80, 64))):
            left, right = region(original, *area), region(changed, *area)
            count = sum(left[i:i+4] != right[i:i+4] for i in range(0, len(left), 4))
            require(count > 0, f"no visible change: {name} {label}")
            results[label] = count
            x, y, w, h = area
            for line in range(y, y + h):
                offset = 4 * (line * 960 + x)
                masked[offset:offset + 4*w] = original[offset:offset + 4*w]
        require(masked == original, f"play pixels changed outside the two approved regions: {name}")
        changes[name] = results
    return changes


def package(out, build, doc):
    folder, app = out / "pack", out / "delivery"
    bundle = load("project").pack(folder, out / "normal/work", doc["buildId"])
    require(bundle["source"] == inventory(out / "normal/work") and bundle["buildId"] == doc["buildId"]
            and set(bundle["files"]) == PACK and set(bundle["textures"]) == CONTENT, "unexpected package")
    for source, name, frozen in ((build / "pack/app", "app", doc["apps"]["pack"]),
                                 (out / "source/runtime", "runtime", doc["runtime"]),
                                 (folder / "bundle/delivery", "data", bundle["files"]),
                                 (folder / "gpu", "content", bundle["textures"])):
        shutil.copytree(source, app / name)
        require(inventory(app / name) == frozen, f"wrong package deployment: {name}")
    with session(app, app / "data", folder, bundle) as display:
        display(*FIRST)


def audit_process(folder, mode, steps, sessions):
    info = decode((folder / "process.json").read_bytes())
    require(matching(info, exit=0, frames=len(steps)) and info["session"] not in sessions,
            f"unexpected process: {folder}")
    sessions.add(info["session"])
    evidence = folder / "evidence"
    files = {name + suffix for name, _ in steps for suffix in (".json", ".rgba")}
    require(set(inventory(evidence)) == files, "incorrect frame inventory")
    commands = (folder / "commands.jsonl").read_bytes().splitlines()
    lines = (folder / "stdout.log").read_bytes().splitlines()
    previous, tick = None, info["startedNs"]
    for index, ((name, action), request, line) in enumerate(zip(steps, commands, lines, strict=True), 1):
        command_row, reply = decode(request), decode(line)
        require(matching(command_row, name=name, action=action, reply=reply) and
                tick <= command_row["sentNs"] <= command_row["receivedNs"] <= info["finishedNs"],
                f"reordered or missing reply: {name}")
        tick = command_row["receivedNs"]
        row, _ = frame(evidence, reply, mode, index, info["pid"], name, action)
        require(row["session"] == info["session"], "foreign frame")
        previous = receipt(row, mode, previous)
    return info, tuple(map(decode, commands))


def audit(record, doc, *, paired=True):
    check_manifest(doc)
    require(inventory(record / "project") == doc["projects"], "changed test fixtures")
    apps = {"source": record / "source", "pack": record / "delivery"}
    for mode, root in apps.items():
        require(inventory(root / "app") == doc["apps"][mode] and inventory(root / "runtime") == doc["runtime"],
                f"changed {mode} binary")
        allowed = {"app", "runtime"} | ({"data", "content"} if mode == "pack" else set())
        require({p.name for p in root.iterdir()} == allowed, "unexpected deployed files")
    bundle = decode((record / "pack/summary.json").read_bytes())
    require(bundle["buildId"] == doc["buildId"] and bundle["source"] == inventory(record / "normal/work")
            and inventory(apps["pack"] / "data") == bundle["files"] and set(bundle["files"]) == PACK
            and inventory(apps["pack"] / "content") == bundle["textures"] and set(bundle["textures"]) == CONTENT,
            "invalid package closure")
    sessions = set()
    for order in ORDERS:
        folder = record / order
        main, rows = audit_process(folder, "source", STEPS, sessions)
        preview, _ = audit_process(folder / "preview", "source", (FIRST,), sessions)
        restart, _ = audit_process(folder / "restart", "source", (FIRST,), sessions)
        approval = decode((folder / "edit.json").read_bytes())["write"]
        require(rows[-2]["receivedNs"] <= preview["startedNs"] < preview["finishedNs"]
                <= approval["approvedNs"] <= approval["appliedNs"] <= rows[-1]["sentNs"]
                < main["finishedNs"] <= restart["startedNs"], "wrong preview or approval timing")
        before, after = inventory(folder / "initial"), inventory(folder / "work")
        require(before == doc["variants"][order] and after == inventory(folder / "candidate")
                and approval["before"] == before[SCENE] and approval["after"] == after[SCENE],
                "applied files differ from known versions")
    audit_process(record / "pack", "pack", (FIRST,), sessions)
    play_report = play_check(record / "play")
    require(play_report["session"] not in sessions and inventory(record / "play/project") == doc["variants"]["normal"],
            "invalid play project")
    facts = dict(processes=len(sessions), evidenceFrames=2 * (len(STEPS) + 2) + 1, play=play_report)
    if paired:
        second = play_check(record / "play-b")
        require(second["session"] not in sessions | {play_report["session"]} and
                inventory(record / "play-b/project") == bundle["source"], "wrong edited play instance")
        facts.update(playB=second, playChanges=play_pair(record))
    return facts


def capture(out, build, pin):
    require(os.name == "nt", "requires Windows")
    doc = build_check(build, pin)
    tools = checks()
    require(tools["tests/refactor/consumer/project.py"] == doc["inputs"]["tests/refactor/consumer/project.py"],
            "project generator changed")
    started = now()
    shutil.copyfile(build / "build.json", out / "build.json")
    for name in ("app", "runtime"):
        shutil.copytree(build / "play" / name, out / "source" / name)
    shutil.copytree(build / "project", out / "project")
    edit = load("edit")
    for order in ORDERS:
        trial(out, order, doc, edit)
    package(out, build, doc)
    play(out)
    play(out, edited=True)
    facts = audit(out, doc)
    require(doc == build_check(build, pin) and checks() == tools, "changed capture inputs")
    report = dict(schema=1, task=TASK, buildId=doc["buildId"], buildPin=pin, tools=tools, argv=sys.orig_argv,
                  platform=platform.platform(), python=sys.version, startedNs=started, finishedNs=now(),
                  files=inventory(out), **facts)
    return write(out / "summary.json", report)


def verify(out, record, pin):
    report = pinned(record / "summary.json", pin)
    require(matching(report, task=TASK, schema=1), "unexpected recording")
    expected = {**report["files"], "summary.json": pin}
    require(inventory(record) == expected, "recording differs from manifest")
    doc = pinned(record / "build.json", report["buildPin"])
    require(doc["buildId"] == report["buildId"], "wrong build")
    facts = audit(record, doc, paired="playB" in report)
    require(all(report[key] == value for key, value in facts.items()), "capture facts mismatch")
    tools = checks()
    results = {}
    for name in ("source", "visual"):
        module = load("../acceptance/" + name)
        result = module.verify(record, pin=pin) if name == "source" else module.verify(record)
        results[name] = write(out / (name + ".json"), result)
    require(inventory(record) == expected and checks() == tools, "changed verification input")
    return write(out / "results.json", dict(task=TASK, recordPin=pin, buildPin=report["buildPin"],
                                           tools=tools, reports=results, **facts))


def stage(name, operation, folder, *args):
    try:
        pin = operation(folder, *args)
    except Exception:
        write(folder / "failure.json", dict(task=TASK, stage=name, argv=sys.orig_argv,
                                           error=traceback.format_exc()))
        raise
    print(encode(dict(stage=name, out=str(folder), pin=pin)).decode().strip(), flush=True)
    return pin


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    stages = parser.add_subparsers(required=True, dest="stage")
    for name in ("prepare", "capture", "verify", "all"):
        sub = stages.add_parser(name)
        sub.add_argument("--out", required=True, type=Path)
        if name in ("prepare", "all"):
            for key in ("dotnet", "types", "vs-root", "dxc", "ui-root"):
                sub.add_argument("--" + key, type=Path, required=key not in ("dxc", "ui-root"))
        else:
            sub.add_argument("--pin", required=True)
            sub.add_argument("--build" if name == "capture" else "--record", type=Path, required=True)
    args = parser.parse_args(argv)
    for key, item in vars(args).items():
        if isinstance(item, Path) and key != "out":
            setattr(args, key, item.resolve(strict=True))
    full = args.stage == "all"
    if full or args.stage == "prepare":
        out = output(args.out, args.dotnet.parent, args.types.parent, args.vs_root, args.ui_root)
        build = output(out / "build") if full else out
        pin = stage("prepare", prepare, build, args.dotnet, args.types, args.vs_root, args.dxc, args.ui_root)
    if full or args.stage == "capture":
        if not full:
            build, pin = args.build, args.pin
        record = output(out / "record" if full else args.out, build)
        pin = stage("capture", capture, record, build, pin)
    if full or args.stage == "verify":
        if not full:
            record, pin = args.record, args.pin
        results = output(out / "results" if full else args.out, record)
        stage("verify", verify, results, record, pin)


if __name__ == "__main__":
    main()
