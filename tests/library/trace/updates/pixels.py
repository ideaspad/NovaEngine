"""Offline checks for the original submission, raw image reply and exported update PNG."""

from functools import lru_cache
import importlib.util
from pathlib import Path
import re
import sys
import zlib


def _base_verifier():
    """Share the independent 01 decoder with the verifier, never the CLI's PNG writer."""
    path = Path(__file__).resolve().parents[1] / "verify.py"
    name = "nova_trace_verify_base"
    if name in sys.modules:
        module = sys.modules[name]
        if Path(module.__file__).resolve() != path:
            raise ImportError("wrong trace verifier")
        return module
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    sys.modules[name] = module
    try:
        spec.loader.exec_module(module)
    except BaseException:
        del sys.modules[name]
        raise
    return module


_base = _base_verifier()
require = _base.require
match = _base.match
sha = _base.sha
WIDTH, HEIGHT = 64, 32
BLACK, RED, GREEN = (bytes.fromhex(c) for c in ("000000ff", "ff0000ff", "00ff00ff"))
COLORS = {"A": (RED, RED), "B": (GREEN, GREEN), "P": (RED, RED), "Q": (RED, GREEN)}
COUNTS = {"both": 2, "overlay": 2, "main": 1, "none": 0}
DIGESTS = ("buildId", "contentRevision", "delivery", "sourceMap")
HISTORY = ("hFrame", "hSubmission", "hTarget", "hTargetGen", "hDevice", "hEpoch", "hValue")


