"""Offline same-device check of the five StarlightShop gameplay recordings."""
from hashlib import sha256
import importlib.util
from pathlib import Path
import stat


spec = importlib.util.spec_from_file_location("shop_controls", Path(__file__).resolve().parents[1] / "run.py")
play = importlib.util.module_from_spec(spec)
spec.loader.exec_module(play)

WIDTH, HEIGHT = 960, 540
BYTES = WIDTH * HEIGHT * 4
LEFT = (110, 96, 370, 368)
RIGHT = (570, 96, 830, 368)
COUNT = (770, 31, 890, 69)
FEEDBACK = (270, 405, 670, 445)
EXTRA = ("leftDown", "left", "leftEnd", "rightDown", "right", "rightEnd", "repeatDown", "repeat")

# SHA256 of ten concatenated RGBA8 frames in PLAY_FRAMES order, signed-off
# Windows A and B controls before the C# exercise. Mode, font and DPI specific.
CONTROL = {
    "play": "349da6e219b67b227e71dc808239cdd4cfd4a649b6e1d051cd8dbe6633ce80d5",
    "play-b": "6f252c9398436f5b40c29f9f3bc505fc4afdbcd95ee5bc69098925d522df7305",
}
# New crops computed before recording from the original A artwork, independent
# NovaGlyphs CPU masks (Microsoft YaHei UI, zh-CN), straight RGBA blending and
# the twelve seed-42 centres at 125ms. All unchanged crops come directly from A.
REFERENCE = {
    "locked": "41b4730fb1820bf33d1b19ea486dcd4b8624917a4fea08dc8126a37147846721",  # 请先领取左卡
    "both": "6952f0c10f0af0db8173cd28723e9cf6822b095c69a24745a67cdeceda6e5a47",    # 两份奖励都已领取…
    "2/2": "9e1c577523cce7707eba1ed692d98962a106c84b826c51f24b3c5ac664d3a3e2",
    "leftDown": "3a9064ce281a22c3cf534ddb1f4bcfa4003ede4508595d9883ce33f7d8ac31d5",
    "leftStars": "cb3c09cb97578a031e8bf45f76c4995721563220ac3b12238cdc01ed385f0a23",
    "leftClaimed": "2ba8fc8a1aa3010430d73e53de3b619578fd75992f6af21b3647b26bf6f12134",
    "retry": "eb7fcfea38894879d298277252c09f3bf8831c4449cd4ad7bdd2fb6e00bc6bb0",
    "retryDown": "e5420537ca4b6a4aabe18629a6d271821c616b08a4a734f7f516fdabd877d386",
}

# The prior rejection marks the right card as retryable until its own success.
# 'expired' as a crop donor means the unmodified game after its first grant.
COMPOSITES = {
    "success":   ("initial",     "denied",    "initial", "locked"),
    "leftDown":  ("leftDown",    "retry",     "initial", "locked"),
    "left":      ("leftStars",   "retry",     "expired", "expired"),
    "leftEnd":   ("leftClaimed", "retry",     "expired", "expired"),
    "rightDown": ("leftClaimed", "retryDown", "expired", "expired"),
    "right":     ("leftClaimed", "success",   "2/2",     "both"),
    "rightEnd":  ("leftClaimed", "expired",   "2/2",     "both"),
}


