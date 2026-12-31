"""RFLOAD-02. Run one relocated Windows preview without building it.

Reserve Windows-CoreCLR, Windows-D3D12, device:gpu-10de-24c9 and device:gpu-01.
The host directs DOWN and UP only to its own hidden, off-screen window.
"""
import argparse
from base64 import b64encode
from contextlib import ExitStack, contextmanager
import ctypes
from ctypes import wintypes
from hashlib import sha256
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
from threading import Thread, Timer
import uuid

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
sys.path.insert(0, str(HERE.parent))
try:
    from run import Accounting, digest, fixture, require, snapshot_id
finally:
    sys.path.pop(0)


def inventory(root):
    files = {}
    for path in sorted(root.rglob("*")):
        require(not path.is_symlink() and path.resolve() == path, f"unexpected link: {path}")
        if path.is_file():
            files[path.relative_to(root).as_posix()] = digest(path)
    return files


def package(build, pin):
    raw = (build / "report.json").read_bytes()
    require(sha256(raw).hexdigest() == pin, "unexpected build report")
    report = json.loads(raw)
    files = report["files"]
    require(report["task"] == "RFLOAD-02-BUILD" and report["entry"] == "NovaPreview.exe" and
            report["types"] == fixture.TYPES_SHA256 and
            {"NovaPreview.exe", "Game.dll", "Game.runtimeconfig.json", "Game.deps.json"} <= files.keys(),
            "wrong host or declarations")
    require(files == inventory(build / "app"), "application changed after build")
    return report


def project_a(root, types):
    fixture.make_project(root, types)
    path = root / fixture.SCENE_PATH
    with_override = path.read_bytes()
    scene = json.loads(with_override)
    right, = [c for c in scene["children"] if c["localId"] == "17"]
    require(right.pop("overrides") == [dict(placements=["4"], node="9", component="11",
                                             field="opacity", value=.5)], "wrong scene override")
    path.write_bytes((json.dumps(scene, ensure_ascii=False, indent=2) + "\n").encode())
    return with_override


def edit(raw, before, after):
    require(raw.count(before) == 1, f"expected one occurrence of {before!r}")
    return raw.replace(before, after)


