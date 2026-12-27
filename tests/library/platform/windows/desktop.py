"""Win32 operations limited to the child HWND, with no global input injection."""

import ctypes as c
from ctypes import wintypes as w
from pathlib import Path
from time import perf_counter_ns

from evidence import require


class Memory(c.Structure):
    _fields_ = [("cb", w.DWORD), ("faults", w.DWORD)] + [
        (name, c.c_size_t) for name in ("peak", "working", "peakPaged", "paged",
                                       "peakNonPaged", "nonPaged", "pagefile",
                                       "peakPagefile", "private")]


def bind(lib, name, result, *args):
    function = getattr(lib, name)
    function.argtypes = args
    function.restype = result
    return function


def ok(value):
    if not value:
        raise c.WinError(c.get_last_error())
    return value


class Desktop:
    """The caller only operates an executable it just launched."""

    def __init__(self):
        require(c.sizeof(c.c_void_p) == 8, "use 64-bit Python")
        user = c.WinDLL("user32", use_last_error=True)
        kernel = c.WinDLL("kernel32", use_last_error=True)
        gdi = c.WinDLL("gdi32", use_last_error=True)
        dwm = c.WinDLL("dwmapi", use_last_error=True)
        hwnd, handle, number, flag = w.HWND, w.HANDLE, w.DWORD, w.BOOL
        pointer = c.POINTER
        ok(bind(user, "SetThreadDpiAwarenessContext", handle, handle)(-4))  # PMv2
        self.find = bind(user, "FindWindowExW", hwnd, hwnd, hwnd, w.LPCWSTR, w.LPCWSTR)
        self.owner = bind(user, "GetWindowThreadProcessId", number, hwnd, pointer(number))
        self.foreground = bind(user, "GetForegroundWindow", hwnd)
        self.activate = bind(user, "SetForegroundWindow", flag, hwnd)
        self.iconic = bind(user, "IsIconic", flag, hwnd)
        self.visible = bind(user, "IsWindowVisible", flag, hwnd)
        self.window = bind(user, "WindowFromPoint", hwnd, w.POINT)
        self.client = bind(user, "GetClientRect", flag, hwnd, pointer(w.RECT))
        self.rect = bind(user, "GetWindowRect", flag, hwnd, pointer(w.RECT))
        self.screen = bind(user, "ClientToScreen", flag, hwnd, pointer(w.POINT))
        self.dpi = bind(user, "GetDpiForWindow", number, hwnd)
        self.move = bind(user, "SetWindowPos", flag, hwnd, hwnd,
                         c.c_int, c.c_int, c.c_int, c.c_int, w.UINT)
        self.show = bind(user, "ShowWindowAsync", flag, hwnd, c.c_int)
        self.post = bind(user, "PostMessageW", flag, hwnd, w.UINT, w.WPARAM, w.LPARAM)
        self.request = bind(user, "SendMessageTimeoutW", c.c_ssize_t, hwnd, w.UINT,
                            w.WPARAM, w.LPARAM, w.UINT, w.UINT, pointer(c.c_size_t))
        self.dc = bind(user, "GetDC", w.HDC, hwnd)
        self.release = bind(user, "ReleaseDC", c.c_int, hwnd, w.HDC)
        self.pixel = bind(gdi, "GetPixel", number, w.HDC, c.c_int, c.c_int)
        self.flush = bind(dwm, "DwmFlush", c.c_long)
        self.cap = bind(gdi, "GetDeviceCaps", c.c_int, w.HDC, c.c_int)
        self.system = bind(user, "GetSystemMetrics", c.c_int, c.c_int)
        self.architecture = bind(kernel, "IsWow64Process2", flag, handle,
                                 pointer(w.USHORT), pointer(w.USHORT))
        self.open = bind(kernel, "OpenProcess", handle, number, flag, number)
        self.close = bind(kernel, "CloseHandle", flag, handle)
        self.memory = bind(kernel, "K32GetProcessMemoryInfo", flag, handle,
                           pointer(Memory), number)
        self.times = bind(kernel, "GetProcessTimes", flag, handle,
                          *([pointer(c.c_uint64)] * 4))
        self.modules = bind(kernel, "K32EnumProcessModules", flag, handle,
                            pointer(handle), number, pointer(number))
        self.filename = bind(kernel, "K32GetModuleFileNameExW", number, handle,
                             handle, w.LPWSTR, number)

    def owned(self, hwnd, pid):
        actual = w.DWORD()
        return bool(hwnd and self.owner(hwnd, c.byref(actual)) and actual.value == pid)

    def lookup(self, pid):
        hwnd = None
        while hwnd := self.find(None, hwnd, "NovaLibraryD3D12", None):
            if self.owned(hwnd, pid) and self.visible(hwnd):
                return hwnd
        return None

    def focused(self, hwnd, pid):
        return (self.owned(hwnd, pid) and self.visible(hwnd)
                and not self.iconic(hwnd) and self.foreground() == hwnd)

    def size(self, hwnd):
        client = w.RECT()
        ok(self.client(hwnd, c.byref(client)))
        return client.right, client.bottom

    def action(self, hwnd, pid, name, size):
        require(self.owned(hwnd, pid), "target window is gone")
        if name == "restore":
            require(self.iconic(hwnd), "expected minimized window")
            ok(self.show(hwnd, 9))  # SW_RESTORE
            self.activate(hwnd)
            return
        require(self.focused(hwnd, pid), "target lost foreground")
        width, height = size
        if name == "resize":
            outer = w.RECT()
            ok(self.rect(hwnd, c.byref(outer)))
            old_width, old_height = self.size(hwnd)
            ok(self.move(hwnd, None, 0, 0, width + outer.right - outer.left - old_width,
                         height + outer.bottom - outer.top - old_height,
                         0x4016))  # ASYNCWINDOWPOS | NOACTIVATE | NOZORDER | NOMOVE
        elif name == "minimize":
            ok(self.show(hwnd, 6))  # SW_MINIMIZE, causing real focus loss
        else:
            require(self.size(hwnd) == size, "unexpected input geometry")
            center = width // 2 | (height // 2 << 16)
            # PostMessage targets the owned window without moving the user's cursor.
            message = {
                "press": (0x0100, 32, 0x00390001),
                "release": (0x0101, 32, 0xC0390001),
                "capture": (0x0201, 1, center),
                "uncapture": (0x0202, 0, center),
                "close": (0x0010, 0, 0),
            }[name]
            ok(self.post(hwnd, *message))

    def capture(self, hwnd, pid, size):
        """Read only a 3x3 patch at the visible client center. Drop occluded samples."""
        if not self.focused(hwnd, pid) or self.size(hwnd) != size:
            return None
        point = w.POINT(size[0] // 2, size[1] // 2)
        ok(self.screen(hwnd, c.byref(point)))
        require(self.flush() == 0, "DwmFlush failed")
        pixels = bytearray()
        dc = ok(self.dc(None))
        try:
            for y in range(point.y - 1, point.y + 2):
                for x in range(point.x - 1, point.x + 2):
                    if self.window(w.POINT(x, y)) != hwnd:
                        return None
                    color = self.pixel(dc, x, y)
                    if color == 0xFFFFFFFF:
                        return None
                    pixels.extend(color.to_bytes(4, "little")[:3])
        finally:
            self.release(None, dc)
        if not self.focused(hwnd, pid) or self.size(hwnd) != size:
            return None
        return bytes(pixels), [point.x, point.y], self.dpi(hwnd)

    def query(self, hwnd, pid):
        replies = []
        for selector, reserved in ((1, 0), (2, 0), (3, 0), (1, 1)):
            require(self.focused(hwnd, pid), "query target changed")
            result = c.c_size_t()
            ok(self.request(hwnd, 0x8113, selector, reserved, 0x23, 2000, c.byref(result)))
            replies.append(result.value)
        return replies

    def display(self):
        dc = ok(self.dc(None))
        try:
            # The desktop DC describes the primary monitor. Per-window DPI
            # and screen coordinates are retained with every patch.
            rate = self.cap(dc, 116)  # VREFRESH
            return {"primaryWidth": self.system(0), "primaryHeight": self.system(1),
                    "monitors": self.system(80), "primaryHz": rate if rate > 1 else None}
        finally:
            self.release(None, dc)

    def measure(self, pid, *, modules=False):
        process = ok(self.open(0x0410, False, pid))  # PROCESS_QUERY_INFORMATION | VM_READ
        try:
            values = [c.c_uint64() for _ in range(4)]
            ok(self.times(process, *(c.byref(value) for value in values)))
            memory = Memory(cb=c.sizeof(Memory))
            ok(self.memory(process, c.byref(memory), memory.cb))
            result = {"pid": pid, "timeNs": perf_counter_ns(),
                      "userNs": values[3].value * 100, "kernelNs": values[2].value * 100,
                      "workingBytes": memory.working, "peakWorkingBytes": memory.peak,
                      "privateBytes": memory.private}
            if modules:
                machine, native = w.USHORT(), w.USHORT()
                ok(self.architecture(process, c.byref(machine), c.byref(native)))
                result["machine"] = machine.value or native.value
                result["nativeMachine"] = native.value
                handles, length = (w.HANDLE * 2048)(), w.DWORD()
                ok(self.modules(process, handles, c.sizeof(handles), c.byref(length)))
                require(length.value <= c.sizeof(handles), "module list truncated")
                names = {}
                for module in handles[:length.value // c.sizeof(w.HANDLE)]:
                    path = c.create_unicode_buffer(32768)
                    n = ok(self.filename(process, module, path, len(path)))
                    require(n < len(path), "module path truncated")
                    key = Path(path.value).name.lower()
                    if key in ("clr.dll", "coreclr.dll", "hostfxr.dll", "hostpolicy.dll",
                               "d3d12.dll", "dxgi.dll", "novagame.exe"):
                        require(key not in names, "ambiguous module " + key)
                        names[key] = str(Path(path.value).resolve(strict=True))
                result["modules"] = names
            return result
        finally:
            self.close(process)
