"""Offline checks shared by the CPU and WebGL2 witnesses. No application code runs here."""
import hashlib
import json
from pathlib import PurePosixPath, PureWindowsPath
import re


def require(ok, reason):
    if not ok:
        raise RuntimeError(reason)


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def inventory(folder):
    return {p.relative_to(folder).as_posix(): digest(p) for p in sorted(folder.rglob("*")) if p.is_file()}


def read(path):
    def unique(pairs):
        result = dict(pairs)
        require(len(result) == len(pairs), "duplicate JSON key")
        return result

    def invalid(token):
        raise RuntimeError(f"invalid JSON constant {token}")

    return json.loads(path.read_text(encoding="utf-8"), object_pairs_hook=unique, parse_constant=invalid)


def write(path, data):
    path.write_text(json.dumps(data, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")


def same_json(left, right):
    # Python equality alone would allow a JSON true or 1.0 to stand in for the integer 1.
    return json.dumps(left, sort_keys=True, allow_nan=False) == json.dumps(right, sort_keys=True, allow_nan=False)


def recorded_path(name):
    require(isinstance(name, str), "missing launch path")
    path = PureWindowsPath(name) if PureWindowsPath(name).is_absolute() else PurePosixPath(name)
    require(path.is_absolute() and ".." not in path.parts, "expected absolute launch path")
    return path


def valid_digest(value):
    return isinstance(value, str) and re.fullmatch(r"[0-9a-f]{64}", value) and value != "0" * 64


def inspect(build, pin, graphics):
    require(digest(build / "built.json") == pin, "build receipt changed")
    receipt = read(build / "built.json")
    require(receipt["webgl"] is graphics and digest(build / "inputs.json") == receipt["inputs"], "wrong build")
    inputs = read(build / "inputs.json")
    require(inputs["webgl"] is graphics and set(receipt["apps"]) == {"base", "changed"},
            "expected --variant for paired runs")
    # A relocated deployment needs no compiler files. If the archives accompany it,
    # require them to match the same pin instead of ignoring a stale full build.
    for folder, key in (("archived-source", "source"), ("archived-sdk", "sdk")):
        if (build / folder).exists():
            require(inventory(build / folder) == inputs[key], "changed " + folder)
    base = receipt["apps"]["base"]
    require(base["game"] == inputs["source"]["Game.cs"], "different game")
    archives = {"runtime", "halo", "world", "world_resources", "resources", "language"}
    if graphics:
        archives.add("graphics")
    require(sorted(archives) == receipt["native"]["archives"], "native backend")
    require(re.fullmatch(r"[0-9a-f]{64}", receipt["buildId"]), "invalid build ID")
    native_files = ("native.mjs", "native.wasm", "main.js", "index.html")
    for label, item in receipt["apps"].items():
        require(item["game"] == item["staged"]["Game.cs"], "staged game mismatch")
        app = build / ("game" if label == "base" else label)
        if app.exists():
            for name, expected in item["staged"].items():
                require(not PureWindowsPath(name).anchor and ".." not in PureWindowsPath(name).parts,
                        "invalid stage file")
                require(digest(app / name) == expected, "changed staged input: " + name)
        require(item["link"]["archives"] == sorted(archives | {"web_bridge"}),
                "link graph mismatch")
        require(all(item["files"][name] == base["files"][name] for name in native_files), "native input drift")
        site = build / ("publish-" + label) / "wwwroot"
        require(inventory(site) == item["files"] and inventory(site / "pack") == inputs["pack"],
                f"deployed bytes changed: {site}")
    other = receipt["apps"]["changed"]["staged"]
    require(set(base["staged"]) == set(other) and
            [k for k in other if other[k] != base["staged"][k]] == ["Game.cs"], "unexpected variant")
    tree = build / "publish-base/wwwroot/pack"
    delivery = read(tree / "delivery.json")
    require(set(inputs["pack"]) == {"delivery.json", "catalog.json", "startup.pack", "onDemand.pack"},
            "unexpected delivery contents")
    require(digest(tree / "catalog.json") == delivery["contentRevision"] and
            re.fullmatch(r"[0-9a-f]{64}", delivery["buildId"]), "unexpected catalog or build")
    require(delivery["target"] == "web" and delivery["profile"] == "shipping" and
            type(delivery["abi"]) is int and delivery["abi"] == 3,
            "wrong resource target")
    return receipt, delivery


def validate(lines, managed, changed, hardware, build_id, delivery, *, damaged=False):
    """Require every callback and submission exactly once in application order."""
    def positive(value, bits=64):
        require(value.isascii() and len(value) <= 20 and 0 < int(value) < 1 << bits, "bad integer width")
        return int(value)

    rows = iter(lines)

    def take(pattern):
        line = next(rows, "")
        match = re.fullmatch(pattern, line)
        require(match, f"expected {pattern[:120]}, got {line[:180]}")
        return match.groups()

    if managed:
        take(r"GAME runtime=10\.0\.\d+ arch=Wasm build=" + build_id)
    take(f"HOST managed={int(managed)} graphics={int(hardware)} build={build_id}")
    if damaged:
        take("REJECT mount=4")  # Status::Invalid for the one-byte manifest edit.
        take("STOP released=1 sources=0")
        take("FINAL released=1 status=11")
        take("EXIT status=11 ticks=3")
        require(next(rows, None) is None, "output after rejection")
        return dict(rejected=4, releases=1)

    def capture(hex_data, alpha):
        pixels = bytes.fromhex(hex_data)
        red = bytes([alpha, 0, 0, 255])
        black = bytes([0, 0, 0, 255])
        expected = (red * 16 + black * 48) * 16 + black * (64 * 16)
        if pixels != expected:
            pos = next(i for i, (a, b) in enumerate(zip(pixels, expected, strict=True)) if a != b)
            raise RuntimeError(f"pixel ({pos // 4 % 64}, {pos // 256}) channel {pos % 4} "
                               f"{pixels[pos]} != {expected[pos]}")
        return hashlib.sha256(pixels).hexdigest()

    epochs, registrations = set(), set()
    captures, draws = [], []
    for generation in range(2):
        slot, epoch, registration = take(r"START id=([1-9]\d*) generation=([1-9]\d*) registration=([1-9]\d*) "
                                         f"retired={generation}")
        require((slot, epoch) not in epochs and registration not in registrations, "duplicate generation")
        positive(slot, 32)
        positive(epoch, 32)
        positive(registration)
        epochs.add((slot, epoch))
        registrations.add(registration)
        take("FRAME id=1 closed=1 submitted=0")
        mount = None
        previous = 0
        gpu = None
        for source in (1, 2):
            frame = source + 1
            alpha = 255 if source == 2 else (128 if changed else 64)
            bits = "3f800000" if source == 2 else ("3f000000" if changed else "3e800000")
            serial, = take(fr"VALUE source={source} frame={frame} serial=([1-9]\d*) bits={bits} alpha={alpha}")
            value = positive(serial)
            require(value > previous, "ticket order")
            previous = value
            if hardware:
                device, device_epoch, fence, pixels = take(
                    fr"GPU device=([1-9]\d*) frame={frame} first=2 epoch=([1-9]\d*) fence=([1-9]\d*) "
                    fr"presented={source} pixels=([0-9a-f]{{16384}})")
                token = positive(device), positive(device_epoch), positive(fence)
                require(not gpu or (token[:2] == gpu[:2] and token[2] > gpu[2]), "queue order")
                gpu = token
                captures.append(capture(pixels, alpha))
            else:
                take(f"CPU frame={frame} records=1 rgba=ffffff{alpha:02x} texel=ff0000ff")
            current, = take(fr"DRAW id={slot} generation={epoch} frame={frame} source={source} submission={source} "
                 fr"mount=([1-9]\d*) device=0 alpha={alpha} revision={delivery['contentRevision']} "
                 f"contentBuild={delivery['buildId']}")
            current = positive(current)
            require(mount is None or current == mount, "mount changed inside one generation")
            mount = current
            take(f"FRAME id={frame} closed=1 submitted=1")
            draws.append([source, frame, alpha])
        take("STOP released=1 sources=0")
    take("FINAL released=2 status=0")
    ticks, = take(r"EXIT status=0 ticks=([1-9]\d*)")
    require(12 <= positive(ticks, 32) <= 900, "incomplete ticks")
    take("NovaHaloRender OK")
    require(next(rows, None) is None, "trailing output")
    return dict(draws=draws, frames=6, releases=2, ticks=int(ticks), images=captures)
