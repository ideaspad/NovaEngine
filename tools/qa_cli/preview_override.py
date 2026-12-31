"""Propose one project-approved placement override against two live displays.

The project supplies the target, expected value and image comparison policy.
Call prepare_request with the user's intended point, address and value, then
propose(live, proof, request, live.preview). Only the preview provider may
materialize the proposed files, in a separate process and project directory.
A closed recording cannot substitute for either display. No merge is performed.
"""

from copy import deepcopy
from hashlib import sha256
import json
import math
from pathlib import Path
import sys

_TOOLS = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(_TOOLS / name) for name in ("qa_cli", "asset_baker", "binding_generator")]
try:
    import inspect_impact as impact
    from nova_observe import require, integer
    from nova_baker.placement_patch import PatchError, _check_expected, plan_patch, verify_patch
finally:
    del sys.path[:3]


def _pin(value):
    raw = json.dumps(value, allow_nan=False, sort_keys=True, separators=(",", ":")).encode()
    return sha256(raw).hexdigest()


def _number(value):
    return type(value) is int or (type(value) is float and math.isfinite(value))


def _source_number(facts):
    """Offer a JSON number only if it round-trips to the exact authored value."""
    value = facts["authored"]
    if not _number(value):
        return None
    try:
        _check_expected(facts, dict(effective=value, overrideExists=facts["override"]["supplied"]))
    except PatchError:
        return None
    return value


def _policy(live):
    policy = deepcopy(getattr(live, "policy", None))
    require(isinstance(policy, dict), "missing preview policy")
    require(set(policy["target"]) == set(impact.ADDRESS) and policy["target"]["placements"],
            "expected a single placement field")
    expected = policy["expected"]
    require(type(expected) is dict and expected.keys() == {"overrideExists", "effective"}
            and type(expected["overrideExists"]) is bool and _number(expected["effective"])
            and _number(policy["write"]), "invalid placement values")
    require(policy.get("replaceLocal", False) is expected["overrideExists"],
            "replacing a local override requires explicit permission and an existing override")
    width, height = policy["size"]
    left, top, right, bottom = policy["region"]
    x, y = policy["point"]
    require(all(integer(n) for n in (*policy["size"], *policy["region"], x, y))
            and left <= x < right <= width and top <= y < bottom <= height, "invalid preview region")
    require(len(policy["red"]) == 2 and all(integer(n, 0, 255) for n in policy["red"])
            and integer(policy["tolerance"], 0, 1), "invalid comparison bounds")
    return policy


def _recheck(live, proof, pin):
    require(callable(getattr(live, "recheck", None)), "requires a live preview")
    current = live.recheck(proof)
    require(live.pin == pin == _pin(proof) == _pin(current), "stale live observation")


def _sample(live, proof, policy):
    """Read the displayed submission, never a new frame or a replayed input."""
    pin = _pin(proof)
    _recheck(live, proof, pin)
    number = proof["latest"]
    require(integer(number, 1), "invalid frame number")
    row = proof["frames"][number]
    receipt = row["receipt"]
    require(integer(row["pid"], 1) and integer(row["frame"], 1) and row["frame"] == number
            and proof["session"] == row["session"] and row["session"]
            and row["layout"] == row["drawLayout"] == proof["layout"]
            and receipt["presented"] is True and receipt["submitted"] is True
            and row["error"] is None, "missing current presentation")
    require(all(integer(receipt[k], 1, 2**64 - 1) for k in
                ("id", "runtimeGeneration", "target", "targetGeneration", "device", "epoch",
                 "value", "submission", "present", "textureGeneration"))
            and all(impact.digest(receipt[k]) for k in ("applicationBuild", "languageBuild")),
            "invalid submission identity")
    files = impact.snapshot(Path(live.project))
    source = impact.revision(files)
    require(source == proof["sourceDigest"] == proof["projectDigest"] == row["activeDigest"]
            == row["projectDigest"], "changed project")
    width, height = policy["size"]
    size = 4 * width * height
    image = impact.read_file(Path(live.root) / "readbacks" / f"{number}.rgba", size)
    require(len(image) == size and sha256(image).hexdigest() == row["readback"], "changed readback")
    return row, files, image


