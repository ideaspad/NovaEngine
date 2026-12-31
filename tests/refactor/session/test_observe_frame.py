"""Unit tests without arguments, or offline verification of the five Windows recordings."""

import argparse
from copy import deepcopy
import hashlib
import json
from pathlib import Path
import subprocess
import sys
import unittest
from unittest.mock import patch

SESSION = Path(__file__).resolve().parent
TOOLS = SESSION.parents[2] / "tools" / "qa_cli"
sys.path.insert(0, str(TOOLS))
try:
    import observe_frame as obs
finally:
    del sys.path[0]


class Offline(unittest.TestCase):
    """Protocol and arithmetic tests only. None count as a presentation."""

    def setUp(self):
        self.identity = {k: 1 for k in obs.FRAME}
        self.identity.update(session="a", version=0, build="p", revision="r")
        self.present = dict(self.identity, present=1, records=1, edges=0, input=None,
                            presented=True, readback=True)
        self.row = dict(item=0, order=1, tag=10, lease=4, guid=5, localId=0,
                        rgba=0xff80ffff, opacity=1, matrix=[1, 0, 0, 0, 1, 0])
        self.draw = dict(self.identity, rows=[self.row])
        button = dict(x=0, y=0, width=1, height=1, tag=10, id=3, enabled=True)
        self.game = dict(id=1, runtimeGeneration=1, frame=1, version=0, width=1, height=1,
                         scale=1, offsetX=0, offsetY=0, layoutGeneration=1, layoutAfterGeneration=1,
                         layout=[button], layoutAfter=[button], edges=[], before={}, after={})
        self.images = {5: (1, 1, bytes([255, 255, 255, 255]))}

    def check(self, g, d, p):
        obs.check_frame(g, d, p, "a", [("p", "r", self.images)])

    def point(self, rows, pixel=bytes([255, 128, 255, 255])):
        return obs.sample((self.identity, self.game, rows, self.images, pixel), 0, 0)

    def test_identity_and_receipt(self):
        self.check(self.game, self.draw, self.present)
        for k in obs.IDENTITY:
            with self.subTest(field=k), self.assertRaises(ValueError):
                self.check(self.game, dict(self.draw, **{k: 99}), self.present)
        for k in ("presented", "readback"):
            with self.assertRaises(ValueError):
                self.check(self.game, self.draw, dict(self.present, **{k: False}))
        for k in ("frame", "version", "id", "runtimeGeneration", "width", "height"):
            with self.assertRaises(ValueError):
                self.check(dict(self.game, **{k: 0 if k != "version" else 1}), self.draw, self.present)
        for k in ("localId", "guid", "item", "order"):
            with self.assertRaises(ValueError):
                self.check(self.game, dict(self.draw, rows=[dict(self.row, **{k: 99})]), self.present)

    def test_partial_and_duplicate_log(self):
        data = b'RF_GAME {"frame":1}\n'
        for raw in (data, data * 2, b'RF_DRAW {"frame":1,"frame":1}\n'):
            with self.assertRaises(ValueError):
                list(obs.events(raw))
        with self.assertRaises(ValueError):
            obs.pinned(Path(__file__), "0" * 64)

    def test_candidate_is_not_contribution(self):
        base = self.point([self.row])
        self.assertEqual(obs.eligibility(base, base, 10), [])
        for opacity in (0, .5, 1):
            point = self.point([self.row, dict(self.row, tag=11, item=1, order=2, opacity=opacity)])
            self.assertEqual([x["weight"] for x in point["candidates"]], [opacity, 1 - opacity])
            self.assertEqual(bool(obs.eligibility(point, point, 10)), opacity != 0)
        self.assertTrue(obs.eligibility(base, self.point([self.row], bytes(4)), 10))
        self.assertTrue(obs.eligibility(base, self.point([self.row] * 2), 10))
        self.assertEqual(obs.hit_stack(self.game, 1, 0, "layout"), [])

    def test_current_and_historical_point(self):
        first = self.point([self.row])
        for field in obs.IDENTITY:
            changed = deepcopy(first)
            changed["identity"][field] = 9
            self.assertIn(field, obs.eligibility(first, changed, 10))
        self.assertTrue(obs.eligibility(first, None, 10))

    def test_mixed_or_stale_frames(self):
        versions = [("p", "r", self.images), ("q", "s", self.images)]
        second = dict(self.identity, frame=2, submission=2, value=2)
        game = dict(self.game, frame=2)
        files = {f: "" for f in ("stdout.log", "1.rgba", "2.rgba")}

        def observe(g, changes):
            def log(frame, identity):
                p = dict(self.present, **identity, present=identity["frame"])
                d = dict(self.draw, **identity)
                return b"RF_GAME " + obs.encode(frame) + b"RF_DRAW " + obs.encode(d) + b"RF_PRESENT " + obs.encode(p)

            data = log(self.game, self.identity) + log(g, dict(second, **changes))
            with patch.object(obs, "pinned", side_effect=[bytes(4), bytes(4)]):
                return obs.analyze(Path(), files, "a", versions, None, data)

        self.assertEqual(len(observe(game, {})), 2)
        for changed in (dict(submission=1), dict(value=1)):
            with self.assertRaisesRegex(ValueError, "replayed"):
                observe(game, changed)
        with self.assertRaisesRegex(ValueError, "stale mount"):
            observe(dict(game, version=1), dict(version=1, build="q", revision="s"))
        with self.assertRaisesRegex(ValueError, "stale target"):
            observe(game, dict(target=2))
        with self.assertRaisesRegex(ValueError, "stale input layout"):
            observe(dict(game, layout=[], layoutAfter=[]), {})
        with self.assertRaisesRegex(ValueError, "unknown business state"):
            observe(dict(game, after=None), {})

    def test_edge(self):
        event = dict(kind="uncapture", code=1, message=514, serial=1, generation=1, x=0, y=0, result="game")
        edge = dict(injected=True, hasPosition=True, index=0, kind=3, code=1, x=0, y=0, hit=3,
                    clicked=3, consumed=True, action=3, request=1, result="applied")
        obs.validate_edge(dict(self.game, edges=[edge]), event, 1)
        for k, v in dict(hit=None, x=1, y=1, injected=False, consumed=False, request=0, result="none").items():
            with self.subTest(field=k), self.assertRaises(ValueError):
                obs.validate_edge(dict(self.game, edges=[dict(edge, **{k: v})]), event, 1)