def exercise(project, scene, save, command):
    panel = (project / fixture.UI_PATH).read_bytes()
    sword = (project / fixture.SWORD_PATH).read_bytes()
    stars = (project / fixture.FX_PATH).read_bytes()
    wide = edit(panel, b'"width": 80', b'"width": 120')

    def tap(x, target):
        command(f"DOWN {x} 270")
        command(f"UP {x} 270", clicked=target)

    def reject(verb, fault):
        command(verb, fault=fault)
        tap(760, 0)
        tap(720, 17)

    command("OPEN", publish="open")
    tap(240, 16)
    tap(720, 17)
    tap(760, 0)
    save("partial", fixture.UI_PATH, wide[:len(wide) // 2])
    reject("RELOAD", "invalid_json")
    save("repair-panel", fixture.UI_PATH, panel)
    save("missing-slice", fixture.SWORD_PATH, edit(sword, b'"localId": "7"', b'"localId": "8"'))
    reject("RELOAD", "missing_slice")
    save("repair-slice", fixture.SWORD_PATH, sword)
    save("zero-width", fixture.UI_PATH, edit(panel, b'"width": 80', b'"width": 0'))
    reject("RELOAD", "empty_preview_control")
    save("candidate", fixture.UI_PATH, wide)
    reject("STALE", "stale_request")
    reject("FAIL_UPLOAD", "upload_failed")
    reject("FAIL_PRESENT", "present_failed")

    # Measure an ordinary edit separately from time spent in the fault sequence.
    save("restore", fixture.UI_PATH, panel)
    command("DOWN 720 270")
    save("resize", fixture.UI_PATH, wide)
    command("RELOAD", publish="resize")
    command("UP 720 270")  # Press belonged to the old instance.
    tap(760, 17)
    tap(780, 0)
    command("DOWN 720 270")
    save("scene", fixture.SCENE_PATH, scene)
    command("RELOAD", publish="scene")
    command("UP 720 270")  # Same rectangle, but no longer the same instance.
    command("TICK")
    tap(240, 16)
    tap(760, 17)
    tap(780, 0)
    save("stars", fixture.FX_PATH, edit(stars, b'"count": 12', b'"count": 8'))
    command("RELOAD", publish="stars")
    tap(240, 16)
    tap(760, 17)
    command("CLOSE")


def counter(name):
    read = getattr(ctypes.WinDLL("kernel32", use_last_error=True), name)
    read.argtypes = [ctypes.POINTER(ctypes.c_int64)]
    read.restype = ctypes.c_int

    def value():
        result = ctypes.c_int64()
        if not read(ctypes.byref(result)):
            raise ctypes.WinError(ctypes.get_last_error())
        return result.value

    return value


def log(stream, **record):
    print(json.dumps(record, ensure_ascii=False, allow_nan=False), file=stream, flush=True)


def save_source(work, name, content, before, now):
    target = work / name
    require(digest(target) == before, f"source changed before save: {name}")
    pending = target.with_name(target.name + ".pending")
    with pending.open("xb") as file:
        file.write(content)
    os.replace(pending, target)
    return now()


def packet(line, tag, session, seq):
    prefix, sep, payload = line.partition(" ")
    require(sep and prefix == tag, f"expected {tag} at command {seq}, got {prefix[:60]}")
    entry = json.loads(payload)
    require(entry["session"] == session and entry["seq"] == seq, f"stale {tag} at command {seq}")
    return entry


def check_pixels(path, width, half):
    data = path.read_bytes()
    require(len(data) == 960 * 540 * 4, f"invalid length: {path.name}")
    for x, y, red in ((180, 270, 96), (659, 270, 0), (660, 270, 96), (739, 270, 96),
                      (740, 270, 96 if width == 120 else 0), (760, 270, 96 if width == 120 else 0),
                      (780, 270, 0), (190, 250, 255), (670, 250, 176 if half else 255)):
        offset = (y * 960 + x) * 4
        pixel = data[offset:offset + 4]
        require(pixel[1:] == b"\0\0\xff" and abs(pixel[0] - red) <= int(red == 176),
                f"{path.name} at {(x, y)}: expected red {red}, got {tuple(pixel)}")
    return sha256(data).hexdigest()


def timing(save, command, frame, frequency):
    start, end = save["qpc"], frame["presentQpc"]
    require(save["nextCommand"] == command["seq"] == frame["seq"] and
            save["precedingFrame"] + 1 == frame["frame"] and frame["presented"] is True and
            frame["qpcFrequency"] == frequency > 0 and
            0 < start <= command["sendQpc"] <= end <= command["receivedQpc"],
            "save, reload and first presentation do not share a timeline")
    return dict(label=save["label"], save=save["seq"], command=command["seq"], frame=frame["frame"],
                savedQpc=start, presentQpc=end, elapsedNs=(end - start) * 1_000_000_000 // frequency)


def check_error(error, fault):
    if fault is None:
        require(error is None, f"unexpected game error: {error}")
        return
    require(error and error["code"] == fault, f"expected {fault}, got {error}")
    if fault == "invalid_json":
        require(error["file"] == fixture.UI_PATH, "wrong partial file")
    elif fault == "empty_preview_control":
        require(error["file"] == fixture.UI_PATH and error["path"] == "/children/1/layout/width",
                "wrong empty control")
    elif fault == "missing_slice":
        require(error["file"] == fixture.SWORD_PATH and
                error["path"] == "/children/0/components/1/fields/texture/localId", "wrong slice reference")


class Session:
    def __init__(self, out, proc, session, files, stack, processes, report):
        self.out, self.proc, self.session, self.files = out, proc, session, files
        self.processes, self.report = processes, report
        self.work = out / "work"
        self.now = counter("QueryPerformanceCounter")
        self.frequency = counter("QueryPerformanceFrequency")()
        self.commands, self.events, self.saves = [
            stack.enter_context((out / f"{stem}.jsonl").open("x", encoding="utf-8", newline="\n"))
            for stem in ("commands", "events", "saves")]
        self.seq = self.serial = self.frame = self.layout = self.shown = self.clicks = self.saved = 0
        self.last_save = None
        self.images = {}
        self.timings = []

    def save(self, label, name, data):
        before, after = self.files[name], sha256(data).hexdigest()
        require(before != after, "no-op save")
        stamp = save_source(self.work, name, data, before, self.now)
        self.saved += 1
        self.files[name] = after
        self.last_save = dict(seq=self.saved, label=label, path=name, before=before, after=after,
                              bytes=b64encode(data).decode("ascii"), qpc=stamp,
                              precedingFrame=self.frame, nextCommand=self.seq + 1)
        log(self.saves, **self.last_save)

    def read(self, tag):
        line = self.proc.stdout.readline().rstrip("\r\n")
        log(self.events, seq=self.seq, raw=line)
        return packet(line, tag, self.session, self.seq)

    def command(self, action, *, clicked=0, publish=None, fault=None):
        self.seq += 1
        verb = action.split()[0]
        request = f"{self.seq} {action}"
        sent = self.now()
        try:
            self.proc.stdin.write(request + "\n")
            self.proc.stdin.flush()
            if verb != "CLOSE":
                game, frame = self.read("RF_GAME"), self.read("RF_FRAME")
            reply = self.read("RF_REPLY")
        finally:
            record = dict(seq=self.seq, command=request, sendQpc=sent, receivedQpc=self.now(),
                          processes=self.processes())
            log(self.commands, **record)
        require(reply["ok"] is True and reply["command"] == verb and reply["reason"] is None,
                f"command failed: {reply}")
        require(inventory(self.work) == self.files, f"unexpected project write during {request}")
        if verb == "CLOSE":
            return
        self.frame += 1
        self.clicks += int(clicked != 0)
        require(game["frame"] == frame["frame"] == self.frame and frame["command"] == verb and
                frame["applicationBuild"] == self.report["buildId"] and
                frame["languageBuild"] == self.report["languageBuildId"] and
                (frame["pid"], frame["width"], frame["height"]) == (self.proc.pid, 960, 540) and
                (frame["vendor"], frame["adapter"]) == (0x10de, 0x24c9), f"unexpected host: {request}")
        require(game["inputFrame"] == frame["inputFrame"] == self.shown and
                game["inputLayout"] == frame["inputLayout"] == self.layout, f"wrong input layout: {request}")
        event = frame["input"]
        if verb in ("DOWN", "UP"):
            self.serial += 1
            message, kind = (513, 2) if verb == "DOWN" else (514, 3)
            require(event and event["message"] == message and event["kind"] == kind and
                    event["serial"] == self.serial and event["result"] == "game" and
                    event["injected"] is True and event["hasPosition"] is True and
                    [event["x"], event["y"]] == list(map(int, action.split()[1:])),
                    f"misrouted input: {request}")
        else:
            require(event is None, f"unrequested input: {request}")
        check_error(game["error"], fault)
        self.layout += int(bool(publish))
        require(game["published"] is bool(publish) and game["layout"] == frame["layout"] == self.layout and
                game["clicks"] == self.clicks and game["clicked"] == clicked,
                f"unexpected publication or click: {request}")
        check_bursts(game["bursts"], clicked, self.layout)
        displayed = verb != "FAIL_PRESENT"
        require(all(frame[key] is displayed for key in ("submitted", "presented", "readback")),
                f"unexpected presentation state: {request}")
        if not displayed:
            require(frame["file"] is None and frame["presentQpc"] == 0, "capture from failed presentation")
            return
        require(frame["file"] == f"{self.frame}.rgba" and frame["qpcFrequency"] == self.frequency and
                0 < sent <= frame["presentQpc"] <= record["receivedQpc"], f"wrong presentation: {request}")
        self.images[frame["file"]] = check_pixels(self.out / "readbacks" / frame["file"],
                                                  80 if self.layout == 1 else 120, self.layout >= 3)
        self.shown = self.frame
        if publish in ("resize", "scene", "stars"):
            require(self.last_save["label"] == publish, "missing source edit")
            self.timings.append(timing(self.last_save, record, frame, self.frequency))


def check_bursts(bursts, clicked, layout):
    require(len(bursts) == 2, "missing card effect")
    for key, event in zip((16, 17), bursts):
        count = 8 if layout >= 4 and key == 17 else 12
        expected = count if clicked == key else 0
        require(event["requested"] == event["accepted"] == expected and event["dropped"] == 0,
                f"wrong effect count on card {key}")


@contextmanager
def observed(proc, out):
    """Count only this preview and its descendants. Record short-lived helpers too."""
    kernel = ctypes.WinDLL("kernel32", use_last_error=True)
    handle, dword, boolean = wintypes.HANDLE, wintypes.DWORD, wintypes.BOOL
    pointer = ctypes.POINTER

    def api(name, result, *parameters):
        function = getattr(kernel, name)
        function.restype, function.argtypes = result, parameters
        return function

    create = api("CreateJobObjectW", handle, handle, wintypes.LPCWSTR)
    associate = api("SetInformationJobObject", boolean, handle, ctypes.c_int, handle, dword)
    assign = api("AssignProcessToJobObject", boolean, handle, handle)
    query = api("QueryInformationJobObject", boolean, handle, ctypes.c_int, handle, dword, handle)
    port_create = api("CreateIoCompletionPort", handle, handle, handle, ctypes.c_size_t, dword)
    receive = api("GetQueuedCompletionStatus", boolean, handle, pointer(dword), pointer(ctypes.c_size_t),
                  pointer(handle), dword)
    post = api("PostQueuedCompletionStatus", boolean, handle, dword, ctypes.c_size_t, handle)
    open_process = api("OpenProcess", handle, dword, boolean, dword)
    image = api("QueryFullProcessImageNameW", boolean, handle, dword, wintypes.LPWSTR, pointer(dword))
    close = api("CloseHandle", boolean, handle)

    def check(value):
        if not value:
            raise ctypes.WinError(ctypes.get_last_error())
        return value

    with ExitStack() as stack:
        job = check(create(None, None))
        stack.callback(close, job)
        port = check(port_create(handle(-1), None, 0, 1))
        stack.callback(close, port)
        link = (handle * 2)(1, port)
        check(associate(job, 7, link, ctypes.sizeof(link)))  # JobObjectAssociateCompletionPortInformation
        events = stack.enter_context((out / "processes.jsonl").open("x", encoding="utf-8"))
        launches = []

        def watch():
            msg, key, pid = dword(), ctypes.c_size_t(), handle()
            while receive(port, ctypes.byref(msg), ctypes.byref(key), ctypes.byref(pid), 0xffffffff):
                if key.value == 0:
                    return
                if msg.value != 6:  # JOB_OBJECT_MSG_NEW_PROCESS
                    continue
                child = open_process(0x1000, False, pid.value)  # PROCESS_QUERY_LIMITED_INFORMATION
                path = None
                if child:
                    try:
                        buf, size = ctypes.create_unicode_buffer(32768), dword(32768)
                        if image(child, 0, buf, ctypes.byref(size)):
                            path = buf.value
                    finally:
                        close(child)
                launches.append(path)
                log(events, pid=pid.value, image=path)

        def total():
            stats = Accounting()
            check(query(job, 1, ctypes.byref(stats), ctypes.sizeof(stats), None))
            return stats.total

        thread = Thread(target=watch, daemon=True)
        thread.start()
        try:
            check(assign(job, int(proc._handle)))
            yield total
        finally:
            post(port, 0, 0, None)
            thread.join()
        require(len(launches) == total() and all(launches), "missing Job process identity")
        require(Path(launches[0]) == Path(proc.args[0]), "wrong preview executable")


def launch(args, cwd, env, errors):
    # CREATE_NO_WINDOW can attach a second process (conhost.exe) to this job.
    # Keep the explicit pipes and start with no console at all.
    return subprocess.Popen(args, cwd=cwd, env=env, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                            stderr=errors, text=True, encoding="utf-8", creationflags=subprocess.DETACHED_PROCESS)


def play(out, scene, before, report):
    app, work, captures, tmp = (out / name for name in ("app", "work", "readbacks", "temp"))
    captures.mkdir()
    tmp.mkdir()
    session = uuid.uuid4().hex
    system = os.environ["SystemRoot"]
    env = dict(SystemRoot=system, WINDIR=system, PATH=str(Path(system) / "System32"),
               NOVA_PREVIEW_ROOT=str(work), TEMP=str(tmp), TMP=str(tmp), DOTNET_CLI_HOME=str(tmp),
               USERPROFILE=str(tmp), APPDATA=str(tmp), LOCALAPPDATA=str(tmp),
               SystemDrive=Path(system).drive, ProgramData=os.environ["ProgramData"],
               DOTNET_ROOT=str(app / "dotnet"), DOTNET_ROOT_X64=str(app / "dotnet"),
               DOTNET_MULTILEVEL_LOOKUP="0", DOTNET_EnableDiagnostics="0", DOTNET_NOLOGO="1")
    with ExitStack() as stack:
        errors = stack.enter_context((out / "stderr.log").open("xb"))
        proc = stack.enter_context(launch([app / "NovaPreview.exe", session], captures, env, errors))
        timer = Timer(180, proc.kill)
        timer.start()
        try:
            with observed(proc, out) as processes:
                run = Session(out, proc, session, before.copy(), stack, processes, report)
                exercise(work, scene, run.save, run.command)
                proc.stdin.close()
                require(proc.wait(timeout=15) == 0 and not proc.stdout.read(), "unclean preview shutdown")
                total = processes()
                require(total == 1, f"expected one preview process, got {total}")
        finally:
            timer.cancel()
            if proc.poll() is None:
                proc.kill()
    require(inventory(captures) == run.images, "missing, changed or unexpected readback")
    require(inventory(work) == run.files and inventory(out / "project") == before, "source changed on exit")
    return dict(pid=proc.pid, session=session, processes=total, qpcFrequency=run.frequency, frames=run.frame,
                saves=run.saved, commands=run.seq, clicks=run.clicks, timings=run.timings, readbacks=run.images,
                before=snapshot_id(before), after=snapshot_id(run.files))


def run(build, pin, types, out):
    require(os.name == "nt", "requires the reserved Windows host")
    build, types, out = build.resolve(strict=True), types.resolve(strict=True), out.resolve()
    require(not out.exists() and not any(out.is_relative_to(p) for p in (ROOT, build, types.parent)),
            "use an empty new directory outside the sources and build")
    report = package(build, pin)
    driver = digest(Path(__file__))
    out.mkdir(parents=True)
    try:
        app, project = out / "app", out / "project"
        shutil.copytree(build / "app", app)
        require(inventory(app) == report["files"], "runtime changed on relocation")
        scene = project_a(project, types)
        shutil.copytree(project, out / "work")
        summary = play(out, scene, inventory(project), report)
        require(inventory(app) == report["files"] and package(build, pin) == report, "host changed during session")
        require(digest(Path(__file__)) == driver, "driver changed during session")
        logs = ("commands.jsonl", "saves.jsonl", "events.jsonl", "processes.jsonl", "stderr.log")
        records = {name: digest(out / name) for name in logs}
        summary.update(task="RFLOAD-02-DRIVE", driver=driver, build=pin, buildId=report["buildId"],
                       fixture=digest(Path(fixture.__file__)), records=records)
        path = out / "summary.json"
        path.write_text(json.dumps(summary, indent=2) + "\n", encoding="utf-8")
        return dict(out=str(out), pin=digest(path), timings=summary["timings"])
    except Exception as error:
        (out / "failure.json").write_text(json.dumps(dict(build=pin, driver=driver, error=str(error))) + "\n",
                                          encoding="utf-8")
        raise


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", required=True, type=Path)
    parser.add_argument("--pin", required=True, help="SHA-256 of report.json")
    parser.add_argument("--types", required=True, type=Path)
    parser.add_argument("--out", required=True, type=Path)
    print(json.dumps(run(**vars(parser.parse_args()))))
