"""RFSDK-03. Check six Direct logs and the four RGBA8 captures from each process."""

import hashlib
import importlib.util
from pathlib import Path
import re


_SPEC = importlib.util.spec_from_file_location(
    "compare_metrics", Path(__file__).resolve().parents[2] / "native/compare/metrics.py")
_metrics = importlib.util.module_from_spec(_SPEC)
_SPEC.loader.exec_module(_metrics)

_PROFILES = ("batch", "components", "mixed")
_COUNTS = (3, 128)
_SAMPLES = 120
_FIRST = 20  # Three simulated states, a presentation-only recovery and 16 warm-up steps.
_STATES = (1, 2, 3, 140)
_SAMPLE = set("mode count frame tokenFrame state batches calls copiedBytes entities records draws readers "
              "cpuBytes frameTicks playTicks syncTicks submitTicks threadCycles".split())
_COMPLETE = set("mode count adapter frequency accepted games device epoch completion missed recovered "
                "snapshot cleanup".split())


def _frame(count, state):
    # The three sprite origins are 12 pixels apart. Blend five distinct
    # columns of texels, then expand each cell into its 12x12 pixel block.
    black = b"\0\0\0\xff"
    border = black * (64 * 12)
    frame = bytearray(border)
    left = 2 + state % 2
    for texels in (((255, 0, 0), (0, 255, 0), (0, 0, 255)),
                   ((255, 255, 0), (255, 0, 255), (0, 255, 255))):
        cells = [black] * 5
        for sprite in range(count):
            for index, rgb in enumerate(texels, start=sprite % 3):
                previous = cells[index]
                cells[index] = bytes((src * 128 + dst * 127 + 127) // 255
                                     for src, dst in zip(rgb, previous)) + b"\xff"
        row = black * left + b"".join(cell * 12 for cell in cells) + black * (4 - left)
        frame.extend(row * 12)
    return bytes(frame) + border


def _parse(line, kind, fields):
    label, *items = line.split()
    values = {}
    for item in items:
        key, _, value = item.partition("=")
        if key in values or not value:
            raise ValueError(f"duplicate or malformed {kind} field {item!r}")
        values[key] = int(value) if value.isascii() and value.isdecimal() else value
    if label != kind or values.keys() != fields:
        raise ValueError(f"unexpected {kind} record {line!r}")
    return values


def _verify_log(log, count):
    # run.py validates the managed OnStop line, including the component count.
    lines = [line for line in log.splitlines() if line.strip() and not line.startswith("consumer ")]
    if len(lines) != _SAMPLES + 1:
        raise ValueError("expected 120 samples followed by one receipt")
    first = None
    for frame, line in enumerate(lines[:-1], _FIRST):
        row = _parse(line, "sample", _SAMPLE)
        if row["mode"] != "direct" or row["count"] != count:
            raise ValueError(f"wrong mode or sprite count at frame {frame}")
        if first is None:
            first = row
        _metrics._check_sample(row, "direct", count, frame, first)
    result = _parse(lines[-1], "complete", _COMPLETE)
    expected = {"mode": "direct", "count": count, "accepted": 140, "games": 140, "missed": 1,
                "recovered": 1, "snapshot": "none", "cleanup": "ok"}
    for key, value in expected.items():
        if result[key] != value:
            raise ValueError(f"expected {key}={value}, got {result[key]}")
    _metrics._integer(result["frequency"], "frequency", 1, (1 << 63) - 1)
    _metrics._integer(result["device"], "device", 1)
    _metrics._integer(result["epoch"], "epoch", 1)
    _metrics._integer(result["completion"], "completion", result["accepted"])
    adapter = result["adapter"]
    if not re.fullmatch(r"[0-9a-f]{4}:[0-9a-f]{4}", str(adapter)) or adapter.startswith(("0000:", "1414:")):
        raise ValueError(f"expected a hardware adapter, got {adapter}")
    return result, first["cpuBytes"]


def check(work: Path, logs: dict[str, str]) -> dict:
    """Read the six files once. Matching the same reference also establishes parity across profiles."""
    if logs.keys() != {f"{name}-{count}" for name in _PROFILES for count in _COUNTS}:
        raise ValueError("expected batch, components and mixed at 3 and 128 sprites")
    captures = {}
    devices = set()
    for count in _COUNTS:
        # State 2 missed submission. Its recovery spends a token without a new simulation.
        expected = b"".join(_frame(count, state) for state in _STATES)
        for profile in _PROFILES:
            name = f"{profile}-{count}"
            path = work / (name + ".rgba")
            try:
                receipt, active = _verify_log(logs[name], count)
                pixels = path.read_bytes()
            except (ValueError, OSError) as exc:
                raise ValueError(f"{name}: {exc}") from exc
            if len(pixels) != len(expected):
                raise ValueError(f"{name}: expected {len(expected)} RGBA bytes, got {len(pixels)}")
            if pixels != expected:
                offset = next(i for i, value in enumerate(pixels) if value != expected[i])
                index, pixel = divmod(offset // 4, 64 * 48)
                raise ValueError(f"{name}: state {_STATES[index]} pixel ({pixel % 64},{pixel // 64}) "
                                 f"{'RGBA'[offset % 4]} expected {expected[offset]}, got {pixels[offset]}")
            devices.add((receipt["adapter"], receipt["frequency"], active))
            captures[name] = {"file": path.name, "readback": hashlib.sha256(pixels).hexdigest(),
                              "receipt": receipt, "samples": _SAMPLES}
    if len(devices) != 1:
        raise ValueError("inconsistent adapter, QPC frequency or resident resource bytes")
    adapter, frequency, active = devices.pop()
    return {"captures": captures, "adapter": adapter, "frequency": frequency, "cpuBytes": active}
