"""RFFLOW-02 preflight refusals, recorded replay, and resealed counterexamples."""
from io import BytesIO
import os
from pathlib import Path
import sys
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parent))
try:
    import interactions as audit
finally:
    del sys.path[0]

encode = audit.source.pkg.canonical


def mouse(serial, message):
    return dict(serial=serial, message=message, x=704, y=262, injected=1, key=0)


def controls(enabled):
    return dict(rows=[dict(input="Receive", enabled=enabled, localId=17, action=1,
                           transform=dict(m00=1, m11=1, m01=0, m10=0, m02=660, m12=238),
                           bounds=dict(x=0, y=0, width=80, height=64),
                           clip=dict(x=660, y=238, width=80, height=64))])


class Preconditions(unittest.TestCase):
    def test_reload_releases_pressed_capture(self):
        p = audit.Player()
        p.press(mouse(1, 513), 513, 1, controls(True), False)
        self.assertEqual(p.pressed, 17)
        key = dict(serial=2, message=256, x=0, y=0, key=116, injected=1)
        p.press(key, 116, 2, controls(True), False)
        p.press(mouse(3, 514), 514, 3, controls(True), False)
        self.assertEqual((p.pressed, p.hover, p.issued), (0, 17, 0))
        for path, wrong in (("serial", 2), ("x", 224), ("injected", 0), ("message", 512), ("key", True)):
            with self.subTest(path=path), self.assertRaises(ValueError):
                p.press({**mouse(4, 513), path: wrong}, 513, 4, controls(True), False)

    def test_disabled_and_clipped_route(self):
        p = audit.Player(mode=1)
        disabled = controls(False)
        for i, button in enumerate((513, 514), 1):
            p.press(mouse(i, button), button, i, disabled, False)
        self.assertEqual((p.issued, p.hover), (0, 0))
        self.assertEqual(audit._hit(disabled, 704, 262)["input"], "Block")
        disabled["rows"][0]["clip"]["width"] = 44
        with self.assertRaises(ValueError):
            audit._hit(disabled, 704, 262)

    def test_wrong_assertions_fail_before_capture(self):
        p = audit.Player()
        for i, button in enumerate((513, 514), 1):
            p.press(mouse(i, button), button, i, controls(True), False)
        self.assertFalse(p.respond(1, False))
        self.assertEqual(p.denied_card, 17)
        for i, button in enumerate((513, 514), 3):
            p.press(mouse(i, button), button, i, controls(True), False)
        self.assertFalse(p.respond(1, True))
        self.assertEqual((p.requesting_card, p.denied_card), (17, 0))
        self.assertEqual(p.pending, 2)
        self.assertTrue(p.respond(2, True))
        self.assertFalse(p.respond(2, True))
        duplicate = dict(frame="duplicate", kind="response", qpc=3000, request=2,
                         accepted=True, applied=False, reason="duplicate")
        frame = dict(name="duplicate", waitStartQpc=3001, inputCount=4, eventCount=1, pressed=0,
                     hover=0, pending=False, mode=3, feedback=p.feedback, claimed=True, request=2)
        audit._actions(frame, p, [], [duplicate], None, (4, 0), 2000)
        for field, wrong in (("applied", True), ("accepted", False), ("request", 1),
                             ("qpc", 1900), ("qpc", 3002), ("reason", "stale")):
            with self.subTest(field=field), self.assertRaises(ValueError):
                audit._actions(frame, p, [], [{**duplicate, field: wrong}], None, (4, 0), 2000)

    def test_clock_units(self):
        audit._qpc_in(2000, 10000000, 190000, 210000)
        for qpc in (1700, 2300, True):
            with self.assertRaises(ValueError):
                audit._qpc_in(qpc, 10000000, 190000, 210000)


def altered(row, keys, value):
    # Copy only the changed branch. A large recording can contain thousands
    # of glyph commands. Other evidence is shared read-only.
    if not keys:
        if encode(row) == encode(value):
            raise AssertionError("not a mutation")
        return value
    out = row.copy()
    k = keys[0]
    out[k] = altered(row[k], keys[1:], value)
    return out