def _scope(row, proof, policy):
    return dict(session=row["session"], pid=row["pid"], frame=row["frame"], generation=row["layout"],
                source=row["activeDigest"], receipt=deepcopy(row["receipt"]), readback=row["readback"],
                livePin=_pin(proof), policyPin=_pin(policy))


def _bindings(row, files, policy, after):
    """Verify the actual hit and contribution stacks for this axis-aligned sprite provider."""
    x, y = policy["point"]
    rows = row["instances"]
    require(impact.same(row["draws"], rows), "incomplete or ambiguous displayed bindings")
    parts, hits = [], []
    remaining = 1.0
    for item in reversed(rows):
        left, top, width, height = item["rect"]
        if not (left <= x < left + width and top <= y < top + height):
            continue
        if item["view"] == "UI":
            hits.append(item["instance"])
        alpha = (item["color"] & 255) / 255
        parts.append(dict(item, alpha=alpha, contribution=remaining * alpha))
        remaining *= 1 - alpha
    candidates = [p for p in parts if p["view"] == "Scene"]
    require(len(candidates) == 1, "missing or ambiguous scene contributor")
    target = candidates[0]
    require(impact.same({k: target[k] for k in impact.ADDRESS}, policy["target"]), "wrong placement field")
    l, t, w, h = target["rect"]
    require([l, t, l + w, t + h] == policy["region"], "changed target bounds")
    selected = dict(contributors=parts, hits=[p for p in parts if p["view"] == "UI"], point=[x, y],
                    generation=row["layout"], digest=row["activeDigest"], instances=len(rows),
                    writable=True, override=target["override"])
    reasons = set()
    impact.check_instance_set(dict(instances=rows, complete=True), selected, reasons)
    impact.check_binding(target, selected, rows, reasons)
    reads = {k: sha256(v).hexdigest() for k, v in sorted(files.items())}
    facts = impact.check_source(files, target, selected, reads, reasons)
    require(not reasons, "ineligible placement: " + ", ".join(sorted(reasons)))
    # check_source already compared the displayed runtime with the typed graph
    # projection. Compare the source decimal independently, without an epsilon.
    expected = dict(effective=policy["write"], overrideExists=True) if after else policy["expected"]
    _check_expected(facts, expected)
    return target["instance"], hits, reads


def _request(scope, reads, policy):
    request = dict(schema=1, op="preview", base=scope, readSet=reads, point=policy["point"],
                   target=policy["target"], expected=policy["expected"], write=policy["write"])
    request["requestId"] = _pin(request)
    return request


def prepare_request(live, proof, *, point, address, value):
    """Bind the requested field to an exact live view, policy and source inventory."""
    try:
        policy = _policy(live)
        require(impact.same(point, policy["point"]) and impact.same(address, policy["target"])
                and impact.same(value, policy["write"]), "outside approved intent")
        row, files, _ = _sample(live, proof, policy)
        _, _, reads = _bindings(row, files, policy, False)
        return _request(_scope(row, proof, policy), reads, policy)
    except (LookupError, TypeError, AttributeError, OSError, ArithmeticError) as error:
        raise ValueError(f"incomplete request evidence: {error}") from error


def _compare_pixels(first, second, policy):
    width, height = policy["size"]
    l, t, r, b = policy["region"]
    old, new = policy["red"]
    tolerance = policy["tolerance"]
    count = 0
    for y in range(height):
        start = 4 * width * y
        end = start + 4 * width
        if not t <= y < b:
            require(first[start:end] == second[start:end], "changed pixels outside region")
            continue
        left, right = start + 4 * l, start + 4 * r
        require(first[start:left] == second[start:left] and first[right:end] == second[right:end],
                "changed pixels outside region")
        for pos in range(left, right, 4):
            require(first[pos] != second[pos] and first[pos] == old and abs(second[pos] - new) <= tolerance
                    and first[pos + 1:pos + 4] == second[pos + 1:pos + 4], "wrong pixel change")
            count += 1
    require(count == (r - l) * (b - t), "incomplete region")
    return dict(changedPixels=count, region=policy["region"], size=policy["size"],
                red=policy["red"], tolerance=tolerance, outsideChanges=0)


