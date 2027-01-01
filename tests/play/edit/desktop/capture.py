"""Run a prepared desktop test in an exclusive, unobscured Windows session."""
from __future__ import annotations

import argparse
import ctypes as c
from ctypes import wintypes as w
import json
import os
from pathlib import Path
import re
import subprocess
import sys
from time import monotonic, perf_counter_ns, sleep


HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
sys.path.insert(0, str(HERE.parents[1] / "acceptance"))
from desktop import Window, _Desktop, _ok
from prepare import PYTHON, digest, inventory, require, save


SIZES = {"Starfall": (960, 540), "Starport": (432, 720)}
PINNED = ("Nova.Language", "Nova.Scene", "Game.Types", "Nova.Assets", "Nova.SceneAssets", "Game.Factory")


class Live(Window):
    """Use the S1 visibility, foreground and HWND checks on this test-owned child."""

    def __init__(self, args, model, live):
        self.work = args.out
        self.size = SIZES[model["game"]]
        self.root = args.build
        self.profile = live["profile"]
        self._trace = {"steps": [], "game": model["game"], "profile": self.profile,
                       "buildPin": args.build_pin, "sessionPin": args.pin, "size": self.size}
        exe = args.dotnet.resolve(strict=True)
        self.cmd = [exe, self.root / self.profile / "Live.dll", args.out / "input.json"]
        self.seq = 0
        parameters = dict(model["config"], art=str(self.root / "art"), out=str(args.out))
        if self.profile == "pack":
            parameters.update(directory=str(args.session / "delivery"), contentPin=live["contentRevision"],
                              buildId=live["buildId"])
        else:
            parameters.update(directory=str(args.session / "project"))
        save(args.out / "input.json", parameters)

    def _reply(self):
        line = self._child.stdout.readline()
        require(line, "child closed unexpectedly; see output and stderr")
        with (self.work / "replies.jsonl").open("ab") as log:
            log.write(line)
        data = json.loads(line)
        require(data["ok"], str(data))
        return data

    def __enter__(self):
        self._api = _Desktop()
        self.awareness = _ok(self._api.awareness(-4))
        self._child = None
        self._stderr = (self.work / "window.log").open("xb")
        try:
            before = self._api.foreground(), self._api.input_stamp()
            self._child = subprocess.Popen(self.cmd, cwd=self.work, stdout=subprocess.PIPE, stdin=subprocess.PIPE,
                                           stderr=self._stderr, env=dict(os.environ, DOTNET_ROOT=str(self.cmd[0].parent),
                                           DOTNET_MULTILEVEL_LOOKUP="0", DOTNET_NOLOGO="1"))
            launch = self._reply()
            self.hwnd, self.pid = launch["hwnd"], launch["pid"]
            require((launch["width"], launch["height"]) == self.size and self.pid == self._child.pid and
                    self._api.owned(self.hwnd, self.pid), "unexpected application")
            setup = dict(launch, foregroundSeen=False, activations=[])
            self._trace["start"] = setup
            start = monotonic()
            while self._api.foreground() != self.hwnd:
                self._alive()
                if monotonic() - start > 0.35 and not setup["activations"] and "inhibit" not in setup:
                    self._request_foreground("startup", before, setup)
                require(monotonic() - start < 4, "foreground unavailable")
                sleep(0.03)
            setup["foregroundSeen"] = True
            self._focused()
            initial, actual = self._api.geometry(self.hwnd)
            require(actual == self.size, "viewport mismatch")
            area = w.RECT()
            _ok(self._api.area(0x30, 0, c.byref(area), 0))  # SPI_GETWORKAREA
            self._origin = self._api.placement(self.hwnd, area, self.size)
            if self._origin != initial:
                # Own borderless child only. Retain size, Z order and activation.
                self._focused()
                _ok(self._api.move(self.hwnd, None, *self._origin, 0, 0, 0x0015))
                require(self._api.flush() == 0, "DwmFlush failed")
            self._ready()
            self._api.unobscured(self.hwnd, self._origin, self.size)
            setup["origin"] = self._origin
            return self
        except BaseException:
            self.__exit__(*sys.exc_info())
            raise

    def frame(self, name, elapsed=0, *, reload=False, mouse=None):
        self._ready()
        self._api.unobscured(self.hwnd, self._origin, self.size)
        if mouse:
            direction, x, y = mouse
            require(direction in ("down", "up") and 0 <= x < self.size[0] and 0 <= y < self.size[1],
                    "mouse outside")
            with self._step(direction, x=x, y=y):
                self._send(0x201 if direction == "down" else 0x202, int(direction == "down"), x | (y << 16))
        self.seq += 1
        message = dict(number=self.seq, elapsed=elapsed, reload=reload)
        self._child.stdin.write(json.dumps(message).encode() + b"\n")
        self._child.stdin.flush()
        result = self._reply()
        require(result["step"] == message, "unexpected reply")
        edges = result["edges"]
        if mouse:
            edge, = edges
            require((edge["kind"], edge["code"], edge["x"], edge["y"], edge["hasPosition"], edge["injected"])
                    == (2 if direction == "down" else 3, 1, x, y, True, False), "window input mismatch")
        else:
            require(not edges, "external input")
        screen = self.capture(name)
        raw = self.work / f"{self.seq:03}.rgba"
        require(raw.name == result["filename"] and digest(raw) == result["sha256"], "readback changed")
        state = dict(name=name, observed=perf_counter_ns(), file=screen.name, screen=digest(screen),
                     mouse=mouse, **result)
        self._trace.setdefault("frames", []).append(state)
        return state

    def __exit__(self, kind, error, traceback):
        success = False
        try:
            if self._child:
                try:
                    if self._child.poll() is None:
                        self._child.stdin.write(b"stop\n")
                        self._child.stdin.close()
                        if not error:
                            success = self._reply().get("closed") is True
                except (BrokenPipeError, OSError):
                    if not error:
                        raise
                finally:
                    try:
                        self._trace["exit"] = self._child.wait(timeout=12)
                        if error:
                            self._trace["error"] = str(error)
                            # A loss of focus during capture can race the child reporting
                            # its own stop reason. Preserve that last reply as well.
                            tail = self._child.stdout.read()
                            if tail:
                                (self.work / "stop.log").write_bytes(tail)
                    except subprocess.TimeoutExpired:
                        self._child.terminate()
                        self._child.wait(timeout=8)
                        raise
                    finally:
                        self._child.stdout.close()
                if not error:
                    require(success and self._trace["exit"] == 0, "incomplete shutdown")
        finally:
            self._stderr.close()
            self._api.awareness(self.awareness)
            self._trace["closed"] = success
            save(self.work / "observed.json", self._trace)