class Recording(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        root, pin = (os.environ.get("NOVA_REF_INTERACTION_" + name) for name in ("ROOT", "PIN"))
        if not root and not pin:
            raise unittest.SkipTest("no externally pinned interaction recording")
        if not root or not pin:
            raise ValueError("both interaction capture and pin required")
        cls.root = Path(root)
        cls.result = audit.verify(cls.root, pin=pin)
        cls.case = cls.root / "exercise"
        cls.directory = cls.case / "evidence"
        cls.trace = audit._record(cls.directory, "interaction.json")
        base = cls.root / "regression"
        cls.projects = tuple(audit.snapshot(base / name) for name in
                             ("normal/initial", "normal/work", "project/broken/project"))
        cls.refs = [audit._record(base / "normal/evidence", k + ".json") for k in ("initial", "applied")]
        cls.fault = audit._record(base / "normal/evidence", "broken.json")["fault"]

    def check_refusal(self, changes):
        with self.assertRaises(ValueError):
            audit._simulate(changes, self.directory, self.projects, self.refs, self.fault)

    def test_progression(self):
        self.assertEqual([self.result[k] for k in ("frames", "layouts", "inputs", "events", "issued", "grants")],
                         [25, 22, 14, 10, 2, 1])
        self.assertEqual(self.result["timed"]["boundary"]["targetUs"], 500000)
        self.assertGreaterEqual(self.result["timed"]["expired"]["actualUs"], 501000)

    def test_raw_actions_and_receipts(self):
        for key, n, attr, bad in (
                ("inputs", 0, "serial", 0), ("inputs", 0, "x", 224), ("inputs", 1, "key", 82),
                ("inputs", 2, "message", 513), ("inputs", 4, "injected", 0),
                ("events", 1, "applied", True), ("events", 4, "accepted", True),
                ("events", 5, "applied", True), ("events", 7, "request", 2),
                ("events", 8, "accepted", False), ("events", 9, "applied", True)):
            with self.subTest(key=key, n=n, attr=attr):
                self.check_refusal(altered(self.trace, [key, n, attr], bad))

    def test_wrong_identity_window_and_counts(self):
        for name, keys, wrong in (
            ("held", ["pressed"], 0), ("edited", ["pressed"], 17),
            ("edited", ["game", "right", "instance"], 3), ("edited", ["game", "left", "opacity"], .5),
            ("released", ["game", "requests"], 1), ("broken", ["fault", "offset"], 0),
            ("broken", ["revision"], audit.digest(self.projects[2])), ("repaired", ["reads"], []),
            ("disabled-ready", ["render", "view", "rows", 5, "enabled"], True),
            ("disabled", ["render", "view", "hits", 2, "action"], 1),
            ("edited", ["render", "view", "pick", "address", "placements", 0], "16"),
            ("pending", ["render", "view", "pick", "contributors", 0, "alpha"], 255),
            ("pending", ["render", "receipt", "drawCalls"], 1),
            ("denied-down", ["render", "view", "version"], 1),
            ("denied-pending", ["pending"], False), ("denied", ["game", "bursts"], 1),
            ("stale", ["claimed"], True), ("pending", ["request"], 1),
            ("birth", ["game", "grants"], 0), ("duplicate", ["game", "bursts"], 2),
            ("sample", ["qpc"], 1), ("second", ["render", "rightEvent"], 2),
            ("short", ["render", "receipt", "status"], 0), ("short", ["render", "file"], "short.rgba"),
            ("short", ["render", "capacity"], 2073600), ("retry", ["render", "receipt", "frame"], 21),
            ("retry", ["render", "source"], "second"), ("retry", ["render", "deltaUs"], 1000),
            ("retry", ["render", "right", "report", "live"], 11),
            ("fade", ["targetUs"], 375001), ("boundary", ["live"], 12),
            ("expired", ["render", "right", "report", "live"], 12),
        ):
            with self.subTest(name=name, field=keys):
                index = list(audit.ACTIONS).index(name)
                self.check_refusal(altered(self.trace, ["frames", index, *keys], wrong))

    def test_resealed_duplicate_success(self):
        self.reseal(altered(self.trace, ["events", 9, "applied"], True), {}, "duplicate event")

    def test_resealed_success_image_before_approval(self):
        # Interchange only the screenshot, then interchange the entire visible
        # presentation as well. In both cases all the file receipts agree.
        index = list(audit.ACTIONS).index("pending")
        donor = self.trace["frames"][-1]["render"]
        fake = (self.directory / "expired.rgba").read_bytes()
        for whole in (False, True):
            render = dict(self.trace["frames"][index]["render"], sha256=audit.sha(fake))
            if whole:
                render.update(quads=donor["quads"], labels=donor["labels"],
                              receipt=dict(render["receipt"], records=len(donor["quads"])))
            trace = altered(self.trace, ["frames", index, "render"], render)
            with self.subTest(whole=whole):
                self.reseal(trace, {self.directory / "pending.rgba": fake}, "领取中")

    def test_false_feedback_draw_list(self):
        frames = {f["name"]: f["render"] for f in self.trace["frames"]}
        for name, donor in (("held", "initial"), ("edited", "initial"),
                            ("broken", "repaired"), ("pending", "expired")):
            with self.subTest(name=name):
                i = list(audit.ACTIONS).index(name)
                frame = frames[name]
                other = frames[donor]
                changed = dict(frame, quads=other["quads"], labels=other["labels"],
                               receipt=dict(frame["receipt"], records=len(other["quads"])))
                self.check_refusal(altered(self.trace, ["frames", i, "render"], changed))

    def test_denied_only_marks_the_owner(self):
        index = list(audit.ACTIONS).index("denied")
        original = self.trace["frames"][index]["render"]
        # Restore the old global error rim at the left card. The right card
        # and the actual denial event are unchanged.
        changed = altered(self.trace, ["frames", index, "render", "quads", 3516, "rgba"], audit.CORAL)
        with self.assertRaisesRegex(ValueError, "wrong card 16 edge"):
            audit._simulate(changed, self.directory, self.projects, self.refs, self.fault)
        # A modified image with intact labels and commands must still fail.
        data = bytearray((self.directory / original["file"]).read_bytes())
        data[(244 * 960 + 120) * 4] ^= 1
        changed = altered(self.trace, ["frames", index, "render", "sha256"], audit.sha(data))
        self.reseal(changed, {self.directory / original["file"]: bytes(data)}, "altered the left card")

    def reseal(self, trace, replacements, reason):
        # Recompute all enclosing hashes, including the external capture pin.
        # No test writes to the recorded game or to another contributor's files.
        raw = encode(trace)
        save = audit._record(self.case, "save.json")
        commands = audit._lines(self.case, "commands.jsonl")
        commands[-1]["request"]["sha256"] = audit.sha(raw)
        save["done"] = commands[-1]["request"]
        files = {
            **replacements,
            self.directory / "interaction.json": raw, self.case / "save.json": encode(save),
            self.case / "commands.jsonl": b"".join(encode(row) + b"\n" for row in commands),
            self.case / "stdout.log": b"".join(encode(row["request"]) + b"\n" for row in commands),
        }
        header = audit._record(self.root, "summary.json")
        header["tracePin"] = audit.sha(raw)
        for file, data in files.items():
            header["files"][file.relative_to(self.root).as_posix()] = audit.sha(data)
        files[self.root / "summary.json"] = doc = encode(header)
        physical = Path.open

        def overlay(path, *args, **kwargs):
            return BytesIO(files[path]) if path in files else physical(path, *args, **kwargs)

        with patch.object(Path, "open", overlay):
            audit._exchange(self.case, trace, raw, self.projects)
            with self.assertRaisesRegex(ValueError, reason):
                audit.verify(self.root, pin=audit.sha(doc))

    def test_stale_save_or_out_of_order(self):
        physical = Path.read_bytes
        raw = physical(self.directory / "interaction.json")
        path = self.case / "saves.jsonl"
        original = audit._lines(self.case, "saves.jsonl")
        for n, key, wrong in ((0, "writeSet", {}), (1, "revisionAfter", "0" * 64), (2, "beginQpc", 1)):
            records = altered(original, [n, key], wrong)
            data = b"".join(encode(row) + b"\n" for row in records)
            with self.subTest(key=key), patch.object(Path, "read_bytes", lambda p: data if p == path else physical(p)):
                with self.assertRaises(ValueError):
                    audit._exchange(self.case, self.trace, raw, self.projects)


if __name__ == "__main__":
    unittest.main()