def _compare_views(a, b, target):
    require(a["session"] != b["session"] and a["pid"] != b["pid"], "preview reused the original process")
    for key in ("applicationBuild", "languageBuild"):
        require(a["receipt"][key] == b["receipt"][key], "different preview build")
    require(b["receipt"]["presentQpc"] > a["receipt"]["presentQpc"], "late or recycled preview")
    for key in ("hit", "consumed", "clicked", "clicks", "input", "bursts", "layout", "drawLayout"):
        require(impact.same(a[key], b[key]), "changed input, layout or gameplay")
    # A source insertion may shift later byte positions in either sibling order.
    # Cross-process identity uses stable placements, never byte positions.
    for old, new in zip(a["instances"], b["instances"], strict=True):
        keys = (*impact.ADDRESS, "instance", "view", "tag", "rect", "order", "localId",
                "textureGuid", "slice", "digest", "chain", "dynamic")
        if old["instance"] != target:
            keys += ("color", "authored", "runtime", "layer", "file", "path")
        require(all(impact.same(old[k], new[k]) for k in keys), "changed sibling or binding")


def _check_original(live, proof, request, scope, files, policy):
    _recheck(live, proof, scope["livePin"])
    require(impact.same(_policy(live), policy), "changed preview policy")
    require(impact.snapshot(Path(live.project)) == files, "changed read set")
    require(impact.same(request, _request(scope, {k: sha256(v).hexdigest() for k, v in files.items()}, policy)),
            "changed request")


def _propose(live, proof, request, preview):
    policy = _policy(live)
    a, files, first = _sample(live, proof, policy)
    before = _scope(a, proof, policy)
    selected, hits, reads = _bindings(a, files, policy, False)
    envelope = _request(before, reads, policy)
    require(impact.same(request, envelope), "stale or out-of-scope request")
    options = dict(expected=envelope["expected"], raw_value=json.dumps(envelope["write"], allow_nan=False).encode())
    address = envelope["target"]
    candidate, edit = plan_patch(dict(files), address, **options)
    require(impact.same(verify_patch(files, candidate, address, **options), edit), "wrong edit receipt")
    _check_original(live, proof, request, before, files, policy)
    try:
        with preview(dict(candidate)) as other:
            original, staged = (Path(view.project).resolve(strict=True) for view in (live, other))
            require(not original.is_relative_to(staged) and not staged.is_relative_to(original), "shared workspace")
            second_proof = other.observe()
            b, actual, second = _sample(other, second_proof, policy)
            after = _scope(b, second_proof, policy)
            require(actual == candidate and impact.same(verify_patch(files, actual, address, **options), edit),
                    "preview differs from proposed bytes")
            visible, second_hits, _ = _bindings(b, actual, policy, True)
            require((visible, second_hits) == (selected, hits), "different target or hit stack")
            _compare_views(a, b, selected)
            comparison = _compare_pixels(first, second, policy)
            comparison.update(instance=selected, hits=hits, instances=len(a["instances"]))
            _check_original(live, proof, request, before, files, policy)
            _recheck(other, second_proof, after["livePin"])
    finally:
        _check_original(live, proof, request, before, files, policy)
    return dict(status="previewed", request=envelope, edit=edit, before=before, after=after,
                comparison=comparison, writesAuthorized=False)


def propose(live, proof, request, preview):
    """Return a verified isolated proposal. The caller supplies a trusted preview context factory."""
    try:
        return _propose(live, proof, request, preview)
    except (LookupError, TypeError, AttributeError, OSError, ArithmeticError) as error:
        raise ValueError(f"incomplete preview evidence: {error}") from error
