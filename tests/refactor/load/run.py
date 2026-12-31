"""RFLOAD-01. Precompile once, then test one relocated CPU host on source files."""
from collections import Counter
from contextlib import contextmanager
import ctypes
from ctypes import wintypes
from hashlib import sha256
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
from threading import Timer
import time

HERE = Path(__file__).resolve().parent
sys.path[:0] = [str(HERE), str(HERE.parent / "data")]
try:
    from prepare import arguments, digest, isolated, prepare
    import card_fixture as fixture
finally:
    del sys.path[:2]


def require(condition, message):
    if not condition:
        raise ValueError(message)


def fingerprints(root):
    return {p.relative_to(root).as_posix(): digest(p) for p in sorted(root.rglob("*")) if p.is_file()}


def snapshot_id(hashes):
    result = sha256()
    for path, value in sorted(hashes.items()):
        result.update(path.encode() + b"\0" + bytes.fromhex(value))
    return result.hexdigest()


def runtime_only(dotnet, out):
    """Stage .NET without sdk/, MSBuild, builder or project files."""
    host = out / dotnet.name
    out.mkdir(parents=True)
    shutil.copyfile(dotnet, host)
    for rel in ("host/fxr", "shared/Microsoft.NETCore.App"):
        parent = dotnet.parent / rel
        versions = [p for p in parent.iterdir() if p.is_dir() and p.name.startswith("10.0.")
                    and p.name.split(".")[-1].isdigit()]
        selected = max(versions, key=lambda p: int(p.name.split(".")[-1]))
        shutil.copytree(selected, out / rel / selected.name)
    return host


class Accounting(ctypes.Structure):
    _fields_ = [("times", ctypes.c_int64 * 4), ("faults", wintypes.DWORD),
                ("total", wintypes.DWORD), ("active", wintypes.DWORD), ("terminated", wintypes.DWORD)]


@contextmanager
def observed(process):
    # Count even child processes ending between requests. The host blocks
    # on stdin until after assignment and the first explicit open request.
    kernel = ctypes.WinDLL("kernel32", use_last_error=True)

    def bind(name, result, *params):
        function = getattr(kernel, name)
        function.argtypes = params
        function.restype = result
        return function

    handle = wintypes.HANDLE
    create = bind("CreateJobObjectW", handle, ctypes.c_void_p, wintypes.LPCWSTR)
    assign = bind("AssignProcessToJobObject", wintypes.BOOL, handle, handle)
    query = bind("QueryInformationJobObject", wintypes.BOOL, handle, ctypes.c_int,
                 ctypes.c_void_p, wintypes.DWORD, ctypes.c_void_p)
    close = bind("CloseHandle", wintypes.BOOL, handle)
    job = create(None, None)
    if not job:
        raise ctypes.WinError(ctypes.get_last_error())
    try:
        if not assign(job, int(process._handle)):
            raise ctypes.WinError(ctypes.get_last_error())

        def total():
            stats = Accounting()
            if not query(job, 1, ctypes.byref(stats), ctypes.sizeof(stats), None):
                raise ctypes.WinError(ctypes.get_last_error())
            return stats.total

        yield total
    finally:
        close(job)


def verify_open(reply, hashes, previous, ok):
    require(reply["op"] == "open", "missing load operation")
    if not ok:
        error = reply["error"]
        require(error and error["file"] == fixture.SWORD_PATH and
                error["path"] == "/children/0/components/1/fields/texture/localId" and error["code"] == "missing_slice",
                "missing source diagnostic")
        require(error.get("chain") in ([root, fixture.CARD_GUID, fixture.SWORD_GUID]
                                       for root in (fixture.UI_GUID, fixture.SCENE_GUID)),
                "missing reference chain")
        require(reply["data"] is None and reply["source"] == previous, "failed candidate leaked")
        return
    require(reply["error"] is None, str(reply))
    require(Counter(reply["reads"]) == Counter({path: 2 for path in hashes}),
            "capture and verification did not cover exactly the project inputs")
    require(reply["data"]["hashes"] == hashes and reply["source"] == snapshot_id(hashes),
            "host observed a different snapshot")