def series(folder, names):
    doc = play.decode((folder / "play.json").read_bytes())
    if doc["width"] != WIDTH or doc["height"] != HEIGHT or [r["name"] for r in doc["frames"]] != list(names):
        raise ValueError("unexpected play dimensions or frame order")
    result = {}
    digest = sha256()
    for row, name in zip(doc["frames"], names, strict=True):
        path = folder / (name + ".rgba")
        info = path.lstat()
        if (row["file"] != path.name or not stat.S_ISREG(info.st_mode) or info.st_size != BYTES
                or getattr(info, "st_file_attributes", 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT):
            raise ValueError(f"invalid readback {name}")
        with path.open("rb") as stream:
            image = stream.read(BYTES + 1)
        if len(image) != BYTES or sha256(image).hexdigest() != row["sha256"]:
            raise ValueError(f"incorrect bytes {name}")
        digest.update(image)
        result[name] = image
    return result, digest.hexdigest()


def exact(label, expected, actual):
    if expected != actual:
        if len(expected) != len(actual):
            raise ValueError(f"{label}: size mismatch")
        n = next(i for i, pair in enumerate(zip(expected, actual)) if pair[0] != pair[1])
        i = n // 4 * 4
        raise ValueError(f"{label}: ({i//4%WIDTH},{i//4//WIDTH}) "
                         f"{expected[i:i+4].hex()} != {actual[i:i+4].hex()}")


def bounds(box):
    x, y, r, b = box
    for j in range(y, b):
        yield slice((j*WIDTH+x)*4, (j*WIDTH+r)*4)


def crop(image, box):
    return b"".join(image[s] for s in bounds(box))


def composite(name, source, actual):
    other = bytearray(actual)
    for key, area in zip(COMPOSITES[name], (LEFT, RIGHT, COUNT, FEEDBACK), strict=True):
        expected = REFERENCE[key] if key in REFERENCE else sha256(crop(source[key], area)).hexdigest()
        actual_hash = sha256(crop(actual, area)).hexdigest()
        if actual_hash != expected:
            raise ValueError(f"{name}: expected {key} in {area}, got {actual_hash}")
        for s in bounds(area):
            other[s] = source["initial"][s]
    exact(name + " background", source["initial"], other)


def stars(frames, name, end, side):
    a, b = frames[name], frames[end]
    button = (180, 238, 300, 302) if side == "left" else (660, 238, 740, 302)
    changed = 0
    masked = bytearray(a)
    for s in bounds(button):
        changed += sum(a[i:i+4] != b[i:i+4] for i in range(s.start, s.stop, 4))
        masked[s] = b[s]
    exact(name + " outside button", b, masked)
    if changed != (145 if side == "left" else 80):
        raise ValueError(f"{side}: unexpected visible star coverage {changed}")
    return changed


def verify(root: Path) -> dict:
    """Return stable counts and hashes, failing closed even with python -O."""
    try:
        root = Path(root)
        names = play.PLAY_FRAMES
        pins = {}

        def read(run):
            order = (*names[:8], *EXTRA, *names[8:]) if run == "sequence" else names
            frames, pins[run] = series(root / run / "evidence", order)
            if run in CONTROL and pins[run] != CONTROL[run]:
                raise ValueError(f"{run}: original control drifted")
            return frames

        original = read("play")
        read("play-b")
        variant = play.play_pair(root)
        restored = read("restored")
        for name in names:
            exact("restored " + name, original[name], restored[name])
        del restored
        gated = read("gated")
        for name in names:
            if name not in ("success", "expired"):
                exact("gated " + name, original[name], gated[name])
        composite("success", original, gated["success"])
        exact("rejection emitted stars", gated["success"], gated["expired"])
        sequence = read("sequence")
        for name in names:
            exact("sequence " + name, gated[name], sequence[name])
        for name in EXTRA[:-2]:
            composite(name, original, sequence[name])
        for name in EXTRA[-2:]:
            exact(name, sequence["rightEnd"], sequence[name])
        return dict(frames=5*len(names) + len(EXTRA), series=pins, variant=variant,
                    originalStars=stars(original, "success", "expired", "right"),
                    leftStars=stars(sequence, "left", "leftEnd", "left"),
                    rightStars=stars(sequence, "right", "rightEnd", "right"),
                    rejected=0, repeated=0)
    except (KeyError, IndexError, OSError, TypeError, AttributeError) as exc:
        raise ValueError(f"invalid play image evidence: {exc}") from exc
