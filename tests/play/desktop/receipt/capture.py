"""Record the shipped receive.py workflow, using only the player window for input and frames."""
import ctypes as c
from ctypes import wintypes as w
from datetime import datetime, timezone
from io import BytesIO
import json
from pathlib import Path
import subprocess
import sys
from time import monotonic, perf_counter, sleep
from zipfile import ZipFile

from receipt import (FOCUS_WAIT, HOLD, PIN, PLAY, TOOLS, VICTORY, WAVE, digest, frame_wait,
                     inventory, parse, read, require, save)

sys.path.insert(0, str(PLAY / "acceptance"))
from desktop import _Desktop, _bind, _environment, _ok, _ppm


def now():
    return datetime.now(timezone.utc).isoformat()


def put(path, raw):
    with path.open("xb") as f:
        f.write(raw)


class Session:
    def __init__(self, release, game, out, dotnet):
        self.release, self.game, self.dotnet = release, game, dotnet
        self.area = out / game
        self.record = out / "evidence" / game
        self.tools = self.area / TOOLS
        self.work = self.area / (game + "-01")
        self.app = self.work / game
        self.exe = self.app / (game + ".exe")
        self.store = self.work / "local/Nova" / game.lower() / "pack/business"
        self.source = self.area / (game + "-B.zip")
        self.manifest = release.pins["manifestPins"][game]

    def cli(self, label, action, *options, error=None):
        cmd = [sys.executable, "-I", "-B", "-S", "-X", "utf8", r".\receive.py", action,
               "--workspace", "..\\" + self.work.name, "--game", self.game,
               "--receipt-pin", self.release.pins["receiptPin"], "--dotnet", str(self.dotnet), *options]
        env = _environment(self.record / "temp")
        env.update(DOTNET_NOLOGO="1", DOTNET_CLI_TELEMETRY_OPTOUT="1")
        start = now()
        process = subprocess.run(cmd, cwd=self.tools, env=env, capture_output=True, timeout=190,
                                 creationflags=subprocess.CREATE_NO_WINDOW)
        expected = 2 if error else 0
        cmd[0], cmd[15] = "python", "dotnet.exe"
        save(self.record / (label + ".json"), dict(start=start, end=now(), argv=cmd, cwd=TOOLS,
             stdout=process.stdout.decode("utf8", "replace"), stderr=process.stderr.decode("utf8", "replace"),
             exit=process.returncode, expectedExit=expected))
        require(process.returncode == expected and not process.stderr, f"{self.game} {label}: see CLI log")
        row = parse(process.stdout)
        if error:
            require(row["ok"] is False and error in row["error"], label)
        else:
            require(row["ok"] is True and row["game"] == self.game and row["installed"] == "A", label)
        return row

    def install(self):
        self.area.mkdir()
        (self.record / "temp").mkdir(parents=True)
        tools, _ = self.release.tools()
        package, self.files, _ = self.release.original(self.game)
        name = self.game + "-pack-win-x64.zip"
        put(self.area / (TOOLS + ".zip"), tools)
        put(self.area / name, package)
        with ZipFile(BytesIO(tools)) as z:
            z.extractall(self.area)
        save(self.record / "before-install.json", inventory(self.area))
        archive = ("--archive", "..\\" + name)
        self.cli("install", "install", *archive)
        require(not self.store.exists() and not self.source.exists() and inventory(self.app) == self.files,
                "expected clean A")
        save(self.record / "initial.json", dict(game=self.game, originalFiles=self.files,
             initial=sorted(p.name for p in self.area.iterdir()), utc=now()))
        self.cli("repeat-install", "install", *archive, error="workspace already exists")
        self.cli("check-before-stage", "check", "--manifest-pin", self.manifest, error="B has not been staged")
        self.cli("original-recovery", "check")
        require(inventory(self.app) == self.files, "changed A after rejected checks")

    def play(self):
        # The same pinned toolkit is installed in each workspace. Only running() is used in-process.
        sys.path.insert(0, str(self.tools))
        import receive
        require(Path(receive.__file__).read_bytes() == (self.tools / "receive.py").read_bytes(), "helper mismatch")
        self.running = receive.running
        steps = []
        for n in range(3):
            require(not self.source.exists(), "unexpected B archive in recipient area")
            player = Player(self, n)
            try:
                player.open()
                player.capture("start")
                if not n:
                    player.stage()
                if self.game == "Starfall":
                    player.starfall()
                else:
                    player.starport()
                steps.append(player.finish())
            finally:
                player.close()
            if not n:
                moved = self.record / self.source.name
                self.source.rename(moved)
                pin = digest(moved.read_bytes())
                require(not self.source.exists() and pin == self.release.pins["files"]["B/" + moved.name],
                        "failed to withdraw B")
                save(self.record / "withdrawn.json", dict(utc=now(), pin=pin))
            require(inventory(self.app) == self.files, "A installation changed")
        save(self.record / "report.json", dict(baseline=PIN, game=self.game, steps=steps,
             installationUnchanged=True, withdrawnPriorToFirstColdStart=True,
             physicalOfflineVerified=False, independentMachineVerified=False))


