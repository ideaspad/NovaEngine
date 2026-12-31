"""RFLOAD-03: compare two standalone builds over identical fixed input and clocks.

Reserve Windows-CoreCLR, Windows-D3D12, device:gpu-10de-24c9 and device:gpu-01.
The package deployment starts after removing both project trees. Nothing is sent
to the window by this script. The application owns the fixed replay sequence.
"""
import argparse
from hashlib import sha256
import importlib.util
import json
import os
from pathlib import Path
import shutil
import sys
from tempfile import TemporaryDirectory
from threading import Timer
import uuid

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
spec = importlib.util.spec_from_file_location("preview_driver", HERE.parent / "windows/drive.py")
preview = importlib.util.module_from_spec(spec)
spec.loader.exec_module(preview)
digest, inventory, require, f = preview.digest, preview.inventory, preview.require, preview.fixture

MODES = ("package", "source")
STAGES = ("A", "missing", "mixed", "corrupt", "incompatible", "B", "A")
FAULTS = {"missing": "missing_pack", "mixed": "pack_binding", "corrupt": "pack_block_digest",
          "incompatible": "incompatible_catalog"}
FILES = {"catalog.json", "startup.pack", "onDemand.pack"}
FRAMES = 13 * len(STAGES)
PROGRAMS = ("tests/refactor/load/windows/drive.py", "tests/refactor/load/run.py",
            "tests/refactor/data/card_fixture.py", "tools/asset_baker/nova_baker/ref_delivery.py")


def write(path, value):
    with path.open("xb") as stream:
        stream.write((json.dumps(value, ensure_ascii=False, indent=2, allow_nan=False) + "\n").encode())
    return digest(path)


def check_build(build, pin):
    raw = (build / "report.json").read_bytes()
    require(sha256(raw).hexdigest() == pin, "unexpected build report")
    report = json.loads(raw)
    require(report["task"] == "RFLOAD-03-BUILD" and report["entry"] == "NovaFixture.exe" and
            report["types"] == f.TYPES_SHA256, "wrong target or declaration catalog")
    for mode in MODES:
        files = inventory(build / mode)
        entries = {name for name in files if not name.startswith("dotnet/")}
        require(report["files"][mode] == files and
                entries == {"NovaFixture.exe", "Game.dll", "Game.runtimeconfig.json", "Game.deps.json"},
                f"changed {mode} application")
    require(report["files"]["source"]["Game.dll"] != report["files"]["package"]["Game.dll"],
            "expected two distinct managed consumers")
    return report


def project(root, types, version):
    original_scene = preview.project_a(root, types)
    if version == "B":
        scene = json.loads(original_scene)
        scene["children"].reverse()
        path = root / f.SCENE_PATH
        path.write_bytes((json.dumps(scene, ensure_ascii=False, indent=2) + "\n").encode())
        for name, old, new in ((f.UI_PATH, b'"width": 80', b'"width": 120'),
                               (f.FX_PATH, b'"count": 12', b'"count": 8'),
                               (f.SWORD_PATH, b'"fields": {}', b'"fields": {"opacity": 0.75}')):
            path = root / name
            path.write_bytes(preview.edit(path.read_bytes(), old, new))
    return {name: (root / name).read_bytes() for name in inventory(root)}


def restore(root, inputs):
    for version, files in inputs.items():
        for relative, raw in files.items():
            dest = root / version / relative
            dest.parent.mkdir(parents=True, exist_ok=True)
            with dest.open("xb") as stream:
                stream.write(raw)


def prepare(out, types, build_id):
    sys.path[:0] = [str(ROOT / "tools/asset_baker"), str(ROOT / "tools/binding_generator")]
    try:
        from nova_baker.ref_delivery import build_delivery
        snapshots, indexes, catalogs = {}, {}, {}
        (out / "build").mkdir()
        with TemporaryDirectory(prefix="input-", dir=out) as name:
            temp = Path(name).resolve(strict=True)
            require(temp.parent == out, "unexpected source directory")
            for version in ("A", "B"):
                source = temp / version
                snapshots[version] = project(source, types, version)
                files = inventory(source)
                built = out / "build" / version
                receipt = build_delivery(source, built, target="windows", build_id=build_id,
                                         abi=1, types_sha256=f.TYPES_SHA256)
                require(inventory(source) == files, "packager changed input")
                indexes[version] = {n: digest(built / n) for n in ("sources.json", "receipt.json")}
                delivery = built / "delivery"
                require(set(inventory(delivery)) == FILES, "unexpected delivery contents")
                catalogs[version] = digest(delivery / "catalog.json")
                require(receipt["contentRevision"] == catalogs[version] and receipt["buildId"] == build_id and
                        receipt == json.loads((built / "receipt.json").read_bytes()), "wrong delivery receipt")
        require(not temp.exists() and catalogs["A"] != catalogs["B"], "source retained or identical catalogs")
        return snapshots, indexes, catalogs
    finally:
        del sys.path[:2]


