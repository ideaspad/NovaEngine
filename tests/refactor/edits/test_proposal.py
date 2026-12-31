"""RFEDIT-02 negative controls. The real sessions are captured by preview_pair.py."""

from contextlib import contextmanager
from copy import deepcopy
from hashlib import sha256
import json
from pathlib import Path
import sys

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
sys.path[:0] = [str(HERE), *(str(ROOT / "tools" / name)
                            for name in ("qa_cli", "asset_baker", "binding_generator"))]
try:
    from observation import replay as frame
    from nova_baker.placement_patch import plan_patch, verify_patch
    from preview_override import prepare_request, propose
finally:
    del sys.path[:4]


SCENE = "assets/scene.json"
ADDRESS = dict(rootGuid="c300000000000021", placements=["17", "4"], node="9", component="11",
               typeGuid="d100000000000001", stableId="2", field="opacity")
OLD = dict(effective=1, overrideExists=False)
POINT = (680, 258)


def proof_pin(proof):
    raw = json.dumps(proof, sort_keys=True, allow_nan=False, separators=(",", ":")).encode()
    return sha256(raw).hexdigest()


def ensure(value, message):
    # An assertion failure in a test double must not count as an expected
    # ValueError from the proposal or patch verifier, even in python -O.
    if not value:
        raise AssertionError(message)


class Recorded:
    """Offline test double for injected failure paths. Cannot start a process."""

    def __init__(self, root, proof):
        self.root = root
        self.project = root / "work"
        self.proof = deepcopy(proof)
        self.stage = "before"
        self.calls = []
        self.fail = None
        self.policy = dict(target=deepcopy(ADDRESS), point=list(POINT), expected=dict(OLD), write=.5,
                           region=[668, 246, 692, 270], size=[960, 540], red=[255, 176], tolerance=1)

    @property
    def pin(self):
        return proof_pin(self.proof)

    def observe(self):
        return deepcopy(self.proof)

    def recheck(self, proof):
        self.calls.append(self.stage)
        if self.fail == self.stage:
            raise ValueError("closed host " + self.stage)
        if self.pin != proof_pin(proof):
            raise ValueError("stale proof")
        return self.observe()


