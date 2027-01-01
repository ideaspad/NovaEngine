"""Read-only point selection on a captured presentation, shared by viewport and CLI.

The caller verifies the observation envelope, project pins and source layers.
This module never consults the current World or opens a project. Presentation
is a host receipt, not a claim that GPU pixels have been read back.
"""
from base64 import b64decode
from copy import deepcopy
from math import isfinite
import re
from struct import pack


_SCOPE = {"viewport", "frame", "submission", "point"}
_ADDRESS = {"rootGuid", "placements", "node", "component", "typeGuid", "stableId", "field"}
_MAX = (1 << 64) - 1


def _require(condition, code):
    if not condition:
        raise ValueError(code)


def _name(value):
    return type(value) is str and value.isprintable() and bool(value.strip())


def _positive(value):
    return type(value) is int and 0 < value <= _MAX


def _number(value):
    return (type(value) is int and -_MAX <= value <= _MAX) or (type(value) is float and isfinite(value))


def _vector(data, length):
    return type(data) is list and len(data) == length and all(_number(n) for n in data)


def _source(address):
    """A field alias must not hide another live use of the same stable field."""
    _require(type(address) is dict and address.keys() == _ADDRESS, "invalid_address")
    for key in ("rootGuid", "typeGuid"):
        text = address[key]
        _require(_name(text) and re.fullmatch("[0-9a-f]{16}", text) and int(text, 16), "invalid_guid")
    path = address["placements"]
    _require(type(path) is list and _name(address["field"]), "invalid_address")
    for text in (*path, address["node"], address["component"], address["stableId"]):
        _require(_name(text) and re.fullmatch("[1-9][0-9]{0,19}", text) and int(text) <= _MAX,
                 "invalid_stable_id")
    return (address["rootGuid"], tuple(path), address["node"], address["component"],
            address["typeGuid"], address["stableId"])


def _request(request):
    _require(type(request) is dict and _SCOPE <= request.keys() <= _SCOPE | {"instance", "address"},
             "invalid_request")
    _require(_name(request["viewport"]) and _positive(request["frame"]) and _positive(request["submission"]),
             "invalid_scope")
    _require(_vector(request["point"], 2), "invalid_point")
    if "instance" in request:
        _require(_name(request["instance"]), "invalid_instance")
    if "address" in request:
        _source(request["address"])


def _shown(observation, viewport, reasons):
    """An unpresented attempt cannot displace the last confirmed viewport."""
    frames = observation.get("frames", [])
    _require(type(frames) is list, "invalid_frames")
    shown = []
    for frame in frames:
        _require(type(frame) is dict, "invalid_frame")
        if frame.get("viewport") != viewport or frame.get("presented") is not True:
            continue
        if (frame.get("submitted") is not True or not _positive(frame.get("frame"))
                or not _positive(frame.get("submission"))):
            reasons.add("invalid_receipt")
            return None
        shown.append(frame)
    if not shown:
        reasons.add("unpresented")
        return None
    latest = max(shown, key=lambda item: item["frame"])
    if (sum(row["frame"] == latest["frame"] for row in shown) != 1
            or any(row is not latest and row["submission"] >= latest["submission"] for row in shown)):
        reasons.add("ambiguous_frame")
        return None
    for field in ("session", "runtimeId", "generation", "mountGeneration", "sourceRevision",
                  "sdkId", "buildId", "contentRevision"):
        if field in latest and (field not in observation or type(latest[field]) is not type(observation[field])
                               or latest[field] != observation[field]):
            reasons.add("stale_binding")
    return latest


def latest(observation, viewport):
    """Read the confirmed viewport for discovery using the same checks as point selection."""
    _require(type(observation) is dict and _name(viewport), "invalid_scope")
    reasons = set()
    frame = _shown(observation, viewport, reasons)
    return (None if reasons else frame), sorted(reasons)


def _instances(observation, reasons):
    rows = observation.get("instances", [])
    _require(type(rows) is list, "invalid_instances")
    if observation.get("instancesComplete") is not True:
        reasons.add("incomplete_instances")
    index, live, generations = {}, {}, {}
    for row in rows:
        _require(type(row) is dict and all(_name(row.get(k)) for k in ("id", "world", "load", "object"))
                 and _positive(row.get("objectGeneration")) and type(row.get("alive")) is bool,
                 "invalid_instance")
        key = row["id"]
        _require(key not in index, "duplicate_instance")
        index[key] = row
        if row["alive"]:
            identity = row["world"], row["load"], row["object"]
            if generations.setdefault(identity, row["objectGeneration"]) != row["objectGeneration"]:
                reasons.add("inconsistent_generation")
        if row.get("address") is not None:
            source = _source(row["address"])
            if row["alive"]:
                live.setdefault(source, []).append(key)
    return index, live