def invalid_catalog(raw):
    # The declaration also has a version; change just the top-level schema.
    before, last, suffix = raw.rpartition(b'"version":1')
    require(last and suffix.strip() == b"}", "unexpected catalog encoding")
    changed = before + b'"version":2' + suffix
    require(json.loads(changed) == {**json.loads(raw), "version": 2}, "changed a nested version")
    return changed


def corrupt_scene(raw, catalog):
    scene = catalog["assets"][f.SCENE_GUID]
    block = scene["document"]
    start, size = block["offset"], block["size"]
    old = raw[start:start + size]
    require(scene["pack"] == "onDemand" and start >= 40 and len(old) == size and
            sha256(old).hexdigest() == block["sha256"], "unexpected Scene block")
    new = preview.edit(old, b"0.5", b"0.4")
    return raw[:start] + new + raw[start + size:]


def stage_packs(data, built, catalogs):
    for slot in dict.fromkeys(STAGES):
        folder = data / slot
        folder.mkdir(parents=True)
        for name in sorted(FILES):
            if slot == "missing" and name == "onDemand.pack":
                continue
            version = "A" if slot == "A" or (slot == "mixed" and name == "onDemand.pack") else "B"
            delivery = built / version / "delivery"
            raw = (delivery / name).read_bytes()
            if slot == "incompatible" and name == "catalog.json":
                raw = invalid_catalog(raw)
                catalogs[slot] = sha256(raw).hexdigest()
            if slot == "corrupt" and name == "onDemand.pack":
                raw = corrupt_scene(raw, json.loads((delivery / "catalog.json").read_bytes()))
            with (folder / name).open("xb") as stream:
                stream.write(raw)