def verify_cards(data, width, *, count=12, sword=.5):
    cards = data["cards"]
    require([c["id"] for c in cards] == [16, 17], "wrong placement order")
    require([c["text"] for c in cards] == ["左卡", "右卡"], "wrong source text")
    require(data["health"] == dict(maxHp=150, recoverySpeed=5), "explicit or default Health field")
    for c, x, w, opacity in zip(cards, (180, 660), (120, width), (1, sword)):
        require(c["bounds"] == dict(x=x, y=238, width=w, height=64), "bad layout")
        require(c["action"] == "claim" and c["effect"] == fixture.FX_GUID and c["count"] == count,
                "action or effect binding")
        require(c["image"] == dict(guid=fixture.IMAGE_GUID, localId="7", file=fixture.IMAGE_PATH,
                                   digest=data["hashes"][fixture.IMAGE_PATH], rect=[0, 0, 1, 1]), "bad texture slot")

        for role, root, expected in (("panel", fixture.UI_GUID, 1), ("sword", fixture.SCENE_GUID, opacity)):
            entry = c[role]
            require(entry["opacity"] == expected and entry["root"] == root and
                    entry["placements"] == [str(c["id"]), "4"] and
                    entry["chain"] == [root, fixture.CARD_GUID, fixture.SWORD_GUID] and
                    entry["stableId"] == "2" and entry["typeGuid"] == "d100000000000001",
                    "template instance or stable field mismatch")
    draws = data["frame"]["commands"]
    require([item["tag"] for item in draws] == [16, 1016, 17, 1017], "missing or swapped draws")
    require(draws[2]["width"] == width and draws[3]["rgba"] & 255 == round(255 * sword), "stale draw")


def verify_tap(reply, expected, generation, source):
    require(reply["op"] == "tap" and reply["error"] is None and reply["reads"] == [], "unexpected input load")
    require(reply["generation"] == generation and reply["source"] == source, "tap on wrong view")
    down, up = reply["data"]["down"], reply["data"]["up"]
    require(down["clicked"] == 0 and up["clicked"] == expected and up["tick"] == down["tick"] + 1 and
            up["clicks"] == down["clicks"] + bool(expected), "tap routed to wrong card")


def exercise(project, call):
    source, generation = None, 0
    sword = project / fixture.SWORD_PATH
    valid = sword.read_bytes()
    missing = valid.replace(b'"localId": "7"', b'"localId": "8"')

    def load(width, *, ok=True, count=12):
        nonlocal source, generation
        before = fingerprints(project)
        reply = call(dict(op="open"))
        require(fingerprints(project) == before, "project rewritten by host")
        verify_open(reply, before, source, ok)
        if ok:
            verify_cards(reply["data"], width, count=count)
            generation += 1
            source = reply["source"]
        else:
            offset = reply["error"]["offset"]
            require(missing[offset:offset + 3] == b'"8"', "wrong failing byte offset")
        require(reply["generation"] == generation, "wrong generation")

    def tap(x, target):
        verify_tap(call(dict(op="tap", x=x, y=270)), target, generation, source)

    sword.write_bytes(missing)
    load(80, ok=False)
    sword.write_bytes(valid)
    load(80)
    tap(240, 16)
    tap(720, 17)
    tap(760, 0)
    ui = project / fixture.UI_PATH
    ui.write_bytes(ui.read_bytes().replace(b'"width": 80', b'"width": 120'))
    load(120)
    tap(760, 17)
    tap(780, 0)
    sword.write_bytes(missing)
    load(120, ok=False)
    tap(760, 17)
    sword.write_bytes(valid)
    load(120)
    stars = project / fixture.FX_PATH
    stat = stars.stat()
    stars.write_bytes(stars.read_bytes().replace(b'"count": 12', b'"count": 10'))
    os.utime(stars, ns=(stat.st_atime_ns, stat.st_mtime_ns))
    require(stars.stat().st_mtime_ns == stat.st_mtime_ns, "file time drift")
    load(120, count=10)
    tap(240, 16)
    return generation