class Player:
    def __init__(self, session, phase):
        self.session, self.phase = session, phase
        self.version, self.generation = (("A", 0), ("B", 2), ("B", 3))[phase]
        self.folder = session.record / f"phase{phase}"
        self.folder.mkdir()
        self.hwnd = self.pid = self.start = None
        self.delayed = []
        self.api = _Desktop()
        self.last_input = self.api.input_stamp()
        require(self.last_input is not None, "cannot check desktop input")
        self.previous = self.api.foreground()
        self.dpi = _ok(self.api.awareness(-4))

    def trace(self, action, **details):
        with (self.folder / "steps.jsonl").open("a", encoding="utf8") as f:
            f.write(json.dumps(dict(utc=now(), action=action, **details)) + "\n")

    def active(self):
        return self.session.running(self.pid, self.start, self.session.exe)

    def inspect(self):
        api = self.api
        require(api.owned(self.hwnd, self.pid) and api.visible(self.hwnd) and api.foreground() == self.hwnd
                and api.input_stamp() == self.last_input and api.geometry(self.hwnd) == (self.origin, self.size),
                "interrupted desktop or wrong window")
        api.unobscured(self.hwnd, self.origin, self.size)

    def open(self):
        r, api = self.session, self.api
        wanted = ("--manifest-pin", r.manifest) if self.phase else ()
        launch = r.cli(f"run-{self.phase}", "play", *wanted)
        require(launch["generation"] == self.generation and launch["running"] == self.version, "wrong generation")
        self.pid = launch["pid"]
        self.health, = (raw for f in r.store.glob("health-*.json")
                        if digest(raw := f.read_bytes()) == launch["healthPin"])
        put(self.folder / "health.json", self.health)
        h = parse(self.health)
        self.start = datetime.fromisoformat(h["startUtc"])
        require(h["pid"] == self.pid and h["version"] == self.version and h["generation"] == self.generation
                and self.active(), "wrong process")
        trail = None
        while trail := api.find(None, trail, "Nova.Application.Surface", None):
            if api.owned(trail, self.pid) and api.visible(trail):
                require(self.hwnd is None, "multiple player windows")
                self.hwnd = trail
        require(self.hwnd, "missing player window")
        self.trace("bound", pid=self.pid, hwnd=self.hwnd, health=launch["healthPin"])
        if self.phase:
            require(launch["selected"] == "confirmed"
                    and r.cli(f"check-cold-{self.phase}", "check", *wanted)["selected"] == "confirmed", "cold check")
        self.focus()
        self.origin, self.size = api.geometry(self.hwnd)
        area = w.RECT()
        _ok(api.area(0x30, 0, c.byref(area), 0))
        target = api.placement(self.hwnd, area, self.size)
        if target != self.origin:
            _ok(api.move(self.hwnd, None, *target, 0, 0, 0x15))
            require(api.flush() == 0, "DWM flush")
            self.origin = target
        canvas = (960, 540) if r.game == "Starfall" else (1080, 1800)
        self.scale = canvas[0] // self.size[0]
        require((self.scale == 1 if r.game == "Starfall" else 1 <= self.scale <= 4)
                and tuple(i * self.scale for i in self.size) == canvas, "unsupported player size")
        self.inspect()
        self.trace("ready", size=self.size, origin=self.origin, scale=self.scale)

    def focus(self):
        api, start = self.api, monotonic()
        show = _bind(c.WinDLL("user32", use_last_error=True), "ShowWindowAsync", w.BOOL, w.HWND, c.c_int)
        order = iter([(.1, 5), (.35, 0), (1., 0), (2., 7), (2.3, 9), (2.7, 0), (4., 0), (6., 0)])
        when, mode = next(order)
        while api.foreground() != self.hwnd or api.iconic(self.hwnd):
            require(api.owned(self.hwnd, self.pid) and api.input_stamp() == self.last_input
                    and api.foreground() in (self.previous, self.hwnd, None) and monotonic() - start < 10,
                    "cannot acquire exclusive player foreground")
            if monotonic() - start >= when:
                if mode:
                    show(self.hwnd, mode)
                else:
                    api.activate(self.hwnd)
                when, mode = next(order, (99, 0))
            sleep(.04)
        sleep(FOCUS_WAIT)

    def capture(self, name):
        sleep(0 if name == "won" else frame_wait(name, self.phase))
        self.inspect()
        require(self.api.flush() == 0, "DWM flush")
        stamp, pixels = self.api.pixels(self.origin, self.size)
        self.inspect()
        raw = _ppm(self.size, pixels)
        path = self.folder / (name + ".ppm")
        if name == "start":
            put(path, raw)
        else:
            self.delayed.append((path, raw))
        self.trace("capture", file=path.name, stamp=stamp, pin=digest(raw))

    def tap(self, x, y):
        point = round(x / self.scale), round(y / self.scale)
        pos = point[0] + (point[1] << 16)
        for event, message, flags in (("down", 513, 1), ("up", 514, 0)):
            self.inspect()
            reply = c.c_size_t()
            _ok(self.api.send(self.hwnd, message, flags, pos, 0x23, 2000, c.byref(reply)))
            # Match the perf_counter_ns timestamps recorded by the screen sampler.
            stamp = perf_counter()
            self.trace(event, location=point, logical=[x, y], reply=reply.value, clock=stamp)
            require(reply.value == 0, "unexpected player input reply")
            if event == "down":
                sleep(HOLD)
        return stamp

    def stage(self):
        r = self.session
        require(self.active() and not r.source.exists(), "A not running or B already present")
        data = r.release.archive("B/" + r.source.name)
        put(r.source, data)
        require(r.source.read_bytes() == data, "B transfer")
        self.trace("receive B", pin=digest(data))
        args = ("--manifest-pin", r.manifest, "--candidate", "..\\" + r.source.name)
        check = r.cli("check-B", "check", *args)
        require(check["verifiedCandidate"] == r.manifest and "selected" not in check, "B check")
        staged = r.cli("stage-B", "stage", *args)
        require(staged["verifiedCandidate"] == r.manifest and staged["selected"] == "ready"
                and self.active() and any(f.read_bytes() == self.health for f in r.store.glob("health-*.json")),
                "A changed while staging")
        self.trace("staged", pid=self.pid, ready=r.manifest)

    def starfall(self):
        start = self.tap(480, 490)
        self.capture("flight")
        if self.phase == 1:
            for wave, lane in enumerate("LRLRLRRL"):
                sleep(max(0, start + WAVE * wave - perf_counter()))
                self.tap(336 if lane == "L" else 624, 446)
            sleep(max(0, start + VICTORY - perf_counter()))
            self.capture("won")
            self.tap(757, 366)
            self.capture("denied")
            ledger = self.session.store.parent / "badge/ledger/ledger.json"
            put(self.folder / "ledger.json", ledger.read_bytes())

    def starport(self):
        for name in ("air", "landed", "again"):
            self.tap(810, 1530)
            self.capture(name)
        if self.phase:
            self.tap(270, 1530)
            self.capture("switched")
            self.tap(810, 1530)
            self.capture("released")

    def finish(self):
        path, = self.session.store.glob("*/selection.json")
        data = path.read_bytes()
        put(self.folder / "selection.json", data)
        self.trace("stored", pin=digest(data))
        require(self.active(), "player exited early")
        result = dict(phase=self.phase, version=self.version, pid=self.pid, generation=self.generation,
                      health=digest(self.health), selection=digest(data))
        save(self.folder / "result.json", result)
        return result

    def close(self):
        try:
            if self.hwnd and self.api.owned(self.hwnd, self.pid) and self.active():
                _ok(self.api.post(self.hwnd, 16, 0, 0))
                deadline = monotonic() + 15
                while self.active():
                    require(monotonic() < deadline, "close timed out")
                    sleep(.08)
                self.trace("closed", pid=self.pid)
        finally:
            self.api.awareness(self.dpi)
            for path, raw in self.delayed:
                put(path, raw)
