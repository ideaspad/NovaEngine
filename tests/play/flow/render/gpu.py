"""Compare a real pack and preview one texture slot at a time. Requires Windows-GPU."""
from __future__ import annotations

import argparse
from contextlib import contextmanager
import ctypes as c
from ctypes import wintypes as w
from hashlib import sha256
import json
import os
from pathlib import Path
import struct
import subprocess
import sys
from time import monotonic


HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
from verify import ROOT, digest, envelope, pins, require
sys.path.insert(0, str(ROOT / "tests/play/acceptance"))
from desktop import _Desktop, _bind, _ok, _ppm


GAMES = ("Starfall", "Starport")
PROFILES = ("preview", "pack")
TILE = 96
SIDE = 4 * TILE
SIZE = SIDE, SIDE


class Receipt(c.Structure):
    _fields_ = [(key, c.c_uint64) for key in ("frame", "device", "epoch", "completion")] + [
        (key, c.c_uint32) for key in ("vendor", "adapter", "records", "drawCalls", "submitted", "readback", "presented")]


def save(path, item):
    with path.open("x", encoding="utf-8") as target:
        json.dump(item, target, ensure_ascii=False, indent=2)


def canvas(count):
    # The first sixteen records each fill one disjoint square. The long case
    # adds overlapping tints with fractional offsets and two shear directions.
    rows = []
    for i in range(count):
        slot = i % 16
        x, y = TILE * (slot % 4), TILE * (slot // 4)
        matrix = (TILE, 0, x, 0, TILE, y) if i < 16 else (55, 4, x + i % 7 + .3, -7, 29, y + i % 37 + .1)
        rows.append(struct.pack("<6f4I", *matrix, 0xffffffff if i < 16 else 0x794cce82, i, slot, i + 1))
    return b"".join(rows)


@contextmanager
def window():
    desktop = _Desktop()
    user = c.WinDLL("user32", use_last_error=True)
    make = _bind(user, "CreateWindowExW", w.HWND, w.DWORD, w.LPCWSTR, w.LPCWSTR, w.DWORD,
                 *[c.c_int] * 4, w.HWND, w.HMENU, w.HINSTANCE, w.LPVOID)
    destroy = _bind(user, "DestroyWindow", w.BOOL, w.HWND)
    peek = _bind(user, "PeekMessageW", w.BOOL, c.POINTER(w.MSG), w.HWND, w.UINT, w.UINT, w.UINT)
    dispatch = _bind(user, "DispatchMessageW", c.c_ssize_t, c.POINTER(w.MSG))
    awareness = _ok(desktop.awareness(-4))
    stamp = desktop.input_stamp()
    hwnd = None
    try:
        area = w.RECT()
        _ok(desktop.area(0x30, 0, c.byref(area), 0))
        require(area.right - area.left >= SIDE and area.bottom - area.top >= SIDE, "desktop too small")
        # WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, WS_POPUP | SS_NOTIFY.
        hwnd = _ok(make(0x08000080, "STATIC", "", 0x80000100, area.left, area.top,
                        *SIZE, None, None, None, None))
        _ok(desktop.move(hwnd, None, area.left, area.top, *SIZE, 0x250))
        origin = desktop.placement(hwnd, area, SIZE)
        _ok(desktop.move(hwnd, None, *origin, *SIZE, 0x250))

        def visible():
            msg = w.MSG()
            while peek(c.byref(msg), hwnd, 0, 0, 1):
                require(msg.message not in (0x10, 0x02, 0x12), "client interrupted")
                dispatch(c.byref(msg))
            require(stamp is not None and stamp == desktop.input_stamp(), "desktop input changed")
            require(desktop.owned(hwnd, os.getpid()) and desktop.foreground() != hwnd and
                    desktop.visible(hwnd) and not desktop.iconic(hwnd) and desktop.geometry(hwnd) == (origin, SIZE),
                    "test client unavailable")
            desktop.unobscured(hwnd, origin, SIZE)

        def capture(raw):
            visible()
            require(desktop.flush() == 0, "DWM did not flush")
            visible()
            _, bgra = desktop.pixels(origin, SIZE)
            visible()
            expected = bytearray(SIDE * SIDE * 3)
            for i in range(3):
                expected[i::3] = raw[i::4]
            require(_ppm(SIZE, bgra).endswith(expected), "visible client differs from GPU")
            return _ppm(SIZE, bgra)

        visible()
        yield hwnd, capture
    finally:
        if hwnd:
            _ok(destroy(hwnd))
        _ok(desktop.awareness(awareness))


def bind(path, preview):
    dll = c.CDLL(str(path), winmode=0x900)  # LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | SYSTEM32
    u, b = c.c_uint32, c.c_void_p
    _bind(dll, "LiveOpen", u, w.HWND, u, u, w.LPCWSTR, c.c_char_p, c.c_char_p, c.c_uint64)
    _bind(dll, "ViewDraw", u, b, u, b, c.c_uint64, c.POINTER(Receipt))
    _bind(dll, "ViewClose", u)
    require(hasattr(dll, "ViewImages") == preview, "wrong profile")
    if preview:
        _bind(dll, "ViewImages", u, b, u)
    return dll


def exercise(args, game, profile, folder, content):
    preview = profile == "preview"
    branch = args.content / f"{game}-{profile}"
    art = branch / "app/art"
    files = {name[4:]: pin for name, pin in content["files"].items() if name.startswith("art/")}
    require(content["art"] == "art" and pins(art) == files, "different art installation")
    project = ROOT / "games" / game
    textures = json.loads((project / "nova.project.json").read_bytes())["textures"]
    slots = [f"{stem}.png" for stem in textures["slots"]]
    require(content["namespace"] == game.lower() and content["profile"] == profile and
            textures["firstGuid"] == content["firstGuid"], "mixed application")
    native = args.cpu / "install" / profile
    expected = json.loads((args.cpu / "surface.json").read_bytes())["profiles"][profile]["files"]
    require(pins(native) == expected, "different native installation")
    dll = bind(native / "NovaSurface.dll", preview)
    report = dict(project=game, profile=profile, files=expected, art=files, frames=[], uploads=[])
    if preview:
        require(content["slots"] == slots and set(files) == set(slots), "wrong slot declaration")
        p = [(art / file).read_bytes() for file in slots]
        q = [(project / "Assets/q" / file).read_bytes() for file in slots]
        require(all(data == (project / "Assets/p" / file).read_bytes()
                    for data, file in zip(p, slots, strict=True)), "preview not from theme p")
        # The q image differs in exactly one slot in each of the two fixtures.
        changed = [i for i in range(16) if p[i] != q[i]]
        require(len(changed) == 1, "need a one-slot variant")
        report.update(slot=changed[0], variant=sha256(q[changed[0]]).hexdigest())
    else:
        require(digest(art / "delivery.json") == content["artPin"], "different mount digest")

    def upload(images, expected_code=0):
        data = envelope(images)
        status = dll.ViewImages(data, len(data))
        require(status == expected_code, f"upload returned {status}, expected {expected_code}")
        report["uploads"].append(dict(batch=sha256(data).hexdigest(), status=status))

    with window() as (hwnd, capture):
        previous = 0
        def render(name, count=16):
            nonlocal previous
            receipt = Receipt()
            rows = canvas(count)
            buffer = c.create_string_buffer(SIDE * SIDE * 4)
            status = dll.ViewDraw(rows, count, buffer, len(buffer), c.byref(receipt))
            require(status == 0, f"ViewDraw returned {status}")
            require(receipt.completion > previous and receipt.frame == len(report["frames"]) + 1 and
                    receipt.device and receipt.epoch and receipt.vendor not in (0, 0x1414) and receipt.adapter and
                    receipt.records == count and receipt.drawCalls and
                    receipt.submitted == receipt.readback == receipt.presented == 1, "incomplete device result")
            previous = receipt.completion
            image = buffer.raw
            ppm = capture(image)
            (folder / (name + ".rgba")).write_bytes(image)
            (folder / (name + ".ppm")).write_bytes(ppm)
            report["frames"].append(dict(name=name, rows=sha256(rows).hexdigest(),
                                         receipt={key: getattr(receipt, key) for key, _ in receipt._fields_},
                                         rgba=sha256(image).hexdigest(), visible=sha256(ppm).hexdigest()))
            return image

        try:
            params = (hwnd, *SIZE, str(art), content["compatibility"].encode())
            first = int(content["firstGuid"], 16)
            if not preview:
                status = dll.LiveOpen(*params, b"0" * 64, first)
                require(600 <= status < 700 and dll.ViewClose() == 0, f"bad delivery digest returned {status}")
                report["badMount"] = status
            status = dll.LiveOpen(*params, content["artPin"].encode(), first)
            require(status == 0, f"LiveOpen returned {status}")
            if preview:
                upload([b""] * 16, 2704)
                upload(p)
            initial = render("all")
            render("max", 128)
            if preview:
                bad = list(q)
                bad[-1] = q[-1][:-1] + bytes([q[-1][-1] ^ 1])
                upload(bad, 2704)
                require(render("retained") == initial, "bad image replaced old slots")
                slot = changed[0]
                upload([q[i] if i == slot else b"" for i in range(16)])
                variant = render("variant")
                different = [i for i in range(SIDE * SIDE)
                             if initial[i * 4:i * 4 + 4] != variant[i * 4:i * 4 + 4]]
                require(different and all(i // SIDE // TILE * 4 + i % SIDE // TILE == slot for i in different),
                        "wrong texture replaced")
                report["differentPixels"] = len(different)
                upload(p)
                require(render("restored") == initial, "failed to restore original pixels")
            else:
                require(render("restored") == initial, "player did not reproduce its own frame")
        finally:
            deadline = monotonic() + 90
            status = dll.ViewClose()
            while status in (2301, 2401) and monotonic() < deadline:
                status = dll.ViewClose()
            require(status == 0 and dll.ViewClose() == 0, f"ViewClose returned {status}")
    require(pins(art) == files and pins(native) == expected, "input changed")
    save(folder / "observed.json", report)


def run(args):
    require(digest(args.cpu / "surface.json") == args.pin, "unrecognized CPU receipts")
    cases = [(game, profile) for game in GAMES for profile in PROFILES]
    if args.worker:
        name = args.worker
        game, profile = name.split("-")
        require((game, profile) in cases, "bad case")
        receipt = args.content / name / "content.json"
        require(digest(receipt) == args.content_pins[cases.index((game, profile))], "unrecognized content")
        exercise(args, game, profile, args.out / name, json.loads(receipt.read_bytes()))
        return

    require(not args.out.exists() and not any(args.out.is_relative_to(base) for base in (ROOT, args.cpu, args.content)),
            "choose a fresh external output")
    args.out.mkdir(parents=True)
    report = dict(cpu=args.pin, projectPins={}, checks={}, hardware=[], source=digest(Path(__file__)))
    for (game, profile), pin in zip(cases, args.content_pins, strict=True):
        name = f"{game}-{profile}"
        folder = args.out / name
        folder.mkdir()
        report["projectPins"][name] = pin
        with (folder / "worker.log").open("xb") as log:
            subprocess.run([sys.executable, "-I", "-B", "-S", "-X", "utf8", *sys.argv, "--worker", name],
                           env=dict(os.environ, TEMP=str(folder), TMP=str(folder)), timeout=180, check=True,
                           stdout=log, stderr=subprocess.STDOUT)
        observed = json.loads((folder / "observed.json").read_bytes())
        for frame in observed["frames"]:
            rc = frame["receipt"]
            hardware = [rc["vendor"], rc["adapter"]]
            if not report["hardware"]:
                report["hardware"] = hardware
            require(report["hardware"] == hardware, "device changed")
        report["checks"][name] = digest(folder / "observed.json")

    for game in GAMES:
        a, b = [args.out / f"{game}-{profile}" for profile in PROFILES]
        for name in ("all", "max", "restored"):
            for extension in (".rgba", ".ppm"):
                file = name + extension
                require((a / file).read_bytes() == (b / file).read_bytes(), f"{game} mismatch at {file}")
    report.update(ok=True, windows=4, frames=16, matchingPairs=6)
    save(args.out / "gpu.json", report)
    print(json.dumps(dict(report, pin=digest(args.out / "gpu.json"))))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    for key in ("cpu", "content", "out"):
        parser.add_argument("--" + key, type=lambda p: Path(p).resolve(), required=True)
    parser.add_argument("--pin", required=True)
    parser.add_argument("--content-pins", nargs=4, required=True, help="Starfall preview, pack, Starport preview, pack")
    parser.add_argument("--worker", help=argparse.SUPPRESS)
    run(parser.parse_args())
