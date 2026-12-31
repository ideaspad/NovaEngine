"""RFPORT-01. Use a pinned RFBASE-01 export and an isolated, never switched Windows desktop.

python -B tests/refactor/targets/windows/run.py --baseline <run> --pin <report-sha256>
    --dotnet <x64 .NET 10 dotnet.exe> --out <new external directory>
Reserve Windows-host, CoreCLR and D3D12 for a full run. --build-only does not start the game.
"""
import argparse
import base64
import ctypes as c
from ctypes import wintypes as w
import importlib.util
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import time
import uuid


ROOT = Path(__file__).resolve().parents[4]
PROBE = ROOT / "probes/refactor/targets/windows"


def load(name, path):
    spec = importlib.util.spec_from_file_location(name, ROOT / "tests/refactor" / path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


boot = load("rfboot", "startup/run.py")
base = load("rfbase", "baseline/run.py")
win = load("rfwindow", "baseline/windows.py")
require, digest, snapshot = boot.require, boot.digest, boot.snapshot


def read(path):
    return json.loads(path.read_bytes())


def size(folder):
    return sum(p.stat().st_size for p in folder.rglob("*") if p.is_file())


def client(args):
    """Verify the kit before invoking its builder. Keep the original export read-only."""
    out, source = args.out, args.baseline
    require(digest(source / "report.json") == args.pin, "unrecognized baseline")
    report = read(source / "report.json")
    require(report["task"] == "RFBASE-01" and report["status"] in ("passed", "startup-only"),
            "expected a usable RFBASE-01 kit")
    old = source / "package/receipt.json"
    require(digest(old) == report["build"]["receipt"], "baseline receipt changed")
    inputs = read(old)["inputs"]
    kit = shutil.copytree(source / "kit", out / "kit")
    files = snapshot(kit)
    require(files.pop("kit.json") == inputs["kit"] and files == read(kit / "kit.json")["files"], "kit changed")
    language = kit / "sdk/language/share/NovaLanguage"
    game = out / "project"
    game.mkdir()
    shutil.copyfile(PROBE / "Game.cs", game / "Game.cs")
    shutil.copyfile(language / "Nova.Game.cs", game / "Nova.Game.cs")
    shutil.copyfile(language / "Nova.Game.cpp", game / "project.cpp")
    shutil.copyfile(source / "content/project.h", game / "project.h")
    require(digest(game / "project.h") == inputs["project"]["project.h"], "texture mapping changed")
    content = shutil.copytree(source / "content/windows/development/p", out / "content")
    base.setup(out, args.dotnet)
    os.environ["PATH"] = str(args.dotnet.parent) + os.pathsep + os.environ["PATH"]
    os.environ["DOTNET_ROOT_X64"] = str(args.dotnet.parent)
    driver = [sys.executable, "-B", "-E", "-s", "-X", "utf8", kit / "nova_platform.py"]
    package = out / "package"
    result = json.loads(base.command(out, "game", *driver, "build", "--kit-pin", inputs["kit"],
                        "--language", "managed", "--profile", "development", "--project", game,
                        "--base", content, "--base-pin", inputs["content"]["p"]["delivery"],
                        "--dotnet", args.dotnet, "--out", package, "--jobs", "4"))
    base.command(out, "verify", *driver, "verify", "--package", package, "--pin", result["receipt"])
    receipt = read(package / "receipt.json")
    require(receipt["content"] == inputs["content"] and receipt["runtime"] == report["runtime"],
            "content or runtime changed")
    app = shutil.copytree(package / "app", out / "install")
    base.check_deployment(app, receipt)
    return receipt


class Probe(boot.Run):
    def __init__(self, args, log, errors, receipt):
        super().__init__(args.out, log, errors)
        self.app = self.install
        self.install = self.app / "rules"
        self.receipt, self.dotnet = receipt, args.dotnet
        self.runs = []
        for path in (Path(__file__).resolve(), PROBE / "Game.cs", Path(base.__file__), Path(win.__file__)):
            self.inputs[path.relative_to(ROOT).as_posix()] = digest(path)
        self.record("game", baseline=args.pin, receipt=digest(self.out / "package/receipt.json"),
                    build=receipt["buildId"], runtime=receipt["runtime"], content=receipt["content"])

    def freeze(self, issuer):
        public = base64.b64decode(issuer.stdout.readline().strip(), validate=True)
        self.target, self.runtime = issuer.stdout.readline().split()
        require(self.target == "win-x64" and self.runtime == self.receipt["runtime"]["version"],
                "issuer/runtime mismatch")
        self.project("Binding", "IRule.cs")
        host = self.project("Host", "VerifiedPackage.cs")
        self.stage(boot.SOURCE / "Recovery/ActivationStore.cs", host / "ActivationStore.cs")
        self.stage(PROBE / "Rewards.cs", host / "Rewards.cs")
        (host / "publisher.spki").write_bytes(public)
        shutil.copytree(self.compile(host), self.install)
        files = {k: v for k, v in self.receipt["files"].items() if not k.startswith("dotnet/")}
        base.save(self.install / "scores.json", dict(points=boot.POINTS, files=files))
        self.issue(issuer, "A", self.install / "baseline")
        self.frozen = snapshot(self.app)
        base.save(self.out / "installed.json", self.frozen)
        self.record("sealed", install=digest(self.out / "installed.json"), bytes=size(self.app))

    def updates(self, issuer):
        require(not (self.build / "B").exists(), "B existed before sealing the game")
        self.downloads = self.out / "downloads"
        self.b, self.retry = self.downloads / "B", self.downloads / "B2"
        fields = self.issue(issuer, "B", self.b)
        shutil.copytree(self.b, self.retry)
        boot.seal(issuer, self.retry, fields | {"version": "B2"})
        self.manifests = {p.name: digest(p / "manifest.json") for p in (self.b, self.retry)}
        self.record("reissued", digests=snapshot(self.retry), updateBytes=size(self.b))
        # A controlled same-name, same-identity assembly reachable by the default loader.
        project = self.project("Eligibility", parent="developer")
        self.stage(PROBE / "Rewards.cs", project / "Rewards.cs")
        self.control = self.compile(project, "-p:DefineConstants=SEARCH_CONTROL") / "Eligibility.dll"
        require(digest(self.control) != fields["eligibility"], "ineffective control")
        self.record("control", path=str(self.control), sha256=digest(self.control))
        require(snapshot(self.app) == self.frozen, "client changed while building B")
        base.save(self.out / "inputs.json", self.inputs)

    def publish(self, state, package, error=None):
        child = subprocess.run([self.dotnet, self.install / "Host.dll", state, package],
                               env=self.env, cwd=self.out, capture_output=True, text=True, timeout=30)
        self.record("stage", state=state.name, package=package.name, status=child.returncode,
                    output=child.stdout.strip(), error=child.stderr.strip())
        require(child.returncode == int(error is not None) and child.stderr.strip() == (error or "")
                and child.stdout.strip() == ("" if error else digest(package / "manifest.json")),
                f"staging {package}: {child.stdout} {child.stderr}")

    def play(self, state, name, version, *, reason=None, staging=False, interrupted=False, control=False):
        require(snapshot(self.app) == self.frozen, "installed files changed before launch")
        log = self.out / (name + ".log")
        game = self.out / (name + ".jsonl")
        journal = state / "selection.json"
        before = read(journal) if journal.exists() else {}
        self.record("start", name=name, state=state.name, before=before)
        env = dict(self.env, RFPORT_LOG=str(game), RFPORT_STATE=str(state))
        env.pop("RFPORT_CONTROL", None)
        if control:
            env.update(RFPORT_CONTROL=str(self.control), PATH=str(self.control.parent) + os.pathsep + env["PATH"])
        stage = (lambda: self.publish(state, self.b)) if staging else None
        process = launch(self.app, log, env, stage, interrupted)
        after = read(journal) if journal.exists() else {}
        decisions = [json.loads(line) for line in game.read_bytes().splitlines()]
        text = log.read_text(encoding="utf-8")
        host = win.parse(text)
        self.record("exit", name=name, **process, after=after, decisions=decisions,
                    log=digest(log), game=digest(game))
        if interrupted:
            require(process["exit"] == 19 and after["Attempt"] and after["Current"] is None,
                    "candidate not interrupted before confirmation")
        else:
            if host.get("UNAVAILABLE"):
                check_private_exit(host, process["exit"])
            else:
                win.validate(text, process["exit"], process["pid"], self.receipt, ["Right"])
            require(not after.get("Attempt"), "unexpected unfinished attempt")
        if staging:
            require(after["Pending"]["Manifest"] == digest(self.b / "manifest.json")
                    and after["Current"] is None, "lost staged update")
        elif not interrupted:
            require(not after.get("Pending"), "candidate not resolved")
            expected = self.manifests.get(version)
            require((after.get("Current") or {}).get("Manifest") == expected, "wrong confirmed slot")
        actual = self.digests["A" if version == "A" else "B"]
        check_frames(host, decisions, process["pid"], self.receipt, version, actual, reason,
                     control=control, pending=bool(before.get("Pending") and not reason), interrupted=interrupted)
        require(snapshot(self.app) == self.frozen, "installed files changed during play")
        samples = [int(item["tickNs"]) for item in host.get("SAMPLE", [])]
        first_view = host.get("PRESENT", [None])[0]
        self.runs.append(dict(name=name, **process, first=decisions[0], samples=len(samples),
                              openNs=int(host["START"][0]["openNs"]),
                              firstUpdateNs=decisions[0]["timeNs"],
                              presentation="observed" if first_view else "unavailable",
                              firstPresentNs=int(first_view["doneNs"]) if first_view else None,
                              unavailable=len(host.get("UNAVAILABLE", [])),
                              peakRss=max(int(row["peakRss"]) for row in host["MEMORY"]),
                              maxTickNs=max(samples, default=None)))

    def cases(self):
        normal = self.out / "normal"
        self.play(normal, "whileA", "A", staging=True)
        self.play(normal, "coldB", "B")
        # No publisher process or original download path remains during this launch.
        offline = self.out / "unmounted"
        self.downloads.rename(offline)
        try:
            require(not self.downloads.exists(), "publication source available")
            self.play(normal, "offlineB", "B")
        finally:
            offline.rename(self.downloads)
        for name, state, reason in (("pending", self.out / "missing", "candidate_changed"),
                                    ("confirmed", normal, "confirmed_changed")):
            if name == "pending":
                self.publish(state, self.b)
            slot = read(state / "selection.json")["Pending" if name == "pending" else "Current"]
            dependency = state / uuid.UUID(slot["DirectoryId"]).hex / "Eligibility.dll"
            require(digest(dependency) == digest(self.b / dependency.name), "wrong fault target")
            dependency.rename(self.out / f"{name}-removed.dll")
            self.play(state, name + "Missing", "A", reason=reason, control=True)
            self.repair(state, name)
        killed = self.out / "interrupted"
        self.publish(killed, self.b)
        self.play(killed, "killedB", "B", interrupted=True)
        self.play(killed, "restoredA", "A", reason="unconfirmed")
        self.repair(killed, "interrupted")

    def repair(self, state, name):
        self.publish(state, self.b, "quarantined")
        self.publish(state, self.retry)
        self.play(state, name + "Retry", "B2", control=True)


def check_private_exit(host, status):
    """The unmodified D3D12 host reports occlusion on inactive desktops. Require real submitted ticks."""
    stop, = host["STOP"]
    require(status == 0 and not {"ERROR", "LOAD", "PRESENT", "SAMPLE"} & host.keys()
            and all(stop[k] == "1" for k in ("ok", "vm", "released", "closed"))
            and all(stop[k] == "0" for k in ("open", "run", "stop", "dropped", "samples", "sourceReferences"))
            and stop["inputs"] == stop["receipts"] == "2", "bad private desktop shutdown")
    require(len(host["UNAVAILABLE"]) == int(stop["frames"]), "missing submitted frames")
    require([(e["action"], e["code"], e["status"], e["serial"]) for e in host["INPUT"]]
            == [("press", "2", "0", "1"), ("release", "2", "0", "2")], "wrong key delivery")


def check_frames(host, decisions, pid, receipt, version, module, reason, *, control, pending, interrupted):
    """Compare the executed entry, actual four decisions and center pixel against independent expectations."""
    expected = boot.EXPECTED["A" if version == "A" else "B"]
    start, = host["START"]
    require(start["pid"] == str(pid) and start["mode"] == "managed" and start["vm"] == "1"
            and start["backend"] == "d3d12" and start["build"] == receipt["buildId"]
            and start["languageBuild"] == receipt["languageBuildId"], "incorrect CoreCLR client")
    require(len(decisions) == (1 if interrupted else 2), "unexpected rule call count")
    hidden = host.get("UNAVAILABLE", [])
    if hidden:
        require(not host.get("PRESENT") and all(row == dict(frame=str(i), submitted="1", status="3")
                for i, row in enumerate(hidden, 1)), "incomplete submission on private desktop")
    frames = {int(row["frame"]): row for row in hidden or host["PRESENT"]}
    require(decisions[0]["frame"] == min(frames) == 1, "wrong first business frame")
    first = decisions[0]
    for i, row in enumerate(decisions):
        view = frames[row["frame"]]
        require(row["pid"] == pid and row["version"] == version and row["module"] == module
                and row["runtime"] == receipt["runtime"]["version"] and row["entry"] == "Business.Reward"
                and row["reason"] == reason and row["points"] == boot.POINTS and row["allowed"] == expected
                and all(type(value) is bool for value in row["allowed"]), "wrong rule execution")
        require(row["ruleId"] and bool(row["control"]) == control and bool(row["helperId"]) == (version != "A")
                and (not control or row["control"] != row["helperId"]), "developer assembly used")
        require(all(row[k] == first[k] for k in ("ruleId", "helperId", "control", "attempt", "generation"))
                and bool(row["attempt"]) == pending and row["confirmed"] is (pending and i == 1),
                "attempt or confirmation mismatch")
        if i:
            require(row["frame"] > first["frame"] and row["timeNs"] > first["timeNs"]
                    and host["RECEIPT"] == [dict(serial=str(n), frame=str(row["frame"]), result="game",
                        id=start["id"], runtimeGeneration=start["runtimeGeneration"]) for n in (1, 2)],
                    "refresh did not reach this instance and frame")
        if hidden:
            continue
        require(int(view["nowNs"]) == row["timeNs"] and int(view["records"]) == 5
                and view["revision"] == receipt["content"]["p"]["contentRevision"]
                and view["build"] == receipt["content"]["p"]["buildId"]
                and view["id"] == start["id"] and view["runtimeGeneration"] == start["runtimeGeneration"]
                and int(view["present"]) > 0 and int(view["submission"]) > 0
                and int(view["edges"]) == i * 2, "wrong frame or content")
        color = tuple(int(view[channel]) for channel in "rgba")
        require(color == ((0, 255, 0, 255) if expected[1] else (255, 0, 0, 255)), "incorrect center pixel")


def drive(user, desktop, child, wait, kill, log, stage, interrupt):
    callback = c.WINFUNCTYPE(w.BOOL, w.HWND, w.LPARAM)
    enumerate_windows = win.bind(user, "EnumDesktopWindows", w.BOOL, w.HANDLE, callback, w.LPARAM)
    owner = win.bind(user, "GetWindowThreadProcessId", w.DWORD, w.HWND, c.POINTER(w.DWORD))
    name = win.bind(user, "GetClassNameW", c.c_int, w.HWND, w.LPWSTR, c.c_int)
    post = win.bind(user, "PostMessageW", w.BOOL, w.HWND, w.UINT, w.WPARAM, w.LPARAM)
    targets = []

    @callback
    def find(hwnd, _):
        pid = w.DWORD()
        cls = c.create_unicode_buffer(128)
        owner(hwnd, c.byref(pid))
        if pid.value == child.pid and name(hwnd, cls, len(cls)) and cls.value == "NovaLibraryD3D12":
            targets.append(hwnd)
        return True

    def send(message, key=0, data=0):
        pid = w.DWORD()
        owner(targets[0], c.byref(pid))
        require(pid.value == child.pid, "game window no longer belongs to child")
        win.checked(post(targets[0], message, key, data))

    step = "start"
    limit = time.monotonic() + 90
    while wait(child.handle, 15) == 258:
        require(time.monotonic() < limit, f"timeout at {step}: {log}")
        rows = win.parse(log.read_text("utf-8").rpartition("\n")[0])
        if not rows.get("FOCUS"):
            continue
        if not targets:
            win.checked(enumerate_windows(desktop, find, 0))
            if not targets:
                continue
            require(len(targets) == 1, "ambiguous private game window")
        focus = rows["FOCUS"][-1]
        if step == "start":
            send(0x0006, 1)  # WM_ACTIVATE inside our private desktop
            step = "first"
        elif step == "first" and (rows.get("PRESENT") or rows.get("UNAVAILABLE")):
            if interrupt:
                win.checked(kill(child.handle, 19))
                return
            if stage:
                send(0x0112, 0xf020)  # SC_MINIMIZE
                step = "suspend"
            else:
                step = "refresh"
        elif step == "suspend" and focus["minimized"] == focus["suspended"] == "1":
            stage()
            send(0x0112, 0xf120)  # SC_RESTORE
            send(0x0006, 1)
            step = "refresh"
        elif step == "refresh" and focus["focused"] == "1" and focus["minimized"] == "0":
            send(0x0100, 0x27, 1)  # Right down/up, sent only to this game's HWND
            send(0x0101, 0x27, 0xc0000001)
            step = "delivery"
        elif step == "delivery" and len(rows.get("RECEIPT", [])) == 2:
            if rows.get("UNAVAILABLE") or rows["RECEIPT"][-1]["frame"] == rows["PRESENT"][-1]["frame"]:
                send(0x0010)  # WM_CLOSE
                return
    raise RuntimeError(f"game exited early at {step}: {log}")


def launch(app, log, env, stage, interrupt):
    """Create one private desktop per PID. Never switch desktops or inject global input."""
    import msvcrt
    user, kernel = (c.WinDLL(name, use_last_error=True) for name in ("user32", "kernel32"))
    create_desktop = win.bind(user, "CreateDesktopW", w.HANDLE, w.LPCWSTR, w.LPCWSTR, c.c_void_p,
                              w.DWORD, w.DWORD, c.c_void_p)
    close_desktop = win.bind(user, "CloseDesktop", w.BOOL, w.HANDLE)
    create = win.bind(kernel, "CreateProcessW", w.BOOL, w.LPCWSTR, w.LPWSTR, c.c_void_p, c.c_void_p,
                      w.BOOL, w.DWORD, c.c_void_p, w.LPCWSTR, c.POINTER(win.Startup), c.POINTER(win.Process))
    wait = win.bind(kernel, "WaitForSingleObject", w.DWORD, w.HANDLE, w.DWORD)
    kill = win.bind(kernel, "TerminateProcess", w.BOOL, w.HANDLE, w.UINT)
    close = win.bind(kernel, "CloseHandle", w.BOOL, w.HANDLE)
    status = win.bind(kernel, "GetExitCodeProcess", w.BOOL, w.HANDLE, c.POINTER(w.DWORD))
    name = "NovaRFPort" + uuid.uuid4().hex
    exe = str(app / "NovaGame.exe")
    block = c.create_unicode_buffer("\0".join(f"{k}={env[k]}" for k in sorted(env)) + "\0")
    child, code = win.Process(), w.DWORD()
    desktop = win.checked(create_desktop(name, None, None, 0, 0xff, None))
    try:
        with open(os.devnull, "rb") as stdin, log.open("xb") as stdout:
            handles = [msvcrt.get_osfhandle(f.fileno()) for f in (stdin, stdout)]
            for handle in handles:
                os.set_handle_inheritable(handle, True)
            startup = win.Startup(cb=c.sizeof(win.Startup), desktop=name, flags=0x101, show=4,
                                  stdin=handles[0], stdout=handles[1], stderr=handles[1])
            started = time.perf_counter_ns()
            win.checked(create(exe, c.create_unicode_buffer(f'"{exe}"'), None, None, True, 0x08000400,
                               block, str(app), c.byref(startup), c.byref(child)))
            win.checked(close(child.thread))
            drive(user, desktop, child, wait, kill, log, stage, interrupt)
            require(wait(child.handle, 10000) == 0, "game did not exit")
            win.checked(status(child.handle, c.byref(code)))
            return dict(pid=child.pid, exit=code.value, wallNs=time.perf_counter_ns() - started, desktop=name)
    finally:
        if child.handle:
            if wait(child.handle, 0) == 258:
                kill(child.handle, 1)
                wait(child.handle, 5000)
            close(child.handle)
        win.checked(close_desktop(desktop))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--baseline", type=Path, required=True)
    parser.add_argument("--pin", required=True, help="trusted RFBASE-01 report.json SHA-256")
    parser.add_argument("--dotnet", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--build-only", action="store_true")
    args = parser.parse_args()
    args.out, args.baseline = args.out.resolve(), args.baseline.resolve(strict=True)
    args.dotnet = args.dotnet.resolve(strict=True)
    if sys.platform != "win32" or sys.maxsize < 2**32:
        parser.error("requires Windows x64")
    if args.out.is_relative_to(ROOT) or args.out.is_relative_to(args.baseline) or args.out.exists():
        parser.error("use a new directory outside the repository and baseline")
    out = args.out
    out.mkdir(parents=True)
    receipt = client(args)
    with (out / "build.log").open("w", encoding="utf-8") as log, (out / "build.err").open("w") as errors:
        probe = Probe(args, log, errors, receipt)
        publisher = probe.prepare()
        with boot.pipe([args.dotnet, publisher.with_suffix(".dll")], out, probe.env, errors, 600) as issuer:
            probe.freeze(issuer)
            probe.updates(issuer)
        if not args.build_only:
            probe.cases()
        for file, pin in probe.inputs.items():
            require(digest(ROOT / file) == pin, f"source changed: {file}")
        result = dict(task="RFPORT-01", status="build-only" if args.build_only else "business-passed",
                      build=receipt["buildId"], runtime=receipt["runtime"], content=receipt["content"],
                      inputs=digest(out / "inputs.json"), installation=digest(out / "installed.json"),
                      events=digest(out / "events.jsonl"), modules=probe.digests, runs=probe.runs,
                      bytes=size(probe.app), updateBytes=size(probe.b), channel="not-tested")
        base.save(out / "result.json", result)
        print(result["status"], len(probe.runs), out / "result.json", digest(out / "result.json"))


if __name__ == "__main__":
    main()
