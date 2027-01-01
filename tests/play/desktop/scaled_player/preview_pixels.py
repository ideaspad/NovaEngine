"""Scaled Starport preview adapter, without activating its HWND or sending input."""
import argparse
import ctypes as c
from ctypes import wintypes as w
import json
import os
from pathlib import Path
from runpy import run_path
import struct
import sys
from time import monotonic
from types import SimpleNamespace

HERE = Path(__file__).resolve().parent
PACK = HERE / "pixels.py"
pixels = SimpleNamespace(**run_path(str(PACK)))
VERIFY = pixels.DRIVER.with_name("verify.py")
guard, disk, sha = pixels.guard, pixels.disk, pixels.sha
W, H = pixels.W, pixels.H
SLOTS = [f"{i:02}.png" for i in range(16)]
REJECTIONS = [[W - 1, H, 803], [W, H * 2, 803]]
MODULES = ("NovaSurface.dll", "NovaDirectPreview.dll")
RECEIPT = {"frame", "device", "epoch", "completion", "vendor", "adapter",
           "records", "drawCalls", "submitted", "readback", "presented"}


def canonical(value):
    return json.dumps(value, sort_keys=True, separators=(",", ":"), allow_nan=False).encode() + b"\n"


def inventory(app):
    result = {}
    for item in app.rglob("*"):
        guard(item.resolve(strict=True) == item, "redirected installation")
        if item.is_file():
            result[item.relative_to(app).as_posix()] = disk(item)
    return result


def checked_build(build, pin):
    raw = (build / "build.json").read_bytes()
    guard(sha(raw) == pin, "unexpected build")
    data = json.loads(raw)
    guard(data["schema"] == "nova.application.build.v1" and data["business"] == "A"
          and data["name"] == "Starport" and data["project"] == "starport"
          and data["target"] == "windows-x64" and data["backend"] == "D3D12"
          and data["profile"] == "preview", "wrong preview build")
    app = build / "app"
    files = inventory(app)
    guard(files == data["files"] and all(name in files for name in MODULES), "wrong app files")
    cfg = data["configuration"]
    guard(cfg == json.loads((app / "application.json").read_bytes())
          and (cfg["project"], cfg["profile"], cfg["width"], cfg["height"]) == ("starport", "preview", W, H)
          and cfg["sdkId"] == data["sdkPin"] and cfg["art"] == "art", "wrong preview configuration")
    # Pin both order and membership. Sorting a substituted list of slot names
    # when computing artPin cannot establish the order consumed by ViewImages.
    art = {name[4:]: digest for name, digest in files.items() if name.startswith("art/")}
    guard(cfg["slots"] == SLOTS and set(art) == set(SLOTS)
          and all(art[name] == data["inputs"]["Assets/p/" + name] for name in SLOTS), "wrong slots")
    guard(sha(canonical(art)) == cfg["artPin"], "wrong preview art digest")
    images = [(app / "art" / name).read_bytes() for name in SLOTS]
    guard([sha(image) for image in images] == [art[name] for name in SLOTS], "changed images")
    # Independently reconstruct the little-endian prefix for each installed slot.
    batch = b"".join(struct.pack("<I", len(image)) + image for image in images)
    identity = dict(preview=pin, surface=files[MODULES[0]], directPreview=files[MODULES[1]],
                    artPin=cfg["artPin"], upload=sha(batch), script=disk(Path(__file__)),
                    scale=disk(PACK), caseDriver=disk(pixels.DRIVER), verify=disk(VERIFY),
                    desktop=disk(pixels.DESKTOP), canvas=[W, H], client=list(pixels.SIZE), phase=[0, 0])
    return app, cfg, images, identity

def loaded(gpu, lib, app):
    kernel = c.WinDLL("kernel32", use_last_error=True)
    handle = gpu._bind(kernel, "GetModuleHandleW", w.HMODULE, w.LPCWSTR)
    filename = gpu._bind(kernel, "GetModuleFileNameW", w.DWORD, w.HMODULE, w.LPWSTR, w.DWORD)
    hashes = {}
    for name in MODULES:
        module = gpu._ok(handle(name))
        guard(name != MODULES[0] or module == lib._handle, "different surface handle")
        buf = c.create_unicode_buffer(32768)
        guard(0 < filename(module, buf, len(buf)) < len(buf), "missing module path")
        path = Path(buf.value).resolve(strict=True)
        guard(path == app / name, "different loaded module")
        hashes[name] = disk(path)
    return hashes


def checked_frame(number, name, count, previous, meta, raw, screen):
    guard(set(meta) == {"code", "receipt"} and type(meta["code"]) is int
          and set(meta["receipt"]) == RECEIPT, "wrong receipt fields")
    pixels.check_receipt(meta, previous, number, count)
    return dict(name=name, rows=sha(pixels.draw_rows(count)), rgba=sha(raw), screen=sha(screen),
                receipt=meta["receipt"], **pixels.compare(raw, screen))


