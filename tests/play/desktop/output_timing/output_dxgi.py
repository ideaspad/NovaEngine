"""DXGI 1.2 frame metadata only. The desktop resource is only ever Released."""
from contextlib import ExitStack, contextmanager
import ctypes as c
from time import perf_counter_ns
from uuid import UUID


Ptr, U32, I32 = c.c_void_p, c.c_uint32, c.c_int32
NOT_FOUND = 0x887A0002
WAIT_TIMEOUT = 0x887A0027
FACTORY1 = UUID("770aae78-f26f-4dba-a829-253c83d1b387").bytes_le
OUTPUT1 = UUID("00cddea8-939b-4b83-a340-a685226666cc").bytes_le


class Rect(c.Structure):
    _fields_ = [(key, I32) for key in ("left", "top", "right", "bottom")]

    def coords(self):
        return self.left, self.top, self.right, self.bottom


class Output(c.Structure):
    _fields_ = [("name", c.c_uint16 * 32), ("rect", Rect), ("attached", I32),
                ("rotation", I32), ("monitor", Ptr)]


class Info(c.Structure):
    # Keep pointer position opaque. No pointer coordinates or shapes are inspected.
    _fields_ = [("present", c.c_int64), ("mouse", c.c_int64), ("accumulated", U32),
                ("coalesced", I32), ("protected", I32), ("unused", I32 * 3),
                ("metadata", U32), ("shape", U32)]


def check(hr):
    if hr:
        raise OSError(f"DXGI HRESULT 0x{hr & 0xffffffff:08x}")


def invoke(obj, slot, *args, expected=None):
    if not obj:
        raise ValueError("missing COM object")
    table = c.cast(obj, c.POINTER(c.POINTER(Ptr)))[0]
    call = c.WINFUNCTYPE(U32, Ptr, *(type(arg) for arg in args))(table[slot])
    hr = call(obj, *args)
    if slot != 2 and hr != expected:
        check(hr)
    return hr


def manage(stack, obj):
    if not obj:
        raise ValueError("missing DXGI resource")
    stack.callback(invoke, obj, 2)
    return obj


def on_output(client, output):
    x, y, r, b = client
    left, top, right, bottom = output
    if left <= x < r <= right and top <= y < b <= bottom:
        return x - left, y - top, r - left, b - top
    return None


@contextmanager
def duplicate(client):
    """Select the attached, unrotated output fully containing this physical client."""
    dxgi, d3d = c.WinDLL("dxgi"), c.WinDLL("d3d11")
    with ExitStack() as stack:
        factory = Ptr()
        check(dxgi.CreateDXGIFactory1(c.c_char_p(FACTORY1), c.byref(factory)))
        manage(stack, factory)
        for a in range(32):
            adapter = Ptr()
            if invoke(factory, 12, U32(a), c.pointer(adapter), expected=NOT_FOUND):
                break
            manage(stack, adapter)
            for index in range(32):
                output = Ptr()
                if invoke(adapter, 7, U32(index), c.pointer(output), expected=NOT_FOUND):
                    break
                manage(stack, output)
                desc = Output()
                invoke(output, 7, c.pointer(desc))
                local = on_output(client, desc.rect.coords())
                if not desc.attached or local is None:
                    continue
                if desc.rotation != 1:
                    raise ValueError("unverified output rotation")
                extended, device, stream = Ptr(), Ptr(), Ptr()
                invoke(output, 0, c.c_char_p(OUTPUT1), c.pointer(extended))
                manage(stack, extended)
                check(d3d.D3D11CreateDevice(adapter, 0, None, 0x20, None, 0, 7, c.byref(device), None, None))
                manage(stack, device)
                invoke(extended, 22, device, c.pointer(stream))  # IDXGIOutput1::DuplicateOutput
                manage(stack, stream)
                yield stream, local
                return
    raise ValueError("player spans outputs or has no attached output")


@contextmanager
def acquire(stream):
    # Bounded wait so the capture can stop before the player is closed.
    info, resource = Info(), Ptr()
    if invoke(stream, 8, U32(20), c.pointer(info), c.pointer(resource), expected=WAIT_TIMEOUT):
        yield None
        return
    received = perf_counter_ns()
    with ExitStack() as stack:
        stack.callback(invoke, stream, 14)  # ReleaseFrame, including on validation failure.
        manage(stack, resource)
        yield info, received


def dirty(stream, capacity):
    """Only update coordinates. Caller discards all rectangles unrelated to the client."""
    if not 0 < capacity <= 1 << 20:
        raise ValueError("missing or oversized desktop metadata")
    rects = (Rect * ((capacity + 15) // 16))()
    required = U32()
    invoke(stream, 9, U32(capacity), c.cast(rects, c.POINTER(Rect)), c.pointer(required))
    if required.value > capacity or required.value % c.sizeof(Rect):
        raise ValueError("inconsistent dirty-rectangle size")
    if required.value != capacity:
        return None  # possible move records
    return (r.coords() for r in rects)
