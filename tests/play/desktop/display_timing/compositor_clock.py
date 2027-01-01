"""Windows 10 1903+ single-HWND compositor clock. No surfaces are read or saved.

COM slots follow SDK windows.graphics.capture.h, windows.graphics.capture.interop.h
and windows.graphics.directx.direct3d11.interop.h. The helper owns one STA.
"""
from contextlib import ExitStack
import ctypes as c
from ctypes import wintypes as w
import json
from pathlib import Path
import sys
from time import perf_counter_ns, sleep
from uuid import UUID


Ptr = c.c_void_p
Int = c.c_int32
CLOSABLE = "30d5a829-7fa4-4026-83bb-d75bae4ea99e"
ITEM_INTEROP = "3628e81b-3cac-4c60-b7f4-23ce0e0c3356"
ITEM = "79c3f95b-31f7-4ec2-a464-632ef5d30760"
POOL_STATICS2 = "589b103f-6bbc-5df5-a991-02e28b3b66d5"
DIRECT3D_DEVICE = "a37624ab-8d5f-4650-9d3e-9eae3d9bc670"
DXGI_DEVICE = "54ec77fa-1377-44e6-8c32-88fd5f44c84c"


class Size(c.Structure):
    _fields_ = [("width", Int), ("height", Int)]


def check(hr):
    if hr < 0:
        raise OSError(f"HRESULT 0x{hr & 0xffffffff:08x}")


def invoke(interface, slot, *args):
    if not interface:
        raise ValueError("null COM object")
    table = c.cast(interface, c.POINTER(c.POINTER(Ptr)))[0]
    function = c.WINFUNCTYPE(Int, Ptr, *(type(arg) for arg in args))(table[slot])
    hr = function(interface, *args)
    if slot != 2:  # IUnknown::Release returns a reference count
        check(hr)


def manage(stack, interface, *, closable=False):
    if not interface:
        raise ValueError("no COM result")
    stack.callback(invoke, interface, 2)
    if closable:
        close = Ptr()
        invoke(interface, 0, c.c_char_p(UUID(CLOSABLE).bytes_le), c.pointer(close))
        stack.callback(invoke, close, 2)
        stack.callback(invoke, close, 6)  # IClosable::Close
    return interface


def factory(stack, runtime, name, iid):
    name = "Windows.Graphics.Capture." + name
    result, string = Ptr(), Ptr()
    check(runtime.WindowsCreateString(c.c_wchar_p(name), len(name), c.byref(string)))
    try:
        check(runtime.RoGetActivationFactory(string, c.c_char_p(UUID(iid).bytes_le), c.byref(result)))
    finally:
        runtime.WindowsDeleteString(string)
    return manage(stack, result)


def device(stack, d3d):
    native, dxgi, projected = Ptr(), Ptr(), Ptr()
    # Hardware only, BGRA support, SDK version 7.
    check(d3d.D3D11CreateDevice(None, 1, None, 0x20, None, 0, 7, c.byref(native), None, None))
    manage(stack, native)
    invoke(native, 0, c.c_char_p(UUID(DXGI_DEVICE).bytes_le), c.pointer(dxgi))
    manage(stack, dxgi)
    check(d3d.CreateDirect3D11DeviceFromDXGIDevice(dxgi, c.byref(projected)))
    manage(stack, projected)
    result = Ptr()
    invoke(projected, 0, c.c_char_p(UUID(DIRECT3D_DEVICE).bytes_le), c.pointer(result))
    return manage(stack, result, closable=True)


def size_of(interface, slot):
    size = Size()
    invoke(interface, slot, c.pointer(size))
    return size.width, size.height


def emit(name, value):
    print(json.dumps([name, value]), flush=True)


def pump():
    msg = w.MSG()
    while user.PeekMessageW(c.byref(msg), None, 0, 0, 1):
        user.TranslateMessage(c.byref(msg))
        user.DispatchMessageW(c.byref(msg))


class QueueOptions(c.Structure):
    _fields_ = [("size", w.DWORD), ("type", Int), ("apartment", Int)]


def close_queue(controller):
    with ExitStack() as stack:
        action, info = Ptr(), Ptr()
        invoke(controller, 7, c.pointer(action))  # ShutdownQueueAsync
        manage(stack, action)
        iid = UUID("00000036-0000-0000-c000-000000000046").bytes_le
        invoke(action, 0, c.c_char_p(iid), c.pointer(info))
        manage(stack, info)
        status = Int()
        while not status.value:
            pump()
            invoke(info, 7, c.pointer(status))  # IAsyncInfo::Status
            sleep(.001)
        if status.value != 1:
            raise OSError("dispatcher did not shut down")