def negative_cases(a_root, b_root, pins, recorded_request):
    """Recreate both proofs and vary one input at a time on private copies."""
    original = frame.inspect_trace(a_root, pin=pins["a"])
    result = frame.inspect_trace(b_root, pin=pins["b"])
    source, preview = frame.snapshot(a_root / "work"), frame.snapshot(b_root / "work")
    collected = {}

    def reject(label, action):
        ensure(label not in collected, label)
        try:
            action()
        except ValueError as error:
            ensure(str(error).strip(), f"missing refusal explanation: {label}")
            collected[label] = str(error)
        else:
            raise AssertionError(f"accepted {label}")

    def prepare(host, **changes):
        params = dict(point=POINT, address=deepcopy(ADDRESS), value=.5)
        return prepare_request(host, host.observe(), **(params | changes))

    def plan():
        return plan_patch(source, ADDRESS, expected=OLD, raw_value=b"0.5")

    def verify(files):
        return verify_patch(source, files, ADDRESS, expected=OLD, raw_value=b"0.5")

    candidate, edit = plan()
    ensure(candidate == preview and verify(candidate) == edit, "device used a different candidate")
    request = prepare(Recorded(a_root, original))
    ensure(request == recorded_request, "recorded request not reproducible")

    # Scope and reference failures are distinct: the former can be valid
    # projects with an extra space or a change to another card's template.
    scene = candidate[SCENE]
    reject("extra-space", lambda: verify(candidate | {SCENE: scene + b" "}))
    reject("extra-file", lambda: verify(candidate | {"assets/extra.json": b"{}"}))
    reject("removed-file", lambda: verify({k: v for k, v in candidate.items() if k != "assets/health.json"}))
    reject("no-insertion", lambda: verify(source))
    reject("left-renamed", lambda: verify(candidate | {SCENE: scene.replace(b"LeftCard", b"Renamed")}))
    reject("wrong-value", lambda: verify(candidate | {SCENE: scene.replace(b"0.5", b"0.25")}))
    reject("wrong-lexeme", lambda: verify(candidate | {SCENE: scene.replace(b"0.5", b"0.50")}))
    reject("bad-override", lambda: verify(candidate | {SCENE: scene.replace(b'["4"]', b'["99"]')}))
    reject("shared-template", lambda: verify(candidate | {"assets/sword.json": source["assets/sword.json"] + b" "}))
    reject("unchanged-value-new-version", lambda: verify_patch(
        source | {"types.json": source["types.json"] + b" "}, candidate, ADDRESS,
        expected=OLD, raw_value=b"0.5"))
    damaged = source["assets/card.json"].replace(b"ui/sword", b"ui/missing")
    ensure(damaged != source["assets/card.json"], "bad reference injection missed")
    reject("bad-reference", lambda: plan_patch(source | {"assets/card.json": damaged}, ADDRESS,
                                               expected=OLD, raw_value=b"0.5"))
    reject("existing-override", lambda: plan_patch(candidate, ADDRESS, expected=OLD, raw_value=b"0.5"))
    reject("wrong-old-value", lambda: plan_patch(source, ADDRESS, expected=dict(OLD, effective=.75),
                                                raw_value=b"0.5"))
    reject("out-of-range", lambda: plan_patch(source, ADDRESS, expected=OLD, raw_value=b"1.01"))
    ensure(verify(candidate) == edit, "valid candidate rejected after patch failure")

    for name, payload in {
            "ui-only": dict(point=(720, 270)),
            "left": dict(point=(200, 258), address=dict(ADDRESS, placements=["16", "4"])),
            "shared-owner": dict(address=dict(ADDRESS, rootGuid="c300000000000022", placements=["4"])),
            "other-field": dict(address=dict(ADDRESS, stableId="12")),
            "wrong-component": dict(address=dict(ADDRESS, component="12")),
            "unapproved-value": dict(value=.25),
    }.items():
        reject(name, lambda: prepare(Recorded(a_root, original), **payload))

    def inject(host, **values):
        first = host.proof["frames"][1]
        for binding in first["draws"] + first["instances"]:
            if binding["tag"] == 1017:
                binding.update(values)

    for name, payload in {
            "dynamic-factory": dict(dynamic=True),
            "same-value-mask": dict(runtimeOverride=True),
            "different-runtime": dict(runtime=.75),
            "older-source": dict(sourceDigest="a" * 64),
            "stale-instance": dict(generation=2)
    }.items():
        host = Recorded(a_root, original)
        inject(host, **payload)
        reject(name, lambda: prepare(host))

    for name in ("hidden-second-instance", "ambiguous-image"):
        host = Recorded(a_root, original)
        row = host.proof["frames"][1]
        for key in ("draws", "instances"):
            match = next(item for item in row[key] if item["tag"] == 1017)
            duplicate = dict(match, tag=2017, instance="Scene/other", order=4)
            if name == "hidden-second-instance":
                duplicate["rect"] = [0, 0, 24, 24]
            row[key].append(duplicate)
        reject(name, lambda: prepare(host))

    def forbidden(_):
        raise AssertionError("an out-of-scope request reached the preview provider")

    # Recompute the request digest on purpose. A freshly serialized wrong
    # request still has to match the reviewed read set and the current view.
    for name, patch in {
            "request-other-card": dict(target=dict(ADDRESS, placements=["16", "4"])),
            "request-old-value": dict(expected=dict(OLD, effective=.5)),
            "request-same-number-boolean": dict(expected=dict(OLD, effective=True)),
            "request-other-value": dict(write=.75),
            "request-extra-write": dict(otherFile="assets/card.json"),
            "request-missing-reads": dict(readSet={SCENE: request["readSet"][SCENE]}),
            "request-other-session": dict(base=dict(request["base"], session="another")),
            "request-other-frame": dict(base=dict(request["base"], frame=2)),
            "request-other-generation": dict(base=dict(request["base"], generation=2)),
            "request-other-site": dict(point=[720, 270]),
    }.items():
        altered = deepcopy(request)
        altered.update(patch)
        del altered["requestId"]
        altered["requestId"] = proof_pin(altered)
        host = Recorded(a_root, original)
        reject(name, lambda: propose(host, host.observe(), altered, forbidden))

    host = Recorded(a_root, original)
    reject("broken-pin", lambda: propose(host, host.observe(), dict(request, requestId="0" * 64), forbidden))
    stale = host.observe()
    stale["frames"][1]["receipt"]["value"] += 1
    reject("wrong-fence", lambda: propose(host, stale, request, forbidden))
    host.fail = "before"
    reject("closed-before", lambda: propose(host, original, request, forbidden))

    def boundary(name):
        a = Recorded(a_root, original)
        b = Recorded(b_root, result)
        req = deepcopy(request)
        view = b.proof["frames"][1]
        if name == "shared-workspace":
            b.project = a.project
        elif name == "same-process":
            view["pid"] = original["frames"][1]["pid"]
        elif name == "changed-gameplay":
            view["clicks"] += 1
        elif name == "changed-build":
            view["receipt"]["applicationBuild"] = "b" * 64
        elif name == "unpresented":
            view["receipt"]["presented"] = False
        elif name == "stale-preview":
            view["receipt"]["presentQpc"] = original["frames"][1]["receipt"]["presentQpc"]
        elif name == "changed-readback":
            view["readback"] = "a" * 64
        elif name == "masked-preview":
            inject(b, runtimeOverride=True)
        elif name == "changed-left":
            for item in view["draws"] + view["instances"]:
                if item["tag"] == 1016:
                    item["runtime"] = .5
        elif name == "closed-during":
            a.fail = "during"
        elif name == "closed-after":
            a.fail = "after"

        @contextmanager
        def offer(files):
            ensure(files == candidate, "wrong bytes sent to preview provider")
            a.stage = "during"
            try:
                if name == "policy-changed":
                    a.policy["write"] = .25
                if name == "request-changed":
                    req["write"] = .25
                if name == "provider-error":
                    raise ValueError("candidate load refused")
                yield b
            finally:
                a.stage = "after"

        reject(name, lambda: propose(a, a.observe(), req, offer))
        ensure(a.stage == "after" and "after" in a.calls, f"{name}: original not rechecked on exit")
        if name in ("closed-during", "closed-after"):
            ensure(a.fail in a.calls and "closed host" in collected[name], "failure missed its stage")
        ensure(prepare(Recorded(a_root, original)) == request, f"{name}: cannot prepare after failure")

    for name in ("shared-workspace", "same-process", "changed-gameplay", "changed-build",
                 "unpresented", "stale-preview", "changed-readback", "masked-preview",
                 "changed-left", "closed-during", "closed-after", "policy-changed",
                 "request-changed", "provider-error"):
        boundary(name)

    ensure(request == recorded_request and source == frame.snapshot(a_root / "work") and
           preview == frame.snapshot(b_root / "work"), "inputs changed after fault injection")
    ensure(plan() == (preview, edit), "could not recover the original candidate")
    return collected
