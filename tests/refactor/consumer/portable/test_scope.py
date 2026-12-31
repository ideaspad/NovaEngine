"""Synthetic Play envelopes. No game, renderer or prior recording is needed."""
from contextlib import redirect_stdout
from hashlib import sha256
import importlib.util
import io
import json
from pathlib import Path
import tempfile
import unittest


spec = importlib.util.spec_from_file_location("counter_scope", Path(__file__).with_name("scope.py"))
scope = importlib.util.module_from_spec(spec)
spec.loader.exec_module(scope)


def fixture(image, changed):
    def card(placement, instance, opacity):
        base = dict(typeGuid="d100000000000001", stableId="2", layer="default",
                    file="catalog:78940a00adbb5d51a612ef85c7b8e723a7eb34e3a7e66eb3cdc6e0f830c77ab8",
                    path="/types/d100000000000001/fields/2/defaultText", value=1, runtime=1,
                    target=None, chain=["c300000000000021", "c300000000000022", "c300000000000023"],
                    placements=[placement, "4"])
        layers = [base]
        if opacity != 1:
            layers.append(dict(base, layer="placement", file="assets/scene.json",
                               path="/children/1/overrides/0/value", value=opacity, runtime=opacity))
        return dict(instance=instance, componentInstance=1, placements=[placement, "4"], node="9", component="11",
                    typeGuid="d100000000000001", fieldId="2", field="opacity", opacity=opacity, layers=layers)

    game = dict(world=1, scene=1, left=card("16", 3, 1), right=card("17", 6, .3 if changed else 1),
                requests=0, grants=0, bursts=0)
    receipt = dict(frame=1, device=1, epoch=1, completion=3, mount=0, texture=2, vendor=4318, adapter=9417,
                   records=23, drawCalls=5, submitted=1, readback=1, presented=1, status=0, beginQpc=10, endQpc=20)
    # Only the first frame's pixels and state are under test. Others provide the ordered envelope.
    names = "initial hover pressed cancelled disabled denied success expired reset reloaded".split()
    frames = [dict(name=name, file=name + ".rgba", mode=3, game=game, receipt=receipt, inputCount=count,
                   grants=0, requests=0, bursts=0, pressed=0, live=0, hover=0, feedback="",
                   revision=("b" if changed else "a") * 64, sha256=sha256(image).hexdigest())
              for name, count in zip(names, (0, 1, 2, 3, 6, 9, 12, 12, 13, 14), strict=True)]
    inputs = []
    for i, action in enumerate((512, 513, 514, 49, 513, 514, 50, 513, 514, 51, 513, 514, 82, 116), 1):
        key = action if action < 256 else 0
        x, y = (0, 0) if key else (420, 200) if i == 3 else (704, 262)
        inputs.append(dict(message=256 if key else action, key=key, x=x, y=y, serial=i, injected=1))
    return dict(schema=1, width=960, height=540, session=f"ce9f45ed-2331-4aba-be8a-a29ae101806{int(changed)}",
                pid=200 + int(changed), inputs=inputs, frames=frames)