def dispatcher(stack):
    runtime = c.WinDLL("combase")
    check(runtime.RoInitialize(0))  # RO_INIT_SINGLETHREADED
    stack.callback(runtime.RoUninitialize)
    controller = Ptr()
    options = QueueOptions(c.sizeof(QueueOptions), 2, 0)  # DQTYPE_THREAD_CURRENT
    check(c.WinDLL("CoreMessaging").CreateDispatcherQueueController(options, c.byref(controller)))
    manage(stack, controller)
    stack.callback(close_queue, controller)
    pump()
    return runtime


def verify_player(request, process, kernel, user, running):
    path = c.create_unicode_buffer(32768)
    length = w.DWORD(len(path))
    if not kernel.QueryFullProcessImageNameW(Ptr(process), 0, path, c.byref(length)):
        raise ValueError("cannot inspect player path")
    if (Path(path.value) != Path(request["exe"])
            or Path(path.value).name.lower() not in ("starfall.exe", "starport.exe")):
        raise ValueError("wrong player executable")
    if not running():
        raise ValueError("player is not the visible foreground owner")
    # The pack apphost has its own class. desktop._Desktop.lookup targets
    # the older NovaLibraryD3D12 player and cannot identify a pack HWND.
    name = c.create_unicode_buffer(256)
    if (not user.GetClassNameW(Ptr(request["hwnd"]), name, len(name))
            or name.value != "Nova.Application.Surface"):
        raise ValueError("unexpected player window class")


def record(request):
    """Use the helper's own STA and message queue. EOF means the owner has stopped."""
    import msvcrt
    sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "acceptance"))
    from desktop import _Desktop
    api = _Desktop()
    pipe = Ptr(msvcrt.get_osfhandle(sys.stdin.fileno()))
    kernel = c.WinDLL("kernel32")
    hwnd, pid, size = request["hwnd"], request["pid"], tuple(request["size"])

    def connected():
        return kernel.PeekNamedPipe(pipe, None, 0, None, None, None) and api.owned(hwnd, pid)

    def running():
        return connected() and api.visible(hwnd) and not api.iconic(hwnd) and api.foreground() == hwnd

    with ExitStack() as stack:
        old = api.awareness(-4)
        if not old:
            raise OSError("DPI context")
        stack.callback(api.awareness, old)
        process = api.open(0x1000, False, pid)  # PROCESS_QUERY_LIMITED_INFORMATION
        if not process:
            raise ValueError("missing player process")
        stack.callback(api.close, process)
        verify_player(request, process, kernel, user, running)
        emit("phase", "STA dispatcher")
        runtime = dispatcher(stack)
        item_factory = factory(stack, runtime, "GraphicsCaptureItem", ITEM_INTEROP)
        pools = factory(stack, runtime, "Direct3D11CaptureFramePool", POOL_STATICS2)
        item, pool, session = Ptr(), Ptr(), Ptr()
        emit("phase", "CreateForWindow")
        if not running():
            raise ValueError("wrong player HWND at capture setup")
        invoke(item_factory, 3, Ptr(hwnd), c.c_char_p(UUID(ITEM).bytes_le), c.pointer(item))
        manage(stack, item)
        if size_of(item, 7) != size:
            raise ValueError("unexpected capture item size")
        emit("phase", "CreateFreeThreaded")
        projected = device(stack, c.WinDLL("d3d11"))
        invoke(pools, 6, projected, Int(87), Int(4), Size(*size), c.pointer(pool))
        manage(stack, pool, closable=True)
        invoke(pool, 10, item, c.pointer(session))
        manage(stack, session, closable=True)
        if not running():
            raise ValueError("wrong player HWND before StartCapture")
        emit("phase", "StartCapture")
        emit("startNs", perf_counter_ns())
        invoke(session, 6)
        emit("phase", "TryGetNextFrame")
        paused = False
        while connected():
            pump()
            if not running():
                if not paused and connected():
                    emit("focusLostNs", perf_counter_ns())
                paused = True
                sleep(.005)
                continue
            paused = False
            frame = Ptr()
            invoke(pool, 7, c.pointer(frame))
            if not frame:
                sleep(.001)
                continue
            with ExitStack() as frame_stack:
                manage(frame_stack, frame, closable=True)
                timestamp = c.c_int64()
                invoke(frame, 7, c.pointer(timestamp))  # SystemRelativeTime, 100 ns units
                observed = perf_counter_ns()
                if size_of(frame, 8) != size:
                    raise ValueError("player size changed")
                emit("frame", [timestamp.value * 100, observed])
        if kernel.PeekNamedPipe(pipe, None, 0, None, None, None):
            emit("interruptNs", perf_counter_ns())
        emit("phase", "Close")


if __name__ == "__main__":
    user = c.WinDLL("user32")
    try:
        record(json.loads(sys.stdin.buffer.readline()))
        emit("phase", "Closed")
    except Exception as error:
        emit("error", str(error))
        raise SystemExit(1)