def _rect(rect):
    _require(_vector(rect, 4) and rect[2] >= 0 and rect[3] >= 0, "invalid_bounds")
    return rect


def _contains(rect, point):
    x, y, w, h = rect
    return x <= point[0] < x + w and y <= point[1] < y + h


def _draw(draw):
    _require(type(draw) is dict, "invalid_draw")
    _rect(draw.get("rect"))
    clips = draw.get("clips")
    _require(type(clips) is list, "invalid_clips")
    for clip in clips:
        _rect(clip)
    matrix = draw.get("transform")
    _require(_vector(matrix, 6), "invalid_transform")
    a, b, c, d, _, _ = matrix
    determinant = a * d - b * c
    _require(isfinite(determinant) and determinant != 0, "invalid_transform")
    _require(draw.get("instance") is None or _name(draw["instance"]), "invalid_instance")
    _require(draw.get("input", "unknown") in ("target", "pass", "block", "unknown"), "invalid_input")
    _require(type(draw.get("known", True)) is bool, "invalid_input")
    opacity = draw.get("opacity")
    _require(_number(opacity) and 0 <= opacity <= 1, "invalid_opacity")
    mask = draw.get("mask")
    if mask is None:
        return None
    _require(type(mask) is dict and _positive(mask.get("width")) and _positive(mask.get("height"))
             and type(mask.get("alpha")) is str, "invalid_mask")
    size = mask["width"] * mask["height"]
    _require(len(mask["alpha"]) == 4 * ((size + 2) // 3), "invalid_mask")
    try:
        data = b64decode(mask["alpha"], validate=True)
    except ValueError as exc:
        raise ValueError("invalid_mask") from exc
    _require(len(data) == size, "invalid_mask")
    return data


def _local(draw, point):
    """Screen-space clip intersection, then invert the local-to-screen affine map."""
    if not all(_contains(clip, point) for clip in draw["clips"]):
        return None
    a, b, c, d, tx, ty = draw["transform"]
    determinant = a * d - b * c
    x, y = point[0] - tx, point[1] - ty
    local = [(d * x - c * y) / determinant, (a * y - b * x) / determinant]
    _require(_vector(local, 2), "invalid_transform")
    return local if _contains(draw["rect"], local) else None


def _trace(frame, point, index, result, reasons):
    """Input policy and remaining source-over coverage are independent."""
    if not _contains(_rect(frame.get("bounds")), point):
        reasons.add("outside_viewport")
        return
    draws = frame.get("draws")
    _require(type(draws) is list, "invalid_draws")
    remaining = 1.0
    for order in reversed(range(len(draws))):
        draw = draws[order]
        mask = _draw(draw)
        local = _local(draw, point)
        if local is None:
            continue
        instance = draw.get("instance")
        generation = draw.get("objectGeneration")
        if instance is not None:
            row = index.get(instance)
            if not row:
                reasons.add("unknown_instance")
            elif not _positive(generation) or generation != row["objectGeneration"] or not row["alive"]:
                reasons.add("stale_instance")
        policy = draw.get("input", "unknown") if draw.get("known", True) else "unknown"
        evidence = dict(order=order + 1, instance=instance, objectGeneration=generation,
                        input=policy, local=local)
        if policy != "pass":
            result["hitStack"].append(dict(evidence, blocked=bool(result["hitStack"])))
        opacity = draw["opacity"]
        if mask is not None:
            x, y, w, h = draw["rect"]
            width, height = draw["mask"]["width"], draw["mask"]["height"]
            u = min(width - 1, int((local[0] - x) / w * width))
            v = min(height - 1, int((local[1] - y) / h * height))
            evidence["texel"] = [u, v]
            opacity *= mask[v * width + u] / 255
        if draw.get("blend", "source-over") != "source-over":
            # No numeric coverage claim for this draw or for anything behind it.
            reasons.add("unknown_contribution")
            remaining = 0
            continue
        contribution = remaining * opacity
        if contribution > 0:
            result["contributors"].append(dict(evidence, opacity=opacity, contribution=contribution))
        remaining *= 1 - opacity


def _layers(row, reasons):
    if row.get("address") is None:
        reasons.add("missing_source")
        return
    if row.get("runtimeOverride") is not False:
        reasons.add("runtime_override")
    if row.get("dynamic") is not False:
        reasons.add("dynamic_source")
    layers = row.get("layers")
    if not layers:
        reasons.add("missing_layers")
        return
    _require(type(layers) is list and all(type(v) is dict and _number(v.get("value")) for v in layers),
             "invalid_layers")
    order = [v.get("layer") for v in layers]
    _require(order[0] in ("default", "field")
             and all(name == "placement" or (i == 1 and order[0] == "default" and name == "field")
                     for i, name in enumerate(order[1:], 1)), "invalid_layers")
    runtime, value = row.get("runtime"), layers[-1]["value"]
    if runtime is None:
        reasons.add("missing_runtime")
        return
    _require(_number(runtime), "invalid_runtime")
    if runtime != value:
        # The source spelling of a float field can differ from its binary32 value.
        try:
            same = type(value) is float and pack("<f", runtime) == pack("<f", value)
        except OverflowError:
            same = False
        if not same:
            reasons.add("runtime_mismatch")


def _resolve(request, index, live, result, reasons):
    hits = result["hitStack"]
    target_ids = {hit["instance"] for hit in hits if hit["input"] == "target"}
    candidates = dict.fromkeys(row["instance"] for row in (*hits, *result["contributors"]))
    result["candidates"] = [index[key] for key in candidates if key in index]
    if not hits:
        reasons.add("no_hit")
        return
    if hits[0]["input"] != "target":
        reasons.add("blocked" if hits[0]["input"] == "block" else "unknown_input")
    if len(target_ids) > 1 and "instance" not in request:
        reasons.add("ambiguous_target")
        return
    key = request.get("instance", hits[0]["instance"])
    if key not in target_ids:
        reasons.add("instance_mismatch" if "instance" in request else "no_target")
        return
    if key != hits[0]["instance"]:
        reasons.add("occluded")
    if key is None or key not in index:
        reasons.add("missing_source")
        return
    if ("unknown_contribution" not in reasons
            and not any(item["instance"] == key for item in result["contributors"])):
        reasons.add("occluded")
    row = index[key]
    _layers(row, reasons)
    address = row.get("address")
    if "address" in request and request["address"] != address:
        reasons.add("address_mismatch")
    if address is not None:
        shared = result["shared"] = live.get(_source(address), [])
        if len(shared) > 1 and "instance" not in request:
            reasons.add("shared_source")
        result["candidates"].extend(index[other] for other in shared if other not in candidates)
    if not reasons:
        result.update(status="selected", selected=row, address=address)


def validate(observation):
    """Check the point-query structures without requiring a displayed frame or edit rights."""
    _require(type(observation) is dict, "invalid_observation")
    reasons = set()
    index, _ = _instances(observation, reasons)
    for row in index.values():
        _layers(row, reasons)
    frames = observation.get("frames", [])
    _require(type(frames) is list, "invalid_frames")
    for frame in frames:
        _require(type(frame) is dict and type(frame.get("submitted")) is bool
                 and type(frame.get("presented")) is bool, "invalid_receipt")
        if frame["presented"]:
            _require(frame["submitted"] and _name(frame.get("viewport")) and _positive(frame.get("frame"))
                     and _positive(frame.get("submission")), "invalid_receipt")
            _rect(frame.get("bounds"))
            _require(type(frame.get("draws")) is list, "invalid_draws")
        if "draws" in frame:
            _require(type(frame["draws"]) is list, "invalid_draws")
            for draw in frame["draws"]:
                _draw(draw)
    return observation


def select(observation, request):
    """Inspect one confirmed point. Even an unambiguous choice grants no authority."""
    _request(request)
    _require(type(observation) is dict, "invalid_observation")
    reasons = set()
    result = dict(status="refused", viewport=request["viewport"], frame=request["frame"],
                  submission=request["submission"], point=request["point"], selected=None,
                  address=None, shared=[], candidates=[], hitStack=[], contributors=[], writesAuthorized=False)
    frame = _shown(observation, request["viewport"], reasons)
    if frame and (frame["frame"] != request["frame"] or frame["submission"] != request["submission"]):
        reasons.add("stale_frame")
        frame = None
    if frame is not None:
        index, live = _instances(observation, reasons)
        _trace(frame, request["point"], index, result, reasons)
        _resolve(request, index, live, result, reasons)
    result["reasons"] = sorted(reasons)
    return deepcopy(result)
