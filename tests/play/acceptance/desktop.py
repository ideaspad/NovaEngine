"""Exercise one verified NovaGame package on an exclusive Windows desktop.

The caller pins the package and supplies a fresh evidence directory. Only the
child's own NovaLibraryD3D12 window receives messages. No global input, cursor
movement, game memory edits, or development hooks are needed for the pictures.
"""

import ctypes as c
import hashlib
import json
import os
import re
import struct
import subprocess
from contextlib import ExitStack, contextmanager
from ctypes import wintypes as w
from datetime import datetime, timezone
from pathlib import Path
from time import monotonic, perf_counter_ns, sleep


def _require(condition, message):
    if not condition:
        raise ValueError(message)


def _ok(result):
    if not result:
        raise c.WinError(c.get_last_error())
    return result


def _bind(lib, name, result, *args):
    func = getattr(lib, name)
    func.restype, func.argtypes = result, args
    return func


def _ppm(size, bgra):
    width, height = size
    _require(len(bgra) == width * height * 4, "incomplete DIB")
    rgb = bytearray(width * height * 3)
    rgb[::3], rgb[1::3], rgb[2::3] = bgra[2::4], bgra[1::4], bgra[::4]
    return f"P6\n{width} {height}\n255\n".encode("ascii") + rgb


def _overlaps(origin, size, rect):
    x, y = origin
    return (max(x, rect.left) < min(x + size[0], rect.right)
            and max(y, rect.top) < min(y + size[1], rect.bottom))


class _LastInput(c.Structure):
    _fields_ = [("cbSize", w.UINT), ("dwTime", w.DWORD)]