def session(out, stage, project, runtime):
    host = stage / "host" / "Host.dll"
    scratch = stage / "scratch"
    scratch.mkdir()
    env = dict(SystemRoot=os.environ["SystemRoot"], PATH=str(runtime.parent),
               DOTNET_ROOT=str(runtime.parent), DOTNET_ROOT_X64=str(runtime.parent),
               DOTNET_EnableDiagnostics="0", DOTNET_MULTILEVEL_LOOKUP="0", DOTNET_NOLOGO="1",
               DOTNET_CLI_TELEMETRY_OPTOUT="1", TEMP=str(scratch), TMP=str(scratch))
    command = [str(runtime), str(host), str(project)]
    seq = 0
    with (out / "stderr.log").open("wb") as errors, (out / "session.jsonl").open("x", encoding="utf-8") as log:
        with subprocess.Popen(command, cwd=stage, env=env, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                              stderr=errors, text=True, encoding="utf-8") as proc:
            timer = Timer(60, proc.kill)
            timer.start()
            try:
                with observed(proc) as total:
                    greeting = json.loads(proc.stdout.readline())
                    require(greeting["process"] == proc.pid and greeting["scope"] == "managed-cpu", "wrong process")

                    def call(request):
                        nonlocal seq
                        seq += 1
                        start = time.perf_counter_ns()
                        proc.stdin.write(json.dumps(request) + "\n")
                        proc.stdin.flush()
                        reply = json.loads(proc.stdout.readline())
                        event = dict(request=request, result=reply, roundTripNs=time.perf_counter_ns() - start)
                        print(json.dumps(event, ensure_ascii=False), file=log, flush=True)
                        require(reply["seq"] == seq and reply["process"] == proc.pid, "stale reply")
                        return reply

                    accepted = exercise(project, call)
                    proc.stdin.close()
                    require(proc.wait(timeout=10) == 0 and not proc.stdout.read(), "unexpected host exit")
                    require(total() == 1, "host started another process")
                    return dict(command=command, hello=greeting, accepted=accepted, calls=seq, processes=total())
            finally:
                timer.cancel()
                if proc.poll() is None:
                    proc.kill()


def run(out, dotnet, sdk, sdk_pin, types):
    require(os.name == "nt", "Windows job accounting required")
    out, dotnet, sdk, types = isolated(out, dotnet, sdk, types)
    stage = out / "deployment"
    project = stage / "工程"
    compiled = prepare(out / "compile", dotnet, sdk, sdk_pin, types)
    runtime = runtime_only(dotnet, stage / "runtime")
    host = stage / "host"
    shutil.copytree(compiled.parent, host)
    prepared = json.loads((out / "compile/prepare.json").read_bytes())
    require(fingerprints(host) == prepared["files"], "host changed after compilation")
    fixture.make_project(project, types)
    before = fingerprints(project)
    shutil.copytree(project, out / "inputs")
    inventory = fingerprints(stage)
    report = session(out, stage, project, runtime)
    after = fingerprints(project)
    changed = {name for name in before if before[name] != after.get(name)}
    require(changed == {fixture.UI_PATH, fixture.FX_PATH}, "unrelated source edits")
    expected = inventory | {"工程/" + p: after[p] for p in changed}
    require(fingerprints(stage) == expected, "unexpected output or altered runtime")
    report.update(before=before, after=after, host=prepared["files"], sdk=sdk_pin,
                  verification="managed CPU only", prepare=digest(out / "compile/prepare.json"),
                  session=digest(out / "session.jsonl"), runner=digest(Path(__file__)),
                  fixture=digest(Path(fixture.__file__)))
    (out / "summary.json").write_text(json.dumps(report, indent=2) + "\n", "utf-8")
    return report


if __name__ == "__main__":
    print(json.dumps(run(**vars(arguments(__doc__)))))