class Changes:
    """Only the two copies in this test. Preserve the exact UTF-8 request for each approval."""

    def __init__(self, args):
        self.project = args.session / "project"
        self.log = args.out / "edits"
        self.log.mkdir()
        self.cli = (*PYTHON, args.kit / "nova.py", "--install-pin", args.kit_pin)
        self.number = 0

    def edit(self, request, *, reject=None):
        self.number += 1
        prefix = self.log / f"{self.number:02}"
        data = json.dumps(request, ensure_ascii=False, separators=(",", ":")).encode()
        prefix.with_suffix(".json").write_bytes(data)

        def call(action, *more):
            step = subprocess.run([*self.cli, action, "--project", self.project, "--request", "-", *more],
                                  input=data, capture_output=True, timeout=40)
            prefix.with_suffix("." + action + ".json").write_bytes(step.stdout)
            result = json.loads(step.stdout)
            require((step.returncode, result["ok"]) in ((0, True), (2, False)), "bad edit response")
            return result

        initial = inventory(self.project)
        plan = call("plan")
        require(initial == inventory(self.project), "plan wrote source")
        if reject:
            require(not plan["ok"] and plan["error"]["code"] == reject, str(plan))
            return
        require(plan["ok"], str(plan))
        result = call("commit", "--approve", plan["plan"]["digest"], "--if-snapshot", plan["snapshot"])
        require(result["ok"] and result["committed"] and result["undo"] == plan["undo"], str(result))
        return result