def live(args):
    guard(os.name == "nt" and args.exclusive_desktop, "reserve the desktop and GPU before live mode")
    app, cfg, images, identity = checked_build(args.build, args.pin)
    guard(not args.out.exists() and not args.out.is_relative_to(pixels.ROOT)
          and not args.out.is_relative_to(args.build), "use a fresh external output")
    args.out.mkdir(parents=True)
    os.environ.update(TEMP=str(args.out), TMP=str(args.out))
    sys.path.insert(0, str(pixels.DRIVER.parent))
    import gpu
    guard(Path(gpu.__file__).resolve() == pixels.DRIVER and
          Path(sys.modules["verify"].__file__).resolve() == VERIFY and
          Path(sys.modules["desktop"].__file__).resolve() == pixels.DESKTOP, "bad driver imports")
    lib = gpu.bind(app / MODULES[0], True)
    batch = gpu.envelope(images)
    guard(sha(batch) == identity["upload"], "unexpected texture batch")
    frames, rejected = [], []
    with pixels.client(gpu) as (hwnd, screen):
        def start(width, height):
            return lib.LiveOpen(hwnd, width, height, str(app / cfg["art"]), cfg["compatibility"].encode(),
                                cfg["artPin"].encode(), int(cfg["firstGuid"], 16))

        try:
            for width, height, expected in REJECTIONS:
                status = start(width, height)
                guard(status == expected and lib.ViewClose() == 0, f"invalid grid status {status}")
                rejected.append([width, height, status])
            opened = start(W, H)
            guard(opened == 0, f"LiveOpen failed {opened}")
            modules = loaded(gpu, lib, app)
            uploaded = lib.ViewImages(batch, len(batch))
            guard(uploaded == 0, f"ViewImages failed {uploaded}")
            previous = 0
            for number, (name, count) in enumerate(pixels.PLAN, 1):
                receipt = gpu.Receipt()
                target = c.create_string_buffer(W * H * 4)
                status = lib.ViewDraw(pixels.draw_rows(count), count, target, len(target), c.byref(receipt))
                meta = dict(code=status, receipt={k: getattr(receipt, k) for k, _ in receipt._fields_})
                pixels.save(args.out / (name + ".json"), meta)
                guard(status == 0, f"ViewDraw failed {status}")
                raw, client = target.raw, screen()
                (args.out / (name + ".rgba")).write_bytes(raw)
                (args.out / (name + ".ppm")).write_bytes(client)
                row = checked_frame(number, name, count, previous, meta, raw, client)
                frames.append(row)
                previous = receipt.completion
                print(name, row["pixels"], row["differences"], flush=True)
            guard(loaded(gpu, lib, app) == modules, "loaded modules changed")
        finally:
            deadline = monotonic() + 40
            status = lib.ViewClose()
            while status in (2301, 2401) and monotonic() < deadline:
                status = lib.ViewClose()
            guard(status == 0 and lib.ViewClose() == 0, f"close failed {status}")
    report = args.out / "pixels.json"
    pixels.save(report, dict(identity, loaded=modules, uploadStatus=uploaded, rejectedGrids=rejected, frames=frames))
    return replay(args, disk(report))

def replay(args, pin):
    raw = (args.out / "pixels.json").read_bytes()
    guard(pin and sha(raw) == pin, "unknown capture")
    _, _, _, identity = checked_build(args.build, args.pin)
    report = json.loads(raw)
    frames = report.pop("frames")
    modules = {MODULES[0]: identity["surface"], MODULES[1]: identity["directPreview"]}
    expected = dict(identity, loaded=modules, uploadStatus=0, rejectedGrids=REJECTIONS)
    guard(canonical(report) == canonical(expected), "preview identity or installation mismatch")
    previous = 0
    for number, ((name, count), row) in enumerate(zip(pixels.PLAN, frames, strict=True), 1):
        meta = json.loads((args.out / (name + ".json")).read_bytes())
        raw = (args.out / (name + ".rgba")).read_bytes()
        client = (args.out / (name + ".ppm")).read_bytes()
        actual = checked_frame(number, name, count, previous, meta, raw, client)
        guard(canonical(actual) == canonical(row), "changed " + name)
        previous = meta["receipt"]["completion"]
    first, second, restored = frames
    for key in ("device", "epoch", "vendor", "adapter"):
        guard(len({row["receipt"][key] for row in frames}) == 1, "different GPU or epoch")
    for key in ("rgba", "screen"):
        guard(first[key] == restored[key] != second[key], "static or unstable " + key)
    return dict(pin=pin, preview=args.pin, surface=identity["surface"], directPreview=identity["directPreview"],
                frames=3, checked=3 * pixels.SIZE[0] * pixels.SIZE[1], differences=0, rejectedPhases=9,
                displayTiming=None, opticalTiming=None)


def main():
    parser = argparse.ArgumentParser(allow_abbrev=False)
    parser.add_argument("mode", choices=("cpu", "live", "replay"))
    parser.add_argument("--build", type=Path, required=True)
    parser.add_argument("--pin", required=True)
    parser.add_argument("--out", type=Path)
    parser.add_argument("--exclusive-desktop", action="store_true")
    parser.add_argument("--pixels-pin")
    args = parser.parse_args()
    args.build = args.build.resolve(strict=True)
    if args.mode == "cpu":
        _, _, _, identity = checked_build(args.build, args.pin)
        result = dict(identity, fixture="CPU-only", frames=0)
    else:
        guard(args.out is not None, "external output required")
        args.out = args.out.resolve()
        result = live(args) if args.mode == "live" else replay(args, args.pixels_pin)
    print(json.dumps(result, sort_keys=True))


if __name__ == "__main__":
    main()
