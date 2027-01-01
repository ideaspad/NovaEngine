"""Zero-argument real-time runs on a reserved desktop. Never talks to a game API."""
from __future__ import annotations

from contextlib import contextmanager
import ctypes as c
from ctypes import wintypes as w
from datetime import datetime, timezone
from hashlib import sha256
import importlib.util
import json
import math
import os
from pathlib import Path
import re
import subprocess
from time import monotonic, sleep


HERE = Path(__file__).resolve().parent
ACCEPTANCE = HERE.parents[1] / "acceptance"
ROOT = HERE.parents[3]
_P6_LIMIT = 128 << 20  # per apphost, enough for a full-resolution Starport card


def _source(path):
    spec = importlib.util.spec_from_file_location(path.stem, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


# Reuse the same pixel, clipping and HWND primitives as the original-game
# acceptance run. The older player protocol, query and stdout are not used.
desktop = _source(ACCEPTANCE / "desktop.py")
frames = _source(ACCEPTANCE / "frames.py")
probe = _source(HERE / "player_probe.py")
_ok, require = desktop._ok, desktop._require


def _utc():
    return datetime.now(timezone.utc).isoformat()


def _idle(stamp):
    """Read the normal foreground delay. Never change workstation policies."""
    user = c.WinDLL("user32", use_last_error=True)
    kernel = c.WinDLL("kernel32", use_last_error=True)
    query = desktop._bind(user, "SystemParametersInfoW", w.BOOL, w.UINT, w.UINT, w.LPDWORD, w.UINT)
    ticks = desktop._bind(kernel, "GetTickCount64", c.c_uint64)
    timeout = w.DWORD()
    _ok(query(0x2000, 0, c.byref(timeout), 0))  # SPI_GETFOREGROUNDLOCKTIMEOUT
    elapsed = (ticks() - stamp) & 0xFFFFFFFF
    return dict(timeoutMs=timeout.value, idleMs=elapsed, remainingMs=max(0, timeout.value - elapsed))


def _client(point, size, divisor):
    require(len(point) == 2 and all(type(n) is int and 0 <= n < bound * divisor for n, bound in zip(point, size)),
            "point outside logical canvas")
    # Standard player window uses phase 0. Record both requested and sampled pixels.
    return tuple(min(bound - 1, (n + divisor // 2) // divisor) for n, bound in zip(point, size))


def _scale(canvas, area, size):
    width, height = canvas
    ax, ay = area
    require(ax > 0 and ay > 0, "missing work area")
    scale = max((width - 1) // ax, (height - 1) // ay) + 1
    while scale <= min(canvas) and (width % scale or height % scale):
        scale += 1
    require(scale <= min(canvas) and size == (width // scale, height // scale), f"unexpected client size {size}")
    return scale


def _environment(work, local):
    env = desktop._environment(work / "tmp")
    for key in ("LOCALAPPDATA", "APPDATA", "USERPROFILE"):
        env.pop(key, None)
    env.update(LOCALAPPDATA=str(local), APPDATA=str(work / "roaming"), USERPROFILE=str(work / "user"),
               DOTNET_DISABLE_GUI_ERRORS="1")
    return env


def _executable(path):
    target = Path(path).resolve(strict=True)
    if target.is_dir():
        candidates = sorted(target.glob("*.exe"))
        require(len(candidates) == 1, "expected one installed apphost")
        target = candidates[0]
    require(target.is_file() and target.suffix.lower() == ".exe" and target.resolve(strict=True) == target,
            "invalid apphost")
    return target


def _separate(a, b):
    return not (a.is_relative_to(b) or b.is_relative_to(a))


def _name(value):
    require(isinstance(value, str) and re.fullmatch(r"[a-zA-Z0-9][a-zA-Z0-9_.-]{0,126}", value),
            "invalid event name")
    path = Path(value + ".ppm")
    reserved = os.path.isreserved(path.name) if hasattr(os.path, "isreserved") else path.is_reserved()
    require(not reserved, "reserved capture name")
    return value


class Frame(frames.Frame):
    """Client-pixel crop/ink/check in the PLCASE format, plus logical pixel lookup."""

    def __init__(self, path, size, divisor, rgb, instant):
        self.path, self.size, self.divisor, self.time = path, size, divisor, instant
        self.width, self.height = size
        self.rgb = self.pixels = rgb

    def pixel(self, x, y):
        cx, cy = _client((x, y), self.size, self.divisor)
        at = 3 * (cy * self.width + cx)
        return tuple(self.rgb[at:at+3])


class _Gui(c.Structure):
    _fields_ = [("length", w.DWORD), ("flags", w.DWORD), ("active", w.HWND), ("focus", w.HWND),
                ("capture", w.HWND), ("menu", w.HWND), ("move", w.HWND), ("caret", w.HWND), ("rect", w.RECT)]


class _RealtimeWindow:
    """A foreground apphost with an isolated working directory, environment and local save."""

    _profile: str
    _schema: str

    def __init__(self, app, work, canvas=(960, 540), *, local=None, expected_business=None):
        self.exe = _executable(app)
        self.app, self.work = self.exe.parent, Path(work).resolve()
        self.local = Path(local).resolve() if local is not None else self.work / "local"
        require(_separate(self.work, self.app) and _separate(self.local, self.app)
                and _separate(self.work, ROOT) and _separate(self.app, ROOT) and _separate(self.local, ROOT),
                "use an external installation and separate evidence and data roots")
        require(self.local not in (self.work, Path(self.local.anchor), Path(os.environ["LOCALAPPDATA"]).resolve()),
                "expected an isolated local save directory")
        require(len(canvas) == 2 and all(type(n) is int and 0 < n <= 32767 for n in canvas), "bad canvas")
        self.canvas = tuple(canvas)
        config = json.loads((self.app / "application.json").read_bytes())
        namespace = config["project"]
        require(re.fullmatch(r"[a-z][a-z0-9_-]*", namespace)
                and namespace == self.exe.stem.lower() and config["profile"] == self._profile
                and (config["width"], config["height"]) == self.canvas, "unexpected application profile or canvas")
        self.save_root = self.local / "Nova" / namespace / self._profile
        self.expected_business = expected_business
        if expected_business is not None:
            probe.business_identity(self.app, expected_business)
        self.trace = dict(schema=self._schema, profile=self._profile, app=str(self.app), argv=[str(self.exe)],
                          local=str(self.local), saveRoot=str(self.save_root), canvas=self.canvas,
                          exePin=probe.digest(self.exe), manifestPin=probe.digest(self.app / "business/manifest.json"),
                          modulePin=probe.digest(self.app / "business/Game.Business.dll"),
                          input="directed Win32 messages to own foreground client", capture="DwmFlush + SRCCOPY",
                          clock="monotonic seconds", captureStorage="after-close", observations=[], steps=[], ok=False)
        self._child = self.pid = self.hwnd = self.returncode = None
        self._names = set()
        self._pictures = []
        self._picture_bytes = 0
        self._suspensions = 0
        self._focus_mode = os.environ.get("NOVA_TEST_PLAYER_FOCUS", "default")
        require(self._focus_mode in ("default", "restore"), "unknown startup mode")
        self.trace["focusMode"] = self._focus_mode

    def __enter__(self):
        self.work.mkdir(parents=True, exist_ok=True)
        require(not any(self.work.iterdir()), "expected an empty evidence directory")
        for folder in ("cwd", "tmp", "roaming", "user"):
            (self.work / folder).mkdir()
        self.local.mkdir(parents=True, exist_ok=True)
        self._api = desktop._Desktop()
        user = c.WinDLL("user32", use_last_error=True)
        self._gui = desktop._bind(user, "GetGUIThreadInfo", w.BOOL, w.DWORD, c.POINTER(_Gui))
        self._show = desktop._bind(user, "ShowWindowAsync", w.BOOL, w.HWND, c.c_int)
        self._old_dpi = _ok(self._api.awareness(-4))
        try:
            self._stamp = self._api.input_stamp()
            require(self._stamp is not None, "cannot monitor desktop input")
            previous = self._api.foreground()
            env = _environment(self.work, self.local)
            cwd = self.work / "cwd"
            self.trace.update(cwd=str(cwd), childEnv={key: env[key] for key in (
                "PATH", "LOCALAPPDATA", "USERPROFILE", "APPDATA", "TEMP", "TMP", "DOTNET_MULTILEVEL_LOOKUP")})
            with (self.work / "stdout.log").open("xb") as out, (self.work / "stderr.log").open("xb") as err:
                self.trace.update(startedUtc=_utc(), start=monotonic())
                self._child = subprocess.Popen([str(self.exe)], env=env, cwd=cwd,
                                               stdin=subprocess.DEVNULL, stdout=out, stderr=err,
                                               creationflags=subprocess.CREATE_NO_WINDOW)
                self.pid = self.trace["pid"] = self._child.pid
            self._boot(previous)
            return self
        except BaseException as error:
            self.__exit__(type(error), error, error.__traceback__)
            raise

    def _alive(self):
        require(self._child is not None and self._child.poll() is None and self.pid == self._child.pid,
                f"game closed unexpectedly, see {self.work}")
        require(self._api.input_stamp() == self._stamp, "external desktop input detected")

    def _lookup(self):
        hwnd, result = None, None
        while hwnd := self._api.find(None, hwnd, "Nova.Application.Surface", None):
            if self._api.owned(hwnd, self.pid) and self._api.visible(hwnd):
                require(result is None, "more than one player window")
                result = hwnd
        return result

    def _gui_state(self):
        thread = _ok(self._api.owner(self.hwnd, None))
        info = _Gui(c.sizeof(_Gui))
        _ok(self._gui(thread, c.byref(info)))
        return info

    def _focused(self):
        self._alive()
        api = self._api
        require(api.owned(self.hwnd, self.pid) and api.visible(self.hwnd)
                and not api.iconic(self.hwnd) and api.foreground() == self.hwnd, "lost foreground player")
        info = self._gui_state()
        require(info.active == info.focus == self.hwnd, "player is not focused")
        return info.capture == self.hwnd

    def _ready(self):
        captured = self._focused()
        require(self._api.geometry(self.hwnd) == (self._origin, self.size), "client moved or resized")
        return captured

    def _visible(self):
        captured = self._ready()
        self._api.unobscured(self.hwnd, self._origin, self.size)
        return captured

    def _activate(self, previous, deadline, *, startup=False):
        api = self._api
        began = monotonic()
        policy = _idle(self._stamp)
        remaining = min(policy["remainingMs"] / 1000, 210) if startup else 0
        deadline += remaining
        # A visible window can precede both input readiness and the normal
        # foreground timeout. Ask only our child to show, then retry after
        # a short stabilization interval on the same uninterrupted desktop.
        eligible = began + remaining
        plan = [(.2, "show"), (.5, "activate"), (1.5, "activate"), (3., "activate")]
        mode = self._focus_mode if startup else "default"
        if mode == "restore":
            plan.extend(((3.5, "minimize"), (3.8, "restore")))
        stages = iter(plan)
        due, operation = next(stages)
        self.trace.setdefault("idle", []).append(policy)
        policy["previousForegroundPresent"] = bool(previous)
        while True:
            self._alive()
            require(api.owned(self.hwnd, self.pid) and api.visible(self.hwnd), "window lost")
            current = api.foreground()
            if current == self.hwnd and not api.iconic(self.hwnd):
                # SW_RESTORE is asynchronous. A foreground HWND can precede
                # WM_ACTIVATE / WM_SETFOCUS on the player's own input queue.
                # Once foreground is observed ask for no more activation.
                policy.setdefault("foregroundAt", monotonic())
                info = self._gui_state()
                require(api.foreground() == self.hwnd, "lost foreground while acquiring focus")
                require(info.active in (None, self.hwnd) and info.focus in (None, self.hwnd),
                        "another window has GUI focus")
                require(monotonic() < deadline, "player focus unavailable")
                if info.active == info.focus == self.hwnd:
                    policy["focusedAt"] = monotonic()
                    return deadline
                policy["pendingFocus"] = policy.get("pendingFocus", 0) + 1
                sleep(.01)
                continue
            require("foregroundAt" not in policy, "lost foreground while acquiring focus")
            # Never request focus after another foreground switch or user input.
            require(current in (None, previous, self.hwnd), "desktop foreground changed")
            if monotonic() >= eligible + due and (operation == "restore" or not api.iconic(self.hwnd)):
                entry = dict(time=monotonic(), op=operation, foregroundPresent=bool(current))
                self.trace.setdefault("activations", []).append(entry)
                if operation == "activate":
                    requested = api.activate(self.hwnd)
                else:
                    # SW_SHOW, SW_SHOWMINNOACTIVE, SW_RESTORE for this window only.
                    requested = self._show(self.hwnd, {"show":5, "minimize":7, "restore":9}[operation])
                entry["accepted"] = bool(requested)
                due, operation = next(stages, (math.inf, "done"))
            require(monotonic() < deadline, "foreground unavailable")
            sleep(.05 if monotonic() < eligible else .01)

    def _boot(self, previous):
        api = self._api
        deadline = monotonic() + 20
        while self.hwnd is None:
            self._alive()
            self.hwnd = self._lookup()
            if self.hwnd:
                break
            require(monotonic() < deadline, "player did not create its window")
            sleep(.015)
        self.trace["hwnd"] = self.hwnd
        deadline = self._activate(previous, deadline, startup=True)
        while True:
            self._alive()
            require(api.foreground() == self.hwnd, "player lost foreground before first frame")
            try:
                self.trace.update(probe.health(self._child, self.save_root, self.work,
                                              expected_business=self.expected_business))
                break
            except FileNotFoundError:
                require(monotonic() < deadline, "no matching health receipt in isolated save")
                sleep(.02)
        self._focused()
        origin, self.size = api.geometry(self.hwnd)
        area = w.RECT()
        _ok(api.area(0x30, 0, c.byref(area), 0))  # SPI_GETWORKAREA
        available = area.right - area.left, area.bottom - area.top
        self.divisor = _scale(self.canvas, available, self.size)
        self._origin = api.placement(self.hwnd, area, self.size)
        if self._origin != origin:
            self._focused()
            _ok(api.move(self.hwnd, None, *self._origin, 0, 0, 0x0015))
            require(api.flush() == 0, "failed to place child window")
        self.trace.update(size=self.size, divisor=self.divisor, origin=self._origin, available=available,
                          dpi=_ok(api.dpi(self.hwnd)), ready=monotonic())
        self.wait(.15)
        self.scope()

    def scope(self):
        self._visible()
        require(self.hwnd == self._lookup(), "player surface changed")
        sample = probe.observe(self._child, self.exe, profile=self._profile)
        self.trace["observations"].append(sample)
        require(not any(sample["ports"].values()), "player owns a network endpoint")
        self._visible()
        return sample

    def wait(self, seconds):
        require(math.isfinite(seconds) and seconds >= 0, "invalid delay")
        self.until(monotonic() + seconds)

    def until(self, deadline):
        require(math.isfinite(deadline), "invalid time")
        self._ready()
        while (left := deadline - monotonic()) > 0:
            sleep(min(.04, left))
            self._ready()

    def client(self, x, y):
        return _client((x, y), self.size, self.divisor)

    def snap(self, x, y):
        return tuple(n * self.divisor for n in self.client(x, y))

    @contextmanager
    def _step(self, name, op, **extra):
        key = _name(name).lower()
        require(key not in self._names, f"reused event name {name}")
        self._names.add(key)
        step = dict(name=name, op=op, start=monotonic(), **extra)
        self.trace["steps"].append(step)
        try:
            yield step
        except BaseException as error:
            step["error"] = str(error)
            raise
        finally:
            step.setdefault("time", monotonic())

    def _edge(self, name, op, message, flags=0, point=None):
        extra, pos = {}, 0
        if point is not None:
            x, y = self.client(*point)
            extra.update(point=point, client=(x, y), logical=self.snap(*point))
            pos = x | y << 16
        with self._step(name, op, message=message, flags=flags, **extra) as step:
            step["heldBefore"] = self._visible()
            reply = c.c_size_t()
            _ok(self._api.send(self.hwnd, message, flags, pos, 0x23, 2000, c.byref(reply)))
            step.update(time=monotonic(), result=reply.value, heldAfter=self._ready())
            require(step["heldAfter"] == (op == "down"), "unexpected pointer capture")
        return step["time"]

    def down(self, name, point):
        return self._edge(name, "down", 0x201, 1, point)

    def up(self, name, point):
        return self._edge(name, "up", 0x202, 0, point)

    def tap(self, name, point, hold=.04):
        self.down(name + "-down", point)
        self.wait(hold)
        return self.up(name + "-up", point)

    def cancel(self, name):
        return self._edge(name, "cancel", 0x1f)

    def read(self, name):
        """Return the client pixels immediately. The file is ready after context exit."""
        with self._step(name, "capture") as step:
            require(self._api.flush() == 0, "DwmFlush failed")
            step["flushed"] = monotonic()
            self._visible()
            step["pixelStart"] = monotonic()
            ticks, bgra = self._api.pixels(self._origin, self.size)
            instant = monotonic()
            step.update(time=instant, observedNs=ticks)
            self._visible()
            step["checked"] = monotonic()
            data = desktop._ppm(self.size, bgra)
            path = self.work / (name + ".ppm")
            require(self._picture_bytes + len(data) <= _P6_LIMIT, "player P6 buffer limit exceeded")
            step.update(file=path.name, bytes=len(data), sha256=sha256(data).hexdigest())
            self._pictures.append((step, data))
            self._picture_bytes += len(data)
            frame = Frame(path, self.size, self.divisor, data[-3*self.size[0]*self.size[1]:], instant)
            step["buffered"] = monotonic()
            return frame

    def _write_pictures(self):
        # A file create can take seconds on a busy disk. Do no P6 I/O between
        # game actions. Preserve the other frames even if one write fails.
        failures = []
        for step, data in self._pictures:
            path = self.work / step["file"]
            step["writeStart"] = monotonic()
            try:
                with path.open("xb") as file:
                    require(file.write(data) == len(data), f"short write {path.name}")
                require(probe.digest(path) == step["sha256"], f"changed capture {path.name}")
            except Exception as exc:
                step["writeError"] = str(exc)
                failures.append(exc)
            finally:
                step["writeEnd"] = monotonic()
        self._pictures.clear()
        self._picture_bytes = 0
        if failures:
            raise ExceptionGroup("failed to archive player captures", failures)

    @contextmanager
    def background(self):
        self._suspensions += 1
        with self._step(f"minimize-{self._suspensions}", "minimize") as step:
            step["heldBefore"] = self._visible()
            _ok(self._show(self.hwnd, 6))  # SW_MINIMIZE
            deadline = monotonic() + 5
            while not self._api.iconic(self.hwnd) or self._api.foreground() == self.hwnd:
                self._alive()
                require(monotonic() < deadline, "minimize not observed")
                sleep(.01)
            step.update(minimized=True, foreground=False)
        try:
            yield
        finally:
            with self._step(f"restore-{self._suspensions}", "restore") as step:
                self._alive()
                require(self._api.owned(self.hwnd, self.pid) and self._api.iconic(self.hwnd),
                        "player not minimized")
                previous = self._api.foreground()
                _ok(self._show(self.hwnd, 9))  # SW_RESTORE
                self._activate(previous, monotonic() + 5)
                self.wait(.15)
                step.update(minimized=False, foreground=True, heldAfter=self._visible())
                require(not step["heldAfter"], "held pointer survived restore")

    def minimize(self, seconds=.5):
        require(math.isfinite(seconds) and seconds >= 0, "bad suspension interval")
        with self.background():
            sleep(seconds)

    def _close(self):
        child = self._child
        if child is None:
            return
        requested = False
        try:
            if child.poll() is None:
                hwnd = self.hwnd or self._lookup()
                if self._api.owned(hwnd, self.pid):
                    requested = bool(self._api.post(hwnd, 0x10, 0, 0))  # WM_CLOSE
            self.trace.update(closeRequested=requested, closeTime=monotonic())
            child.wait(timeout=12)
        finally:
            if child.poll() is None:
                self.trace["forcedStop"] = True
                child.kill()  # only this still-live, unresponsive apphost
                child.wait(timeout=5)
            self.returncode = self.trace["exitCode"] = child.returncode
        require(requested and self.returncode == 0, f"unexpected player exit {self.returncode}")
        require(not (self.work / "stderr.log").stat().st_size, "player wrote stderr")

    def __exit__(self, kind, error, traceback):
        if error is not None:
            self.trace["error"] = str(error)
        try:
            try:
                if error is None:
                    self.scope()
            finally:
                try:
                    self._close()
                finally:
                    self._write_pictures()
        except BaseException as closing:
            self.trace["closeError"] = str(closing)
            if error is None:
                raise
            error.add_note(f"player close: {closing}")
        finally:
            _ok(self._api.awareness(self._old_dpi))
            self.trace.update(endedUtc=_utc(), end=monotonic(), ok=error is None and "closeError" not in self.trace)
            for log in ("stdout.log", "stderr.log"):
                path = self.work / log
                if path.is_file():
                    self.trace[log] = probe.digest(path)
            with (self.work / "capture.json").open("x", encoding="utf-8", newline="\n") as out:
                json.dump(self.trace, out, ensure_ascii=False, indent=2, allow_nan=False)
                out.write("\n")


class Window(_RealtimeWindow):
    """Player evidence always requires the pack profile."""

    _profile = "pack"
    _schema = "nova.play.player.v1"


class PreviewWindow(_RealtimeWindow):
    """Ordinary preview launch. No session, clock overrides, or observation channel."""

    _profile = "preview"
    _schema = "nova.play.realtime-preview.v1"

    def refresh(self, name):
        with self._step(name, "refresh") as step:
            for message, param in ((0x100, 1), (0x101, 0xc0000001)):
                require(not self._visible(), "release the pointer before F5")
                reply = c.c_size_t()
                _ok(self._api.send(self.hwnd, message, 0x74, param, 0x23, 2000, c.byref(reply)))
            step["key"] = "F5"