def same(a, b):
    return json.dumps(a, sort_keys=True) == json.dumps(b, sort_keys=True)


def verify(case, frames):
    """Independently fix the user actions and expected state before inspecting results."""
    fixture = "circuit-b.json" if case == "moved" else "circuit.json"
    reference = obs.decode((SESSION.parent / "fixtures" / fixture).read_bytes())

    def state(k):
        return dict(reference["initial"], level=reference["level"]) | reference[k]

    first, one, two = map(state, ("initial", "afterUndo", "afterSecondPress"))
    path = [(2, one)]
    if case in ("original", "moved"):
        path += [(2, two), (5, one)]
    elif case == "overlay":
        path.insert(0, (90, first))
    require = obs.require
    require(frames and frames[0]["input"] is None and not frames[0]["currentIssues"]
            and (frames[0]["tracked"]["x"], frames[0]["tracked"]["y"]) == (856, 262), "bad starting surface")
    expected = first
    index = 0
    frames_prev = None
    pointers = []
    keys = []
    for frame in frames:
        require(same(frame["before"], expected), "wrong prior puzzle state")
        event = frame["input"]
        edge = frame["edge"]
        if event and event["kind"] in ("capture", "uncapture"):
            require(index < len(path) * 2, "unexpected pointer")
            target, updated = path[index // 2]
            position = (685, 210) if case == "resize" else (700, 433) if target == 5 else (856, 262)
            release = index % 2 == 1
            require((event["x"], event["y"]) == position and event["code"] == 1
                    and event["kind"] == ("uncapture" if release else "capture"), "wrong pointer delivery")
            prior = frame["prior"]
            actual = frame["resulting"]
            require(edge["hit"] == target and edge["consumed"] and prior["buttons"][0]["id"] == target
                    and actual["identity"] == frame["identity"] and prior["identity"] == frames_prev["identity"],
                    "wrong hit or pixel association")
            top = prior["candidates"][0]
            require(top["tag"] == 3000 + target and top["matchesOpaqueReadback"],
                    f"{case} missing prior visual contribution at edge {index}")
            if target == 90:
                require("covered-or-missing" in frames_prev["firstIssues"]
                        and prior["buttons"][0]["enabled"] is False
                        and any(c["tag"] == 3002 and c["weight"] == 0 for c in prior["candidates"]),
                        "mask was not covering the button")
            else:
                require(not obs.eligibility(prior, prior, 3000 + target), "unverified input target")
                if not release:
                    require(not obs.eligibility(actual, actual, 3000 + target)
                            and prior["pixel"] != actual["pixel"], "missing held visual feedback")
            applied = release and target != 90
            require(edge["action"] == edge["clicked"] == (target if applied else 0)
                    and edge["result"] == ("applied" if applied else "none")
                    and bool(edge["request"]) == applied, "wrong business receipt")
            if release:
                expected = updated
            pointers.append(frame)
            index += 1
        elif event:
            require(event["code"] == 0 and not edge["request"] and not edge["hit"], "wrong experiment trigger")
            keys.append(event["kind"])
        require(same(frame["after"], expected), "wrong resulting puzzle state")
        frames_prev = frame
    require(index == len(path) * 2, "missing action")
    require(keys == (["press", "release"] * 2 if case in ("overlay", "swap") else []), "wrong experiment")
    check_stale(case, frames, pointers)
    return dict(frames=len(frames), hits=[p["edge"]["hit"] for p in pointers],
                requests=[p["edge"]["request"] for p in pointers], after=expected)


def check_stale(case, frames, pointers):
    require = obs.require
    first = frames[0]["identity"]
    require(first["width"] == 960 and first["height"] == 540 and first["version"] == 0, "bad initial frame")
    for frame in frames[1:]:
        require(frame["firstIssues"], "old observation still accepted")
    # The final click must use a new, visible and currently eligible surface.
    prior = pointers[-2]["prior"]
    key = prior["identity"]
    if case == "overlay":
        issues = obs.eligibility(frames[0]["tracked"], prior, 3002)
        require("layoutGeneration" in issues and "covered-or-missing" not in issues, "stale after unmask")
    if case == "resize":
        require((key["width"], key["height"]) == (768, 432)
                and first["targetGeneration"] < key["targetGeneration"], "missing resized surface")
        issues = obs.eligibility(frames[0]["tracked"], prior, 3002)
        require({"targetGeneration", "width", "height", "point"} <= set(issues), "stale after resize")
    if case == "swap":
        transitions = []
        for frame in frames:
            identity = frame["identity"]
            if not transitions or identity["version"] != transitions[-1]["version"]:
                transitions.append(identity)
        require([k["version"] for k in transitions] == [0, 1, 0], "missing content remount")
        p, q, again = transitions
        require(p["mount"] < q["mount"] < again["mount"] == key["mount"] and
                p["revision"] == again["revision"] != q["revision"], "wrong content generation")
        issues = obs.eligibility(frames[0]["tracked"], prior, 3002)
        require("mount" in issues and "revision" not in issues, "stale after identical content remount")
    else:
        require(all(f["identity"]["mount"] == first["mount"] for f in frames), "unexpected remount")


def integrate():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("build", "runs", "out"):
        parser.add_argument("--" + name, type=Path, required=True)
    parser.add_argument("--pin", required=True)
    args = parser.parse_args()
    try:
        args.out.mkdir(parents=True, exist_ok=False)
        sessions = set()
        results = {}
        for case in ("original", "moved", "overlay", "resize", "swap"):
            out = args.out / case
            invocation = [sys.executable, "-I", "-B", str(TOOLS / "observe_frame.py"),
                          "--build", str(args.build), "--runs", str(args.runs), "--pin", args.pin,
                          "--case", case, "--tag", "3002", "--out", str(out)]
            proc = subprocess.run(invocation, stdout=subprocess.PIPE, timeout=180)
            obs.require(proc.returncode == 0, "CLI rejected " + case)
            digest = proc.stdout.decode("ascii").strip()
            report = obs.decode(obs.pinned(out / "report.json", digest))
            obs.require(report["case"] == case and report["manifest"] == args.pin
                        and report["session"] not in sessions and report["writesAuthorized"] is False,
                        "wrong CLI receipt")
            sessions.add(report["session"])
            result = verify(case, report["frames"])
            results[case] = dict(result, session=report["session"], report=digest)
        data = obs.encode(dict(manifest=args.pin, cases=results))
        with (args.out / "results.json").open("xb") as handle:
            handle.write(data)
        print(hashlib.sha256(data).hexdigest())
    except (ValueError, TypeError, KeyError, IndexError, OSError, subprocess.SubprocessError) as exc:
        print(f"Verification failed: {exc}", file=sys.stderr)
        return 2
    return 0


if __name__ == "__main__":
    if any(a.startswith(("--build", "--runs", "--pin", "--out")) for a in sys.argv):
        raise SystemExit(integrate())
    unittest.main()