def flight(window, change):
    def pair(label, reload=True):
        window.frame(label + "-zero", reload=reload)
        return window.frame(label + "-half", 500_000_000)

    if not change:
        pair("final", False)
        return
    scene = "c211000000000001"
    address = dict(rootGuid=scene, placements=["18"], node="9", component="11",
                   typeGuid="f211000000000001", stableId="1", field="speed")

    def speed(old, value=None, **options):
        request = dict(op="restore" if value is None else "set", address=address,
                       expected=dict(effective=old, overrideExists=old != 40))
        if value is not None:
            request["value"] = value
        return change.edit(request, **options)

    pair("start", False)
    change.edit(dict(op="add", scene=scene, prefab="ship"))
    pair("add")
    speed(40, 80)
    before = pair("fast")
    speed(80, -1, reject="field_out_of_range")
    # Simulate a manual invalid save in the disposable copy, distinct from
    # the rejected CLI request. Never overwrite concurrent changes.
    scene_file = change.project / "Assets/hangar.json"
    source = scene_file.read_bytes()
    match, = re.finditer(rb'"value"\s*:\s*(80)\b', source)
    invalid = source[:match.start(1)] + b"-1" + source[match.end(1):]
    (window.work / "negative.json").write_bytes(invalid)
    require(scene_file.read_bytes() == source, "scene changed")
    scene_file.write_bytes(invalid)
    try:
        bad = window.frame("bad", reload=True)
        require(bad["rejected"] and before["view"] == bad["view"] and before["sha256"] == bad["sha256"],
                "invalid reload lost last scene")
    finally:
        require(scene_file.read_bytes() == invalid, "concurrent edit; inspect negative fixture")
        scene_file.write_bytes(source)
    fixed = speed(80, 60)
    pair("fixed")
    change.edit(fixed["undo"])
    pair("undo")
    speed(80, 60)
    pair("again")
    change.edit(dict(op="reorder", scene=scene, order=["18", "16", "17"]))
    pair("ordered")
    speed(60)
    pair("restore")
    speed(40, 80)
    pair("final")


def port(window, change):
    def tap(label, x):
        window.frame(label + "-down", mouse=("down", x, 612))
        return window.frame(label + "-up", mouse=("up", x, 612))

    window.frame("initial")
    tap("english-miss", 404)
    tap("language", 108)
    if change:
        tap("before", 404)
        binding = dict(scene="c222000000000001", prefab="launch", prefab_guid="c222000000000002",
                       node="9", component="11", type_guid="f222000000000001",
                       selector="state", selector_id="2", field="width", field_id="1")
        spec = dict(binding=binding, state=1, expected=dict(effective=378, overrideExists=False))
        request = dict(op="set", value=420, **spec)
        change.edit(request, reject="shared_state")
        change.edit(dict(op="split", **spec))
        window.frame("split", reload=True)
        tap("split-test", 404)
        wide = change.edit(request)
        window.frame("wide", reload=True)
        change.edit(wide["undo"])
        window.frame("undo", reload=True)
        tap("undone", 404)
        change.edit(request)
    window.frame("final", reload=bool(change))
    tap("edge", 408)
    tap("launch", 404)
    for i in range(1, 5):
        window.frame(f"rising-{i}", 125_000_000)
    tap("air-language", 108)
    tap("land", 324)
    for i in range(1, 5):
        window.frame(f"falling-{i}", 125_000_000)
    tap("english-again", 404)
    tap("chinese-again", 108)


def pinned(path, pin):
    require(digest(path) == pin, "changed " + path.name)
    return json.loads(path.read_bytes())


def disjoint(*roots):
    for i, path in enumerate(roots):
        for other in roots[i+1:]:
            require(not (path.is_relative_to(other) or other.is_relative_to(path)), "overlapping inputs")