def check_step(frame, seq):
    event = frame["input"]
    segment, step = divmod(seq - 1, 13)
    if 1 <= step <= 8:
        x = (760, 780, 240, 720)[(step - 1) // 2]
        command, message, kind = ("DOWN", 513, 2) if step % 2 else ("UP", 514, 3)
        require(event and (event["message"], event["kind"], event["x"], event["y"]) == (message, kind, x, 270)
                and event["generation"] == frame["runtimeGeneration"] and event["code"] == 1
                and event["result"] == "game" and event["hasPosition"] is True and event["injected"] is True
                and event["serial"] == segment * 8 + step, f"misrouted input at {seq}")
    else:
        command = "TICK" if step else ("OPEN" if seq == 1 else "RELOAD")
        require(event is None, f"unscheduled input at {seq}")
    require(frame["command"] == command, f"unexpected command at {seq}")


def check_error(error, slot):
    if slot is None:
        require(error is None, f"unexpected error {error}")
        return
    file = "catalog.json" if slot == "incompatible" else "onDemand.pack"
    require(error and error["code"] == FAULTS[slot] and error["file"] == file,
            f"wrong {slot} rejection: {error}")
    if slot == "corrupt":
        require(error["path"] == f"/assets/{f.SCENE_GUID}/document" and error["offset"] >= 40,
                "wrong corrupt Scene location")
    elif slot == "incompatible":
        require(error["path"] == "/version", "wrong incompatible catalog location")


def verify(lines, mode, session, pid, report, frequency):
    if mode == "cold":
        require(len(lines) == 1, "unexpected cold start output")
        entry = preview.packet(lines[0], "RF_ERROR", session, 1)
        require(entry["frame"] == 1 and entry["candidate"] == "A" and entry["startup"] and
                entry["reads"] == ["catalog.json", "startup.pack"], "wrong initial load failure")
        check_error(entry["error"], "missing")
        return []
    require(len(lines) == 2 * FRAMES + 1, f"wrong {mode} output length {len(lines)}")
    layout = clicks = last_qpc = 0
    trace = []
    for seq in range(1, FRAMES + 1):
        segment, step = divmod(seq - 1, 13)
        slot = STAGES[segment]
        game = preview.packet(lines[2 * seq - 2], "RF_GAME", session, seq)
        frame = preview.packet(lines[2 * seq - 1], "RF_FRAME", session, seq)
        check_step(frame, seq)
        require(game["frame"] == frame["frame"] == frame["gameFrames"] == seq and
                game["inputFrame"] == frame["inputFrame"] == seq - 1 and
                game["inputLayout"] == frame["inputLayout"] == layout and
                game["timeNs"] == frame["timeNs"] == (seq - 1) * 125_000_000 and
                game["elapsedNs"] == frame["elapsedNs"] == (0 if seq == 1 else 125_000_000),
                f"{mode}: wrong frame or time at {seq}")
        require(frame["applicationBuild"] == report["buildId"] and
                frame["languageBuild"] == report["targets"][mode]["languageBuildId"] and
                (frame["pid"], frame["width"], frame["height"]) == (pid, 960, 540) and
                (frame["vendor"], frame["adapter"]) == (0x10de, 0x24c9) and
                all(frame[key] is True for key in ("submitted", "presented", "readback")) and
                frame["file"] == f"{seq}.rgba" and frame["qpcFrequency"] == frequency and
                frame["presentQpc"] > last_qpc, f"{mode}: wrong presentation at {seq}")
        last_qpc = frame["presentQpc"]
        publish = step == 0 and slot not in FAULTS
        if publish:
            layout += 1
            clicks = 0
        check_error(game["error"], slot if step == 0 and slot in FAULTS and mode == "package" else None)
        version = "B" if slot == "B" else "A"
        require(game["candidate"] == slot and game["segment"] == segment and game["step"] == step and
                game["published"] is publish and game["version"] == version and
                game["layout"] == frame["layout"] == frame["drawLayout"] == layout and
                all(frame[k] is publish for k in ("stageAttempted", "staged", "useCandidate")),
                f"{mode}: wrong publication at {seq}")
        clicked = {2: 17 if version == "B" else 0, 6: 16, 8: 17}.get(step, 0)
        clicks += int(clicked != 0)
        require(game["clicked"] == clicked and game["clicks"] == clicks, f"{mode}: wrong click at {seq}")
        for card, burst in zip((16, 17), game["bursts"], strict=True):
            count = (8 if version == "B" else 12) if clicked == card else 0
            require(burst["requested"] == burst["accepted"] == count and burst["dropped"] == 0,
                    f"{mode}: wrong burst for {card} at {seq}")
        comparable = {key: value for key, value in game.items()
                      if key not in ("session", "error", "reads", "startup")}
        trace.append((comparable, frame["input"], frame["draws"]))
    close = preview.packet(lines[-1], "RF_REPLY", session, FRAMES + 1)
    require(close["command"] == "CLOSE" and close["ok"] is True and close["reason"] is None,
            f"{mode}: failed shutdown")
    return trace


def launch(folder, catalogs, session):
    app, tmp = folder / "app", folder / "temp"
    tmp.mkdir()
    system = os.environ["SystemRoot"]
    env = dict(SystemRoot=system, WINDIR=system, PATH=str(Path(system) / "System32"),
               TEMP=str(tmp), TMP=str(tmp), DOTNET_CLI_HOME=str(tmp),
               USERPROFILE=str(tmp), APPDATA=str(tmp), LOCALAPPDATA=str(tmp),
               SystemDrive=Path(system).drive, ProgramData=os.environ["ProgramData"],
               DOTNET_ROOT=str(app / "dotnet"), DOTNET_ROOT_X64=str(app / "dotnet"),
               DOTNET_MULTILEVEL_LOOKUP="0", DOTNET_EnableDiagnostics="0", DOTNET_NOLOGO="1")
    args = [app / "NovaFixture.exe", catalogs["A"], catalogs["B"], catalogs["incompatible"], session]
    lines = []
    with ((folder / "events.jsonl").open("x", encoding="utf-8") as events,
          (folder / "stderr.log").open("xb") as errors,
          preview.launch(args, folder, env, errors) as proc):
        timer = Timer(180, proc.kill)
        timer.start()
        try:
            with preview.observed(proc, folder) as processes:
                # The child blocks on EOF until the Job is tracking launches.
                proc.stdin.close()
                for line in proc.stdout:
                    raw = line.rstrip("\r\n")
                    preview.log(events, seq=1 + len(lines) // 2, raw=raw)
                    lines.append(raw)
                code = proc.wait(timeout=15)
                total = processes()
                require(total == 1, f"expected one fixture process, got {total}")
        finally:
            timer.cancel()
            if proc.poll() is None:
                proc.kill()
    return proc.pid, code, total, lines


def play(build, folder, mode, report, catalogs):
    target = "package" if mode == "cold" else mode
    app, data, captures = (folder / name for name in ("app", "data", "readbacks"))
    captures.mkdir()
    shutil.copytree(build / target, app)
    before = inventory(data)
    require(inventory(app) == report["files"][target], "runtime changed on relocation")
    session = uuid.uuid4().hex
    frequency = preview.counter("QueryPerformanceFrequency")()
    pid, code, total, lines = launch(folder, catalogs, session)
    require(code == (3 if mode == "cold" else 0), f"{mode}: unexpected exit {code}")
    trace = verify(lines, mode, session, pid, report, frequency)
    require(inventory(data) == before and inventory(app) == report["files"][target],
            f"{mode}: changed inputs during fixture")
    images = inventory(captures)
    require(set(images) == {f"{i + 1}.rgba" for i in range(len(trace))} and
            all((captures / name).stat().st_size == 960 * 540 * 4 for name in images),
            f"{mode}: unexpected or incomplete readback")
    records = {name: digest(folder / name) for name in ("events.jsonl", "processes.jsonl", "stderr.log")}
    summary = dict(mode=mode, session=session, pid=pid, processes=total, exit=code, frames=len(trace),
                   qpcFrequency=frequency, buildId=report["buildId"], catalogs=catalogs, data=before,
                   records=records, readbacks=images)
    return write(folder / "summary.json", summary), trace, images


def run(build, pin, types, out):
    require(os.name == "nt", "requires the reserved Windows host")
    build, types, out = build.resolve(strict=True), types.resolve(strict=True), out.resolve()
    require(not out.exists() and not any(out.is_relative_to(p) for p in (ROOT, build, types.parent)),
            "use an empty new directory outside the sources and build")
    report = check_build(build, pin)
    driver = digest(Path(__file__))
    helpers = {name: digest(ROOT / name) for name in PROGRAMS}
    out.mkdir(parents=True)
    try:
        inputs, indexes, catalogs = prepare(out, types, report["buildId"])
        cold, package, source = (out / mode for mode in ("cold", "package", "source"))
        stage_packs(package / "data", out / "build", catalogs)
        startup = cold / "data" / "A"
        startup.mkdir(parents=True)
        for name in ("catalog.json", "startup.pack"):
            shutil.copyfile(package / "data" / "A" / name, startup / name)
        require(not source.exists(), "source deployment present during package launch")
        failed, _, _ = play(build, cold, "cold", report, catalogs)
        pins = {}
        pins["package"], delivered, images = play(build, package, "package", report, catalogs)
        restore(source / "data", inputs)
        pins["source"], original, reference = play(build, source, "source", report, catalogs)
        for frame, (left, right) in enumerate(zip(original, delivered, strict=True), 1):
            require(left == right, f"source and package input, game or drawing mismatch at {frame}")
            name = f"{frame}.rgba"
            require(images[name] == reference[name], f"source and package image mismatch at {frame}")
        require(check_build(build, pin) == report and digest(Path(__file__)) == driver, "input changed during run")
        require(all(digest(ROOT / name) == sha for name, sha in helpers.items()), "helper changed during run")
        summary = dict(task="RFLOAD-03-DRIVE", driver=driver, helpers=helpers, build=pin, buildId=report["buildId"],
                       runs={mode: mode for mode in MODES}, pins=pins, catalogs=catalogs, indexes=indexes, cold=failed)
        return dict(out=str(out), pin=write(out / "summary.json", summary), buildId=report["buildId"])
    except Exception as error:
        write(out / "failure.json", dict(driver=driver, build=pin, error=str(error)))
        raise


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", required=True, type=Path)
    parser.add_argument("--pin", required=True, help="SHA-256 of report.json")
    parser.add_argument("--types", required=True, type=Path)
    parser.add_argument("--out", required=True, type=Path)
    print(json.dumps(run(**vars(parser.parse_args()))))