@lru_cache(maxsize=12)
def _reference(version, scene):
    # The sampled one-texel slice fills each 16x16 sprite. All other pixels are opaque black.
    require(version in COLORS and scene in ("both", "main", "overlay"), "expected a visible update scene")
    row = b"".join(color * 16 for color in COLORS[version][:COUNTS[scene]])
    plain = (row + BLACK * (WIDTH - len(row) // 4)) * 16 + BLACK * (WIDTH * (HEIGHT - 16))
    if scene != "overlay":
        return plain

    # Both additional draws use the main slice even over Q's green preview.
    # First tint the 12x12 batch by 0x80808080, then composite the clipped
    # black HUD at alpha 128. The unoccluded pixels must still match exactly.
    pixels = bytearray(plain)
    left = 16 if version in ("P", "Q") else 0
    for y in range(2, 14):
        for x in range(2, 14):
            start = (y * WIDTH + left + x) * 4
            for component, original in enumerate(COLORS[version][0][:3]):
                tint = 128 if original else 0
                mixed = (128 * tint + 127 * pixels[start + component] + 127) // 255
                if 4 <= x < 12 and 4 <= y < 12:
                    mixed = (127 * mixed + 127) // 255
                pixels[start + component] = mixed
    return bytes(pixels)


def _compare(raw, reference, label):
    if raw == reference:
        return
    require(len(raw) == len(reference), f"{label}: incomplete RGBA8")
    for i, (actual, want) in enumerate(zip(raw, reference, strict=True)):
        # Match the one-code-value tolerance of V07 only on blended channels.
        if actual == want or (0 < want < 255 and abs(actual - want) == 1):
            continue
        y, x = divmod(i // 4, WIDTH)
        raise ValueError(f"{label}: pixel ({x},{y}) {'RGBA'[i % 4]}={actual}, expected {want}")


def _step(step, expected, version, scene):
    require(version in COLORS and scene in COUNTS, "unknown update fixture or display mode")
    match(step, protocol=2, role="control", result="ok", reason="none", rgba=None,
          records=[], truncated=False, next=0)
    require(type(step["run"]) is str and _base.RUN.fullmatch(step["run"]) and int(step["run"], 16),
            "invalid run")
    for key in ("id", "generation"):
        _base.uint(step[key], positive=True)
    _base.decimal(step["session"])
    _base.decimal(step["seq"])
    _base.decimal(step["report"]["frame"])
    match(step["report"], entered=True, closed=True, submitted=scene != "none", firstError=0)
    match(step["project"], visible=str(COUNTS[scene]), nested="1" if version in ("P", "Q") else "0")
    current = step["current"]
    require(current["platform"] in ("windows", "web"), "unknown platform")
    _base.decimal(current["mount"])
    for key in DIGESTS:
        require(type(current[key]) is str and _base.SHA.fullmatch(current[key]), f"invalid {key}")
    match(expected, **{k: current[k] for k in (*DIGESTS, "platform")})


def check_hidden(step: dict, *, version: str, expected: dict) -> None:
    """The none step runs the game without a submit callback. There is no black frame to read."""
    try:
        _step(step, expected, version, "none")
        match(step, frames=[])
    except (KeyError, IndexError, TypeError) as exc:
        raise ValueError(f"incomplete hidden step: {exc}") from exc


def _receipt(step, image, metadata, index, version, scene):
    _step(step, metadata["expected"], version, scene)
    _base.decimal(image["session"])
    _base.decimal(image["seq"])
    if image["session"] == step["session"]:
        require(image["role"] == step["role"] and int(image["seq"]) > int(step["seq"]),
                "readback not after this session's step")
    require(type(step["frames"]) is list and type(index) is int and 0 <= index < len(step["frames"]) <= 2,
            "no matching submitted frame")
    frame = step["frames"][index]
    match(frame, frame=step["report"]["frame"], width=WIDTH, height=HEIGHT,
          records=4 if scene == "overlay" else COUNTS[scene], presented=True)
    require(frame["readback"] in ("pending", "ready"), "original submission did not request pixels")
    ticket = _base.ticket(frame)
    match(step["current"], **{k: frame[k] for k in _base.VERSION})

    # The query may be made by a different reader or after another mount has been published.
    match(image, protocol=2, result="ok", reason="none", run=step["run"], id=step["id"],
          generation=step["generation"], records=[], truncated=False, next=0)
    require(image["role"] in ("control", "read"), "invalid image reader")
    require(type(image["frames"]) is list and len(image["frames"]) == 1, "ambiguous image")
    match(image["frames"][0], **{**frame, "readback": "ready"})
    match(image["project"], **dict(zip(HISTORY, ticket[:7], strict=True)))
    words = ("Q", image["session"], image["seq"], image["run"], str(image["id"]), str(image["generation"]),
             frame["buildId"], frame["contentRevision"], frame["mount"], "image", *ticket)
    require(metadata["wire"] == " ".join(words), "image request differs from the frozen ticket")
    return frame


def _decode(data):
    try:
        return _base.image_bytes(data)
    except zlib.error as exc:
        raise ValueError("corrupt compressed PNG") from exc


def _sample(raw, x):
    start = (8 * WIDTH + x) * 4
    return raw[start:start + 4].hex()


def check_image(step: dict, image: dict, path: Path, metadata: dict, *,
                version: str, scene: str, index: int = 0) -> dict:
    """Check one pair of replies against the image command and the selected package's version.

    metadata carries wire, expected (independent delivery identity) and optional CLI png metadata.
    Call only for a real image query. Missing submissions or readbacks cannot imply a clear image.
    """
    try:
        reference = _reference(version, scene)
        frame = _receipt(step, image, metadata, index, version, scene)
        rgba = image["rgba"]
        require(type(rgba) is str and re.fullmatch(r"[0-9a-f]{16384}", rgba), "expected 64x32 RGBA8")
        raw = bytes.fromhex(rgba)
        _compare(raw, reference, f"{version}/{scene} submission {frame['submission']}")
        file = Path(path).resolve(strict=True)
        data = file.read_bytes()
        require(_decode(data) == raw, "PNG does not match raw readback")
        receipt = dict(width=WIDTH, height=HEIGHT, format="RGBA8", origin="top-left",
                       rgbaSha256=sha(raw), pngSha256=sha(data))
        if metadata.get("png") is not None:
            match(metadata["png"], **receipt)
        return dict(version=version, scene=scene, run=image["run"], id=image["id"],
                    generation=image["generation"], frame=dict(frame), path=file.as_posix(),
                    session=image["session"], seq=image["seq"], main=_sample(raw, 8),
                    preview=_sample(raw, 24), **receipt)
    except (KeyError, IndexError, TypeError, OSError) as exc:
        raise ValueError(f"incomplete image evidence: {exc}") from exc


def align(windows: dict, web: dict) -> None:
    """Compare logical submissions. Local ticket values and packaged digests are target-specific."""
    try:
        match(windows["frame"], platform="windows")
        match(web["frame"], platform="web")
        require(windows["run"] != web["run"], "the two hosts reused a run identifier")
        match(web, **{k: windows[k] for k in ("version", "scene", "main", "preview")})
        match(web["frame"], **{k: windows["frame"][k] for k in
                               ("mount", "width", "height", "records", "presented", "readback")})
        images = []
        for row in (windows, web):
            raw = _decode(_base.checked(Path(row["path"]), row["pngSha256"]))
            match(row, width=WIDTH, height=HEIGHT, format="RGBA8", origin="top-left",
                  rgbaSha256=sha(raw), main=_sample(raw, 8), preview=_sample(raw, 24))
            images.append(raw)
        require(images[0] == images[1], "Windows and Web readbacks differ")
        _compare(images[0], _reference(windows["version"], windows["scene"]), "both hosts")
    except (KeyError, IndexError, TypeError, OSError) as exc:
        raise ValueError(f"incomplete image comparison: {exc}") from exc
