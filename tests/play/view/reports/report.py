"""Build an offline PLAY desktop evidence viewer from JSON manifests and sibling P6 files.

Use --runs MANIFEST.json [...] --out NEW.html. Optional --pins SHA256 [...]
pins each manifest in argument order. No browser, game, SDK or service is used.
See README.md for the distinction between presentation, readback and failed input.
"""

import argparse
from base64 import b64encode
from collections import Counter
from hashlib import sha256
import json
import math
from pathlib import Path
import re
import shutil
import stat
import tempfile
import zlib


HERE = Path(__file__).resolve().parent
STATES = ("presented", "readback", "failed", "rejected")
DIGEST = re.compile(r"[0-9a-fA-F]{64}")
MAX_MANIFEST = 16 * 1024 * 1024
MAX_FRAMES = 8192
MAX_PIXELS = 8192 * 4096
MAX_TOTAL = 512 * 1024 * 1024


def require(ok, reason):
    if not ok:
        raise ValueError(reason)


def distinct(pairs):
    obj = dict(pairs)
    require(len(obj) == len(pairs), "duplicate JSON field")
    return obj


def regular(path, directory=False):
    info = path.lstat()
    require(not getattr(info, "st_file_attributes", 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT
            and (stat.S_ISDIR if directory else stat.S_ISREG)(info.st_mode)
            and (directory or info.st_nlink == 1), f"expected unlinked local path {path}")
    return info.st_size


def local(path):
    path = path.absolute()
    require(not path.drive.startswith("\\\\") and ".." not in path.parts
            and all(":" not in p for p in path.parts[1:]), "local paths only")
    for parent in reversed(path.parents):
        if parent.exists():
            regular(parent, directory=True)
    return path


def read(path, limit, expected=None):
    require(regular(path) <= limit, f"oversized {path.name}")
    with path.open("rb") as stream:
        raw = stream.read(limit + 1)
    require(len(raw) <= limit, f"oversized {path.name}")
    digest = sha256(raw).hexdigest()
    if expected is not None:
        require(expected.lower() == digest, f"SHA-256 mismatch for {path.name}")
    return raw, digest


def label(value, key, limit=160):
    require(isinstance(value, str) and value.strip() and len(value) <= limit
            and "\0" not in value and not re.match(r"^(?:[A-Za-z]:[\\/]|\\\\|//|file:)", value),
            f"invalid {key}")
    return value


def public(value, depth=0):
    """Only public observations reach the browser. Preserve 64-bit IDs as digits."""
    require(depth < 20, "metadata too deep")
    if isinstance(value, dict):
        return {label(k, "metadata key"): public(v, depth+1) for k, v in value.items()}
    if isinstance(value, list):
        return [public(v, depth+1) for v in value]
    if isinstance(value, str):
        require(len(value) <= 4096 and not re.match(r"^(?:[A-Za-z]:[\\/]|\\\\|//|file:)", value),
                "supply short public observations without workstation paths")
    if isinstance(value, float):
        require(math.isfinite(value), "non-finite observation")
    if type(value) is int and abs(value) >= 2**53:
        return str(value)
    return value


def observations(obj, keys):
    return {key: public(obj[key]) for key in keys.split() if key in obj and obj[key] is not None}


def dimensions(value):
    require(isinstance(value, list) and len(value) == 2
            and all(type(v) is int and 0 < v <= 8192 for v in value)
            and value[0] * value[1] <= MAX_PIXELS, "invalid size, expected [width, height]")
    return value


def embed(folder, frame, payload, seen):
    name = label(frame["file"], "sibling P6 filename")
    expected = frame["screen"]
    require(re.fullmatch(r"\w[\w .-]*\.ppm", name, re.I)
            and not re.fullmatch(r"con|prn|aux|nul|com[0-9¹²³]|lpt[0-9¹²³]", name.split(".")[0].rstrip(), re.I),
            "expected a sibling .ppm filename")
    require(isinstance(expected, str) and DIGEST.fullmatch(expected), f"invalid screen SHA-256 for {name}")
    w, h = frame["size"]
    header = f"P6\n{w} {h}\n255\n".encode("ascii")
    length = len(header) + w*h*3
    raw, digest = read(folder / name, length, expected)
    require(len(raw) == length and raw.startswith(header), f"P6 header or dimension mismatch for {name}")
    frame["screen"] = digest
    # Check every physical file, even when identical to a previous capture.
    if digest not in seen:
        payload.write(f'<script type="application/x-ppm" id="ppm-{digest}">'.encode("ascii"))
        payload.write(b64encode(zlib.compress(raw, 6)))
        payload.write(b"</script>\n")
        require(payload.tell() <= MAX_TOTAL, "split the report into smaller sets of runs")
        seen.add(digest)


def frame_record(source, default_size, earlier):
    require(isinstance(source, dict), "invalid frame")
    name = label(source["name"], "frame name")
    require(name not in earlier, f"duplicate frame {name}")
    state = source.get("status", "presented")
    require(state in STATES, f"unknown status for {name}")
    result = dict(name=name, status=state, size=dimensions(source.get("size", default_size)))
    if "title" in source:
        result["title"] = label(source["title"], "frame title")
    image = source.get("file") is not None
    require(image == (source.get("screen") is not None)
            and (image or state in ("failed", "rejected")), f"missing image or SHA-256 for {name}")
    if image:
        result.update(file=source["file"], screen=source["screen"])
    if source.get("visible") is not None:
        visible = label(source["visible"], "visible frame")
        require(state in ("failed", "rejected") and visible in earlier
                and earlier[visible]["status"] == "presented", f"invalid earlier visible frame for {name}")
        result["visible"] = visible
    if source.get("compare") is not None:
        result["compare"] = label(source["compare"], "comparison frame")
    result.update(observations(source, "note facts fields view receipt mouse agent rejected step"))
    receipt = result.get("receipt")
    if state in ("presented", "readback") and isinstance(receipt, dict) and state in receipt:
        require(type(receipt[state]) in (int, bool) and receipt[state] == 1,
                f"unconfirmed {state} at {name}")
    return result


def manifest(path, expected, payload, seen):
    path = local(path)
    require(path.suffix.lower() == ".json", "expected a JSON manifest")
    raw, digest = read(path, MAX_MANIFEST, expected)
    source = json.loads(raw.decode("utf-8-sig"), object_pairs_hook=distinct)
    require(isinstance(source, dict), "expected a manifest object")
    game = label(source["game"], "game")
    result = dict(game=game, title=label(source.get("title", game), "title"), sha256=digest)
    result.update(observations(source, "profile note pid facts fields closed exit"))
    if "pid" not in result and isinstance(source.get("start"), dict):
        result.update(observations(source["start"], "pid"))
    items = source["frames"]
    require(isinstance(items, list) and 0 < len(items) <= MAX_FRAMES, "invalid number of frames")
    frames = {}
    for item in items:
        frame = frame_record(item, source.get("size"), frames)
        if "file" in frame:
            embed(path.parent, frame, payload, seen)
        frames[frame["name"]] = frame
    for frame in frames.values():
        if "compare" in frame:
            require(frame["compare"] in frames and frame["compare"] != frame["name"],
                    f"unknown or self comparison at {frame['name']}")
    if "focus" in source:
        focus = label(source["focus"], "focus")
        require(focus in frames, "unknown focus frame")
        result["focus"] = focus
    result["frames"] = list(frames.values())
    return result


def template(runs):
    values = json.dumps(runs, ensure_ascii=False, separators=(",", ":"), allow_nan=False)
    values = values.replace("<", r"\u003c").replace("&", r"\u0026")
    require(len(values.encode("utf-8")) <= 4 * MAX_MANIFEST, "combined metadata is too large")
    page = (HERE / "viewer.html").read_text(encoding="utf-8")
    for name, file in (("CSS", "viewer.css"), ("JS", "viewer.js")):
        text = (HERE / file).read_text(encoding="utf-8")
        pin = b64encode(sha256(text.encode("utf-8")).digest()).decode("ascii")
        page = page.replace(f"@@{name}_HASH@@", pin).replace(f"@@{name}@@", text)
    head, tail = page.split("@@PPM@@")
    return head.replace("@@DATA@@", values).encode("utf-8"), tail.encode("utf-8")


def generate(paths, out, pins=None):
    require(paths and (pins is None or len(paths) == len(pins)), "one pin per manifest required")
    out = local(out)
    require(out.suffix.lower() == ".html" and not out.exists() and not out.is_symlink(),
            "choose a new .html file")
    out.parent.mkdir(parents=True, exist_ok=True)
    seen = set()
    # Spool compressed P6 once. Larger sets do not need one giant JSON parse in
    # the browser or a second copy of every encoded image in the generator.
    with tempfile.TemporaryFile(dir=out.parent) as payload:
        runs, total, metadata = [], 0, 0
        for i, path in enumerate(paths):
            metadata += regular(local(path))
            require(metadata <= 4 * MAX_MANIFEST, "combined input manifests are too large")
            run = manifest(path, None if pins is None else pins[i], payload, seen)
            total += len(run["frames"])
            require(total <= MAX_FRAMES, "too many frames")
            runs.append(run)
        require(len({r["sha256"] for r in runs}) == len(runs), "repeated manifest")
        counts = Counter(f["status"] for r in runs for f in r["frames"])
        head, tail = template(runs)
        payload.seek(0)
        with out.open("xb") as stream:
            stream.write(head)
            shutil.copyfileobj(payload, stream)
            stream.write(tail)
    with out.open("rb") as stream:
        digest = sha256()
        for chunk in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(chunk)
    return dict(path=str(out), bytes=out.stat().st_size, sha256=digest.hexdigest(), runs=len(runs),
                frames=counts.total(), states={k: counts[k] for k in STATES}, uniquePpm=len(seen),
                manifests=[r["sha256"] for r in runs])


def main():
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument("--runs", nargs="+", type=Path, required=True)
    parser.add_argument("--pins", nargs="+", help="manifest SHA-256 values in --runs order")
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()
    try:
        result = generate(args.runs, args.out, args.pins)
    except (OSError, ValueError, TypeError, KeyError, OverflowError, RecursionError) as error:
        print(json.dumps(dict(ok=False, stage="report", error=str(error))))
        return 2
    print(json.dumps(dict(ok=True, stage="report", result=result), ensure_ascii=False))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