class _Desktop:
    """Bind explicitly so 64-bit HWNDs and module handles survive ctypes."""

    def __init__(self):
        _require(os.name == "nt" and c.sizeof(c.c_void_p) == 8, "Windows x64 Python required")
        u = c.WinDLL("user32", use_last_error=True)
        g = c.WinDLL("gdi32", use_last_error=True)
        k = c.WinDLL("kernel32", use_last_error=True)
        d = c.WinDLL("dwmapi", use_last_error=True)
        hwnd, handle, dc, flag, num = w.HWND, w.HANDLE, w.HDC, w.BOOL, w.DWORD
        self.awareness = _bind(u, "SetThreadDpiAwarenessContext", handle, handle)
        self.find = _bind(u, "FindWindowExW", hwnd, hwnd, hwnd, w.LPCWSTR, w.LPCWSTR)
        self.owner = _bind(u, "GetWindowThreadProcessId", num, hwnd, w.LPDWORD)
        self.foreground = _bind(u, "GetForegroundWindow", hwnd)
        self.activate = _bind(u, "SetForegroundWindow", flag, hwnd)
        self.last_input = _bind(u, "GetLastInputInfo", flag, c.POINTER(_LastInput))
        self.iconic = _bind(u, "IsIconic", flag, hwnd)
        self.visible = _bind(u, "IsWindowVisible", flag, hwnd)
        self.relative = _bind(u, "GetWindow", hwnd, hwnd, w.UINT)
        self.at = _bind(u, "WindowFromPoint", hwnd, w.POINT)
        self.client = _bind(u, "GetClientRect", flag, hwnd, w.LPRECT)
        self.outer = _bind(u, "GetWindowRect", flag, hwnd, w.LPRECT)
        self.screen = _bind(u, "ClientToScreen", flag, hwnd, w.LPPOINT)
        self.dpi = _bind(u, "GetDpiForWindow", w.UINT, hwnd)
        self.area = _bind(u, "SystemParametersInfoW", flag, w.UINT, w.UINT, w.LPRECT, w.UINT)
        self.move = _bind(u, "SetWindowPos", flag, hwnd, hwnd, *([c.c_int] * 4), w.UINT)
        self.post = _bind(u, "PostMessageW", flag, hwnd, w.UINT, w.WPARAM, w.LPARAM)
        self.send = _bind(u, "SendMessageTimeoutW", c.c_ssize_t, hwnd, w.UINT, w.WPARAM,
                          w.LPARAM, w.UINT, w.UINT, c.POINTER(c.c_size_t))
        self.flush = _bind(d, "DwmFlush", c.c_long)
        self.attribute = _bind(d, "DwmGetWindowAttribute", c.c_long, hwnd, num, w.LPDWORD, num)
        self.dc = _bind(u, "GetDC", dc, hwnd)
        self.release = _bind(u, "ReleaseDC", c.c_int, hwnd, dc)
        self.create = _bind(g, "CreateCompatibleDC", dc, dc)
        self.bitmap = _bind(g, "CreateDIBSection", w.HBITMAP, dc, c.c_void_p, w.UINT,
                            c.POINTER(c.c_void_p), handle, num)
        self.select = _bind(g, "SelectObject", handle, dc, handle)
        self.blit = _bind(g, "BitBlt", flag, dc, *([c.c_int] * 4), dc, c.c_int, c.c_int, num)
        self.sync = _bind(g, "GdiFlush", flag)
        self.delete = _bind(g, "DeleteObject", flag, handle)
        self.close_dc = _bind(g, "DeleteDC", flag, dc)
        self.open = _bind(k, "OpenProcess", handle, num, flag, num)
        self.close = _bind(k, "CloseHandle", flag, handle)
        self.modules = _bind(k, "K32EnumProcessModules", flag, handle, c.POINTER(handle), num, w.LPDWORD)
        self.filename = _bind(k, "K32GetModuleFileNameExW", num, handle, handle, w.LPWSTR, num)

    def owned(self, hwnd, pid):
        actual = w.DWORD()
        return bool(hwnd and self.owner(hwnd, c.byref(actual)) and actual.value == pid)

    def input_stamp(self):
        # Compare only for equality during startup. No input data is recorded.
        sample = _LastInput(c.sizeof(_LastInput))
        return sample.dwTime if self.last_input(c.byref(sample)) else None

    def lookup(self, pid):
        hwnd = None
        while hwnd := self.find(None, hwnd, "NovaLibraryD3D12", None):
            if self.owned(hwnd, pid) and self.visible(hwnd):
                return hwnd
        return None

    def geometry(self, hwnd):
        rect, point = w.RECT(), w.POINT()
        _ok(self.client(hwnd, c.byref(rect)))
        _ok(self.screen(hwnd, c.byref(point)))
        return (point.x, point.y), (rect.right, rect.bottom)

    def _obstacles(self, hwnd, origin, size):
        # Only consider windows above the game. Keep their bounds local to
        # the current visibility check and treat unknown visibility as opaque.
        above, seen = hwnd, {hwnd}
        while above := self.relative(above, 3):  # GW_HWNDPREV
            _require(above not in seen, "unstable window order")
            seen.add(above)
            if not self.visible(above) or self.iconic(above):
                continue
            rect = w.RECT()
            _ok(self.outer(above, c.byref(rect)))
            if _overlaps(origin, size, rect):
                cloaked = w.DWORD()
                if self.attribute(above, 14, c.byref(cloaked), c.sizeof(cloaked)) or not cloaked.value:
                    yield rect

    def placement(self, hwnd, area, size):
        """Choose once from a single snapshot, before moving the game."""
        extent = area.right - area.left, area.bottom - area.top
        obstacles = tuple(self._obstacles(hwnd, (area.left, area.top), extent))
        dx, dy = extent[0] - size[0], extent[1] - size[1]
        cx, cy = area.left + dx // 2, area.top + dy // 2
        inset_x = 96 if dx > 192 else dx // 4
        inset_y = 96 if dy > 192 else dy // 4
        left, right = area.left + inset_x, area.left + dx - inset_x
        top, bottom = area.top + inset_y, area.top + dy - inset_y
        for origin in ((cx, cy), (left, cy), (right, cy), (cx, top), (cx, bottom),
                       (left, top), (right, top), (left, bottom), (right, bottom)):
            if not any(_overlaps(origin, size, rect) for rect in obstacles):
                return origin
        raise ValueError(f"no unobscured placement for game client {size} in the primary work area")

    def unobscured(self, hwnd, origin, size):
        # A small overlay can miss every corner. Reject even partial overlap.
        _require(next(self._obstacles(hwnd, origin, size), None) is None, "game client is occluded")
        _require(not self.relative(hwnd, 5), "unexpected child window")  # GW_CHILD
        x, y = origin
        right, bottom = x + size[0], y + size[1]
        for px in (x, (x + right) // 2, right - 1):
            for py in (y, (y + bottom) // 2, bottom - 1):
                _require(self.at(w.POINT(px, py)) == hwnd, "game client is not visible")

    def pixels(self, origin, size):
        # Negative height gives top-down rows. SRCCOPY without CAPTUREBLT
        # copies the displayed client in one operation, without the cursor.
        width, height = size
        header = struct.pack("<IiiHHIIiiII", 40, width, -height, 1, 32, 0, 0, 0, 0, 0, 0)
        bits = c.c_void_p()
        with ExitStack() as cleanup:
            screen = _ok(self.dc(None))
            cleanup.callback(self.release, None, screen)
            memory = _ok(self.create(screen))
            cleanup.callback(self.close_dc, memory)
            image = _ok(self.bitmap(screen, header, 0, c.byref(bits), None, 0))
            cleanup.callback(self.delete, image)
            prior = _ok(self.select(memory, image))
            cleanup.callback(self.select, memory, prior)
            _ok(self.blit(memory, 0, 0, width, height, screen, *origin, 0x00CC0020))
            _ok(self.sync())
            return perf_counter_ns(), c.string_at(_ok(bits.value), width * height * 4)

    def snapshot(self, pid):
        process = _ok(self.open(0x0410, False, pid))  # QUERY_INFORMATION | VM_READ
        try:
            handles, length = (w.HMODULE * 2048)(), w.DWORD()
            _ok(self.modules(process, handles, c.sizeof(handles), c.byref(length)))
            _require(length.value <= c.sizeof(handles), "module list truncated")
            result = {}
            path = c.create_unicode_buffer(32768)
            for module in handles[:length.value // c.sizeof(w.HMODULE)]:
                n = _ok(self.filename(process, module, path, len(path)))
                _require(n < len(path), "module path truncated")
                name = Path(path.value).name.lower()
                if name in {"novagame.exe", "d3d12.dll", "d3d12core.dll", "dxgi.dll", "clr.dll",
                            "coreclr.dll", "clrjit.dll", "game.dll", "nethost.dll", "hostfxr.dll",
                            "hostpolicy.dll", "mscordaccore.dll", "mscordbi.dll"}:
                    _require(name not in result, "ambiguous module " + name)
                    result[name] = str(Path(path.value).resolve(strict=True))
            return result
        finally:
            self.close(process)


def _environment(work):
    # The SDK, compiler, debugger and developer's .NET installation must not
    # be discoverable through inherited PATH, runtime options or startup hooks.
    keep = {"SYSTEMROOT", "WINDIR", "SYSTEMDRIVE", "PROGRAMDATA", "LOCALAPPDATA",
            "APPDATA", "USERPROFILE", "PROCESSOR_ARCHITECTURE", "NUMBER_OF_PROCESSORS"}
    env = {key: value for key, value in os.environ.items() if key.upper() in keep}
    root = Path(os.environ["SystemRoot"])
    env.update(PATH=os.pathsep.join(map(str, (root / "System32", root))), TEMP=str(work), TMP=str(work),
               DOTNET_MULTILEVEL_LOOKUP="0")
    return env


class Window:
    """One child and its P6 captures. Coordinates are physical client pixels."""

    def __init__(self, app: Path, work: Path, size: tuple[int, int]):
        exe = app / "NovaGame.exe" if app.is_dir() else app
        self.exe = exe.resolve(strict=True)
        _require(self.exe.name.lower() == "novagame.exe" and self.exe.is_file(), "expected NovaGame.exe")
        self.work = work.resolve()
        _require(not self.work.is_relative_to(self.exe.parent), "evidence inside application")
        _require(len(size) == 2 and all(type(n) is int and 0 < n <= 32767 for n in size),
                 "invalid client size")
        self.size = tuple(size)
        self.hwnd = self.pid = self.returncode = self._child = None
        self._trace = {"exe": str(self.exe), "size": self.size, "steps": [],
                       "clock": "perf_counter_ns", "capture": "DwmFlush + visible client SRCCOPY"}

    def __enter__(self):
        self.work.mkdir(parents=True, exist_ok=True)
        _require(not any(self.work.iterdir()), "expected an empty evidence directory")
        self._api = _Desktop()
        self._old_dpi = _ok(self._api.awareness(-4))  # thread-local PMv2
        try:
            cwd = self.work / "cwd"
            cwd.mkdir()
            stdout = self.work / "stdout.log"
            with stdout.open("xb") as out, (self.work / "stderr.log").open("xb") as err:
                env = _environment(cwd)
                self._trace["childEnv"] = {
                    key: env[key] for key in ("PATH", "TEMP", "TMP", "DOTNET_MULTILEVEL_LOOKUP")
                }
                before = self._api.foreground(), self._api.input_stamp()
                self._trace.update(utc=datetime.now(timezone.utc).isoformat(), launchNs=perf_counter_ns())
                self._child = subprocess.Popen(
                    [str(self.exe)], cwd=cwd, env=env, stdin=subprocess.DEVNULL,
                    stdout=out, stderr=err, creationflags=subprocess.CREATE_NO_WINDOW)
                self.pid = self._trace["pid"] = self._child.pid
            with stdout.open("rb") as log:
                self._boot(log, before)
            return self
        except BaseException as exc:
            self.__exit__(type(exc), exc, exc.__traceback__)
            raise

    def _alive(self):
        _require(self._child is not None and self.pid == self._child.pid and self._child.poll() is None,
                 f"game is not running, see {self.work}")

    def _focused(self):
        self._alive()
        api = self._api
        _require(api.owned(self.hwnd, self.pid) and api.visible(self.hwnd)
                 and not api.iconic(self.hwnd) and api.foreground() == self.hwnd,
                 "game window lost ownership, visibility or foreground")

    def _ready(self):
        self._focused()
        geometry = self._api.geometry(self.hwnd)
        _require(geometry == (self._origin, self.size), f"game client moved or resized to {geometry}")

    def _request_foreground(self, stage, before, startup):
        """Make a normal foreground request only while startup is uninterrupted."""
        api = self._api
        self._alive()
        if not (api.owned(self.hwnd, self.pid) and api.visible(self.hwnd) and not api.iconic(self.hwnd)):
            startup["inhibit"] = "window hidden, minimized or no longer owned"
        elif startup["foregroundSeen"]:
            startup["inhibit"] = "window was already foreground"
        elif before[1] is None or api.input_stamp() != before[1]:
            startup["inhibit"] = "session input changed or unavailable"
        elif api.foreground() not in (None, before[0]):
            startup["inhibit"] = "foreground changed"
        if "inhibit" not in startup:
            request = dict(stage=stage, atNs=perf_counter_ns())
            startup["activations"].append(request)
            request["accepted"] = bool(api.activate(self.hwnd))

    def _boot(self, log, before):
        api = self._api
        area = w.RECT()
        _ok(api.area(0x30, 0, c.byref(area), 0))  # SPI_GETWORKAREA
        width, height = self.size
        available = area.right - area.left, area.bottom - area.top
        _require(width <= available[0] and height <= available[1],
                 f"client {self.size} exceeds primary work area {available}")
        self._origin = None
        deadline, next_move = monotonic() + 90, 0
        presented = retry_at = foreground_deadline = None
        startup = self._trace["startup"] = dict(activations=[], foregroundSeen=False)
        while monotonic() < deadline:
            self._alive()
            new_window = not self.hwnd
            if new_window:
                self.hwnd = api.lookup(self.pid)
                if self.hwnd:
                    self._trace["hwnd"] = self.hwnd
                    if foreground_deadline is None:
                        foreground_deadline = monotonic() + 10
            while True:
                offset = log.tell()
                line = log.readline()
                if not line.endswith(b"\n"):
                    log.seek(offset)
                    break
                if not line.startswith((b"WIN_START ", b"WIN_PRESENT ", b"WIN_FOCUS ")):
                    continue
                fields = dict(item.split("=", 1) for item in line.decode("ascii").split()[1:])
                if line.startswith(b"WIN_START "):
                    _require(fields["backend"] == "d3d12" and int(fields["pid"]) == self.pid
                             and fields["profile"] in ("development", "shipping"), "wrong host startup")
                    self._trace["start"] = fields
                elif line.startswith(b"WIN_FOCUS "):
                    active = fields["focused"] == "1"
                    if fields["message"] == "8" or (startup.get("hostFocused") and not active):
                        startup["inhibit"] = "host lost focus"
                    startup["hostFocused"] = active
                else:
                    presented = int(fields["width"]), int(fields["height"])
                    if "firstPresentedSize" not in self._trace:
                        self._trace.update(firstPresentedSize=presented, firstPresentObservedNs=perf_counter_ns())
                        retry_at = monotonic() + .1
                        foreground_deadline = monotonic() + 5
            # Win32 focus notifications alone do not prove foreground ownership.
            # Never re-activate after an observed switch or new user input.
            if self.hwnd:
                foreground = api.foreground()
                if foreground == self.hwnd:
                    startup["foregroundSeen"] = True
                else:
                    if foreground not in (None, before[0]):
                        startup["inhibit"] = "foreground changed"
                    if new_window:
                        self._request_foreground("visible", before, startup)
                    elif retry_at is not None and monotonic() >= retry_at:
                        retry_at = None
                        self._request_foreground("firstPresent", before, startup)
                    if monotonic() >= foreground_deadline:
                        break
            # Wait for Window::Open to verify the initial client before resizing.
            if self.hwnd and presented and api.foreground() == self.hwnd:
                startup["foregroundSeen"] = True
                self._focused()
                if self._origin is None:
                    self._origin = api.placement(self.hwnd, area, self.size)
                (x, y), (old_w, old_h) = api.geometry(self.hwnd)
                if ((x, y), (old_w, old_h)) == (self._origin, self.size):
                    if presented == self.size and "start" in self._trace:
                        api.unobscured(self.hwnd, self._origin, self.size)
                        self._trace.update(readyNs=perf_counter_ns(), screen=self._origin,
                                           dpi=_ok(api.dpi(self.hwnd)))
                        return
                elif monotonic() >= next_move:
                    rect = w.RECT()
                    _ok(api.outer(self.hwnd, c.byref(rect)))
                    self._focused()
                    _ok(api.move(self.hwnd, None, rect.left + self._origin[0] - x,
                                 rect.top + self._origin[1] - y, rect.right - rect.left + width - old_w,
                                 rect.bottom - rect.top + height - old_h, 0x4014))
                    next_move = monotonic() + .2  # allow async resize and WM_DPICHANGED
            sleep(.01)
        owned = api.owned(self.hwnd, self.pid)
        startup.update(owned=owned, visible=bool(owned and api.visible(self.hwnd)),
                       minimized=bool(owned and api.iconic(self.hwnd)),
                       foreground=bool(owned and api.foreground() == self.hwnd),
                       clientSize=api.geometry(self.hwnd)[1] if owned else None, lastPresentedSize=presented)
        if self.hwnd and not startup["foreground"]:
            raise TimeoutError(f"NovaGame could not obtain or keep foreground for {self.size}, "
                               f"retry on an uninterrupted desktop. Startup {startup}")
        raise TimeoutError(f"no matching D3D12 presentation at {self.size}. Startup {startup}")

    @contextmanager
    def _step(self, action, **details):
        step = dict(action=action, beginNs=perf_counter_ns(), **details)
        self._trace["steps"].append(step)
        try:
            self._ready()
            yield step
        except BaseException as exc:
            step["error"] = str(exc)
            raise
        finally:
            step["endNs"] = perf_counter_ns()

    def _send(self, message, key, data):
        self._ready()
        reply = c.c_size_t()
        # SMTO_BLOCK | SMTO_ABORTIFHUNG | SMTO_ERRORONEXIT. A zero result
        # from a successful delivery is distinct from timeout or lost HWND.
        _ok(self._api.send(self.hwnd, message, key, data, 0x23, 2000, c.byref(reply)))
        return reply.value

    def click(self, x: int, y: int):
        _require(type(x) is int and type(y) is int and 0 <= x < self.size[0] and 0 <= y < self.size[1],
                 "click outside game client")
        with self._step("click", x=x, y=y) as step:
            self._api.unobscured(self.hwnd, self._origin, self.size)
            position = x | (y << 16)
            self._send(0x201, 1, position)  # WM_LBUTTONDOWN
            step["downNs"] = perf_counter_ns()
            self._send(0x202, 0, position)  # WM_LBUTTONUP
            step["upNs"] = perf_counter_ns()

    def query(self, profile=None) -> list[int]:
        with self._step("query") as step:
            actual = self._trace["start"]["profile"]
            _require(profile is None or profile == actual, "unexpected running profile")
            replies = [self._send(0x8113, key, data) for key, data in ((1, 0), (2, 0), (3, 0), (1, 1))]
            step["replies"] = replies
            if actual == "development":
                _require(replies[0] == 0x4E4F5601 and replies[1] > 0 and replies[2:] == [0, 0],
                         f"invalid development WM_APP query {replies}")
            else:
                _require(replies == [0, 0, 0, 0], f"shipping accepts development WM_APP query {replies}")
            return replies

    def modules(self) -> dict[str, str]:
        with self._step("modules") as step:
            names = self._api.snapshot(self.pid)
            self._ready()
            step["modules"] = names
            _require({"novagame.exe", "dxgi.dll", "d3d12.dll"} <= names.keys()
                     and Path(names["novagame.exe"]) == self.exe, "wrong D3D12 host process")
            return names

    def capture(self, name: str) -> Path:
        _require(re.fullmatch(r"[a-zA-Z0-9][a-zA-Z0-9_.-]*", name), "invalid capture name")
        path = self.work / (name + ".ppm")
        reserved = os.path.isreserved(path.name) if hasattr(os.path, "isreserved") else path.is_reserved()
        _require(not reserved, "reserved capture name")
        with self._step("capture", file=path.name) as step:
            _require(self._api.flush() == 0, "DwmFlush failed")
            self._ready()
            self._api.unobscured(self.hwnd, self._origin, self.size)
            step["observedNs"], bgra = self._api.pixels(self._origin, self.size)
            self._ready()
            self._api.unobscured(self.hwnd, self._origin, self.size)
            data = _ppm(self.size, bgra)
            with path.open("xb") as out:
                out.write(data)
            step["sha256"] = hashlib.sha256(data).hexdigest()
            return path

    def _close(self):
        child = self._child
        if not child:
            return
        requested = False
        try:
            if child.poll() is None:
                hwnd = self.hwnd or self._api.lookup(child.pid)
                if self._api.owned(hwnd, child.pid):
                    requested = bool(self._api.post(hwnd, 0x10, 0, 0))  # WM_CLOSE
            child.wait(timeout=15)
        finally:
            if child.poll() is None:
                self._trace["forcedStop"] = True
                child.kill()  # Popen's handle to our own, unresponsive child
                child.wait(timeout=5)
            self.returncode = child.returncode
        _require(requested and self.returncode == 0, f"unexpected host exit {self.returncode}")
        lines = (self.work / "stdout.log").read_bytes().splitlines()
        _require(lines and lines[-1].startswith(b"WIN_STOP ok=1 released=1 closed=1 "),
                 "missing clean WIN_STOP")

    def __exit__(self, kind, error, traceback):
        if error:
            self._trace["error"] = str(error)
        self._trace["closeNs"] = perf_counter_ns()
        try:
            self._close()
        except BaseException as exc:
            self._trace["closeError"] = str(exc)
            if error is None:
                raise
            error.add_note(f"closing NovaGame: {exc}")
        finally:
            _ok(self._api.awareness(self._old_dpi))
            self._trace.update(returncode=self.returncode, endNs=perf_counter_ns())
            for name in ("stdout.log", "stderr.log"):
                path = self.work / name
                if path.is_file():
                    self._trace[name] = hashlib.sha256(path.read_bytes()).hexdigest()
            with (self.work / "trace.json").open("x", encoding="utf-8") as out:
                json.dump(self._trace, out, indent=2, sort_keys=True, ensure_ascii=False)
                out.write("\n")