class ScopeTests(unittest.TestCase):
    def setUp(self):
        work = tempfile.TemporaryDirectory()
        self.addCleanup(work.cleanup)
        self.a, self.b = (Path(work.name) / n for n in ("原始 录制", "第二份"))
        self.a.mkdir()
        self.b.mkdir()
        self.base = bytes(960 * 540 * 4)
        (self.a / "initial.rgba").write_bytes(self.base)
        self.first = self.write(self.a, fixture(self.base, False))
        self.change((640, 136), (759, 235), (664, 254), (695, 285))

    def change(self, *points):
        image = bytearray(self.base)
        for x, y in points:
            image[4 * (y * 960 + x) + 3] = 77
        (self.b / "initial.rgba").write_bytes(image)
        self.doc = fixture(image, True)
        self.last = self.write(self.b, self.doc)

    @staticmethod
    def write(folder, doc):
        data = doc if isinstance(doc, bytes) else json.dumps(doc).encode()
        (folder / "play.json").write_bytes(data)
        return sha256(data).hexdigest()

    def check(self, code, target="sword", *extra):
        args = ["--before", str(self.a), self.first, "--after", str(self.b), self.last]
        stream = io.StringIO()
        with redirect_stdout(stream):
            exit_code = scope.main(args + (["--scope", target] if target else []) + list(extra))
        answer = json.loads(stream.getvalue())
        self.assertEqual(exit_code, code, answer)
        self.assertIs(answer["matches"], code == 0)
        self.assertEqual("error" in answer, code == 2)
        return answer

    def test_explicit_scope(self):
        report = self.check(1)
        self.assertEqual(report["byRegion"], {"sword": 2, "gem": 2})
        self.assertEqual(report["outsideChanges"], 2)
        self.assertEqual(report["firstOutside"], [664, 254])
        self.assertEqual(self.check(0, "sword-and-gem")["changedPixels"], 4)
        self.change((740, 164))
        self.assertIsNone(self.check(0)["firstOutside"])
        self.assertEqual(self.check(1, "sword-and-gem")["missing"], ["gem"])

    def test_unrelated_and_missing_changes(self):
        self.change((640, 136), (664, 254), (760, 136), (695, 286), (8, 0))
        report = self.check(1, "sword-and-gem")
        self.assertEqual(report["outsideChanges"], 3)
        self.assertEqual(report["firstOutside"], [8, 0])
        self.change()
        self.assertEqual(self.check(1, "sword-and-gem")["missing"], ["sword", "gem"])

    def test_argument_and_pin_errors(self):
        self.check(2, None)
        self.check(2, "gem")
        self.check(2, "sword", "--scope", "sword-and-gem")
        self.last = self.first
        self.check(2)
        self.last = self.write(self.b, b'{"schema":1,"schema":1}')
        self.assertIn("duplicate field", self.check(2)["error"])

    def test_initial_image(self):
        image = self.b / "initial.rgba"
        image.write_bytes(self.base)
        self.check(2)
        image.write_bytes(b"short")
        self.doc["frames"][0]["sha256"] = sha256(b"short").hexdigest()
        self.last = self.write(self.b, self.doc)
        self.check(2)
        image.unlink()
        self.check(2)

    def test_resealed_mismatches(self):
        self.first = self.first.upper()
        row = self.doc["frames"][0]
        game = row["game"]
        right = game["right"]
        for obj, field, wrong in (
            (self.doc, "height", 541), (self.doc, "schema", True), (self.doc, "session", "bad"),
            (self.doc, "frames", [row]), (self.doc["inputs"][0], "injected", True),
            (row, "game", list(game)), (row, "receipt", list(row["receipt"])),
            (row, "file", "../initial.rgba"), (row, "name", "hover"), (row, "revision", "a" * 64),
            (row, "pressed", 17), (row, "grants", 1), (row, "inputCount", False), (game, "bursts", 1),
            (row["receipt"], "adapter", 123), (row["receipt"], "frame", 2),
            (row["receipt"], "submitted", True), (row["receipt"], "readback", 0),
            (row["receipt"], "status", 3), (row["receipt"], "endQpc", 1),
            (game["left"], "opacity", .3), (game["left"], "instance", 2), (right, "instance", 3),
            (right, "node", "99"), (right, "fieldId", "3"), (right, "placements", ["16", "4"]),
            (right, "opacity", True), (right["layers"][1], "value", .25),
            (right["layers"][1], "path", "/children/0/overrides/0/value"),
            (right["layers"][0], "chain", []), (right["layers"][1], "runtime", .5),
        ):
            with self.subTest(field=field, wrong=wrong):
                original = obj[field]
                obj[field] = wrong
                self.last = self.write(self.b, self.doc)
                self.check(2)
                obj[field] = original
        self.last = self.write(self.b, self.doc)
        self.check(0, "sword-and-gem")


if __name__ == "__main__":
    unittest.main()