def snapshot(args, initial):
    model = pinned(args.build / "build.json", args.build_pin)
    live = pinned(args.session / "session.json", args.pin)
    profile = live["profile"]
    require(model["game"] in SIZES and live["namespace"] == model["game"].lower() and
            live["schema"] == "nova.scene.client.v1" and profile in ("preview", "pack"), "profile")
    require(live["installPin"] == args.kit_pin and live["digest"] == model[profile]["digest"], "type pin")
    require(inventory(args.build / "art") == model["art"] and
            inventory(args.build / profile) == model[profile]["files"], "unexpected binaries")
    client = inventory(args.session / "client")
    require(client == live["files"]["client"], "unexpected client")
    for name in PINNED:
        key = name + ".dll"
        require(client[key] == model[profile]["files"][key], "incompatible " + key)
    if profile == "pack":
        require(not args.allow_test_edits and not args.final_pin and not (args.session / "project").exists() and
                live["buildId"] == client["Game.Factory.dll"] and
                inventory(args.session / "delivery") == live["files"]["delivery"], "invalid pack")
    else:
        require(bool(args.allow_test_edits) != bool(args.final_pin) and args.baseline and
                live["buildPin"] == model[profile]["assemblyPin"], "select either editing or a pinned cold read")
        info = pinned(args.baseline / "build.json", live["buildPin"])
        project = args.session / "project"
        require(inventory(project / "Types") == live["files"]["code"] and
                digest(project / "types.json") == live["digest"], "code changed")
        if args.final_pin:
            source_run = pinned(args.final / "capture.json", args.final_pin)
            require(source_run["profile"] == "preview" and source_run["buildPin"] == args.build_pin and
                    source_run["sessionPin"] == args.pin, "unrelated preview")
            state = pinned(args.final / "after.json", source_run["files"]["after.json"])
            require(inventory(args.session) == state, "expected exactly the edited copy")
        elif initial:
            require(set(q.name for q in args.session.iterdir()) == {"client", "project", "session.json"},
                    "session not fresh")
            require(inventory(project) == {k[8:]: v for k, v in info["files"].items() if k.startswith("project/")},
                    "expected a fresh disposable copy")
            for path in [project, *project.rglob("*")]:
                stat = path.lstat()
                require(not getattr(stat, "st_file_attributes", 0) & 1024 and
                        (path.is_dir() or stat.st_nlink == 1), "linked source")
    return model, live


def run(args):
    require(os.name == "nt", "Windows required")
    roots = [HERE.parents[3], args.session, args.kit, args.build, args.out]
    if args.baseline:
        roots.append(args.baseline)
    require(bool(args.final) == bool(args.final_pin), "supply the previous run and its pin together")
    if args.final:
        roots.append(args.final)
    disjoint(*roots)
    require(not args.out.exists(), "use a new external directory")
    model, live = snapshot(args, True)
    doctor = json.loads(subprocess.check_output(
        [*PYTHON, args.kit / "nova.py", "--install-pin", args.kit_pin, "doctor"], timeout=60))
    require(doctor["ok"] and doctor["projectPin"] == model["sdkPin"], "SDK mismatch")
    args.out.mkdir(parents=True)
    save(args.out / "before.json", inventory(args.session))
    change = Changes(args) if args.allow_test_edits else None
    with Live(args, model, live) as window:
        (flight if model["game"] == "Starfall" else port)(window, change)
    require(snapshot(args, False) == (model, live), "changed inputs")
    save(args.out / "after.json", inventory(args.session))
    result = dict(game=model["game"], profile=live["profile"], buildPin=args.build_pin,
                  sessionPin=args.pin, kitPin=args.kit_pin, frames=window.seq, files=inventory(args.out))
    if args.final:
        result["coldFrom"] = args.final_pin
    save(args.out / "capture.json", result)
    return dict(ok=True, game=model["game"], profile=live["profile"],
                frames=window.seq, pin=digest(args.out / "capture.json"))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    for name in ("build", "kit", "session", "dotnet", "out", "baseline"):
        parser.add_argument("--" + name, required=name != "baseline", type=lambda raw: Path(raw).resolve())
    for name in ("build-pin", "kit-pin", "pin"):
        parser.add_argument("--" + name, required=True)
    parser.add_argument("--final", type=lambda raw: Path(raw).resolve(), help="reopen the edited preview read-only")
    parser.add_argument("--final-pin", help="the original capture.json digest")
    parser.add_argument("--allow-test-edits", action="store_true",
                        help="allow the scripted modifications on a fresh test copy")
    print(json.dumps(run(parser.parse_args())))
