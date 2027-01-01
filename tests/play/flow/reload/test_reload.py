"""CPU regression for the replay assertions, fixture provenance and review boundary."""
from __future__ import annotations

from copy import deepcopy
from hashlib import sha256
import importlib.util
import json
from pathlib import Path
import struct
import sys
import tempfile
import unittest
from unittest.mock import Mock

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
from reload_case import (ROOT, HANGAR, PORT, SHIP, button, click, hangar, inventory, original_png,
                         pins, scene, template, verify_window)


def load(name):
    spec = importlib.util.spec_from_file_location("source_reload_" + name, HERE / (name + ".py"))
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


manual, approved = load("run"), load("agent")


def project(game, name):
    return (ROOT / "games" / game.capitalize() / "Application/Project" / name.removeprefix("project/")).read_bytes()


def words(transform, tag, texture, obj=0):
    return [*struct.unpack("<6I", struct.pack("<6f", *transform)), 0xffffffff, tag, texture, obj]


def bay(speeds):
    items, records = [], []
    for i, n in enumerate((18, 16, 17)):
        speed = speeds[n - 16]
        x, y = 320 + speed / 2, 126 + 144 * i
        records += words((0, -96, x + 48, 96, 0, y - 48), 2000 + n, 1, n)
        items.append(dict(placement=str(n), speed=speed, dx=speed / 2, x=x, y=y, tag=2000 + n))
    return dict(name="ships", receipt=dict(records=3), rows=records,
                observation=dict(state=dict(screen="Hangar", items=items)))


def ui():
    left = dict(id="language", x=81, y=1454, width=378, height=152)
    right = dict(id="flight", x=600, y=1454, width=420, height=152)
    rows = words((378, 0, 81, 0, 152, 1454), 9, 10) + words((420, 0, 600, 0, 152, 1454), 11, 13)
    state = dict(chinese=True, launched=False, grounded=True, clicked=0, active=dict(placement="18", width=420))
    return dict(name="chinese", receipt=dict(records=2), rows=rows, edges=[dict(kind=3)],
                observation=dict(targets=[left, right], state=state))


class InputTests(unittest.TestCase):
    def test_all_64_frozen_png_sources_and_only_two_differences(self):
        for game, changed in (("starfall", "sky.png"), ("starport", "15.png")):
            table = pins(game)
            self.assertEqual([k for k in table["p"] if table["p"][k] != table["q"][k]], [changed])
            for theme in table:
                for path in table[theme]:
                    self.assertTrue(original_png(game, theme, path).startswith(b"\x89PNG"))

    def test_edit_by_stable_placement_preserves_others(self):
        for game, path, value in (("starfall", HANGAR, 80), ("starport", PORT, 420)):
            original = project(game, path)
            old = json.loads(original)["children"]
            changed = scene(original, game, value, first=game == "starfall")
            new = json.loads(changed)["children"]
            edited = new.pop(0 if game == "starfall" else 2)
            self.assertEqual(new, old[:2])
            self.assertEqual(edited["localId"], "18")
            self.assertEqual(edited["overrides"][-1]["value"], value)
            if game == "starport":
                self.assertEqual(edited["overrides"][0], old[-1]["overrides"][0])
            with self.assertRaises(ValueError):
                scene(changed, game, value)

    def test_template_edit_and_default_are_distinct(self):
        raw = project("starfall", SHIP)
        self.assertNotEqual(template(raw, 60), raw)
        self.assertNotIn(b"speed", template(raw, None))

    def test_prepare_then_edit_reordered_approved_copy(self):
        original = project("starfall", HANGAR)
        prepared = scene(original, "starfall", first=True)
        updated = scene(prepared, "starfall", 80, first=True)
        self.assertEqual(updated, scene(original, "starfall", 80, first=True))

    def test_corresponding_slot_and_identical_pixels_do_not_prove_a_visible_change(self):
        with tempfile.TemporaryDirectory() as folder:
            work = Path(folder)
            files = work / "window/output"
            files.mkdir(parents=True)
            a, b = dict(filename="a", screen="x"), dict(filename="b", screen="y")
            (files / "a").write_bytes(bytes(16))
            for pos in (0, 4, 12):
                data = bytearray(16)
                data[pos] = 1
                (files / "b").write_bytes(data)
                if pos == 4:
                    self.assertEqual(manual.isolated(work, a, b, 2, 2, (1, 0, 2, 1)), 1)
                else:
                    with self.assertRaises(ValueError):
                        manual.isolated(work, a, b, 2, 2, (1, 0, 2, 1))


class ObservationTests(unittest.TestCase):
    def test_annotations_cannot_replace_window_replies_or_f5_input(self):
        start = dict(ok=True, session="new")
        frames = [dict(ok=True, number=n, receipt=dict(completion=n), elapsed=0, sample=False, refresh=n-1,
                       edges=[]) for n in (1, 2)]
        end = dict(ok=True, closed=True, frames=2)
        commands = [dict(op="step", number=n, elapsed=0, sample=False, dropReadback=False, disconnect=False)
                    for n in (1, 2)]
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            (root / "commands.txt").write_text("\n".join(map(json.dumps, commands)) + "\nstop\n", encoding="utf8")
            (root / "replies.jsonl").write_text("\n".join(map(json.dumps, [start, *frames, end])), encoding="utf8")
            record = dict(closed=True, returncode=0, health=dict(submission=1), start=start,
                          frames=[dict(row, mouse=None) for row in frames], queries=[], exit=end,
                          steps=[dict(action="F5")], logs=inventory(root))
            verify_window(root, record)
            with self.assertRaises(ValueError):
                verify_window(root, record | dict(steps=[]))
            record["frames"][1]["receipt"] = dict(completion=99)
            with self.assertRaises(ValueError):
                verify_window(root, record)

    def test_hangar_order_and_same_total_wrong_ship(self):
        self.assertEqual(hangar(bay([40, 40, 80]), (40, 40, 80), first=True), [20, 20, 40])
        with self.assertRaises(ValueError):
            hangar(bay([40, 80, 40]), (40, 40, 80), first=True)
        with self.assertRaises(ValueError):
            hangar(bay([40, 40, 80]), (40, 40, 80))

    def test_misleading_state_but_stale_draw_command(self):
        moved = bay([40, 40, 80])
        moved["rows"] = bay([40, 40, 40])["rows"]
        with self.assertRaises(ValueError):
            hangar(moved, (40, 40, 80), first=True)

    def test_width_label_and_hit_are_checked_separately(self):
        button(ui(), True, 420)
        for changed in ("width", "texture", "hit", "identity"):
            f = ui()
            if changed == "width":
                f["rows"][10] = f["rows"][0]
            elif changed == "texture":
                f["rows"][18] = 11
            elif changed == "hit":
                f["observation"]["targets"][1]["x"] = 599
            else:
                f["observation"]["state"]["active"]["placement"] = "17"
            with self.assertRaises(ValueError):
                button(f, True, 420)

    def test_false_click_and_game_rejection_are_not_a_miss(self):
        miss = ui()
        click(miss, None)
        miss["observation"]["decision"] = dict(action="flight", accepted=False)
        for expected in (None, "flight"):
            with self.assertRaises(ValueError):
                click(miss, expected)

    def test_reject_mixed_application_evidence(self):
        keys = ("Nova.Desktop.dll", "business/manifest.json", "business/Game.Business.dll")
        pins0 = {k: sha256(k.encode()).hexdigest() for k in keys}
        record = dict(hwnd=12, pid=6, host=dict(presentation="device", sha256=pins0[keys[0]],
                      manifestSha256=pins0[keys[1]], moduleSha256=pins0[keys[2]]))
        manual.check_host(record, pins0)
        for key in keys:
            with self.assertRaises(ValueError):
                manual.check_host(record, pins0 | {key: "0" * 64})


class ApprovalTests(unittest.TestCase):
    def test_approval_binds_the_complete_project_and_live_frame(self):
        version = dict(version="v1", session="run", content="assets", value=40, observation="obs",
                       selected=dict(point=[340, 126], frame=6, submission=8, viewport="main"))
        plan = dict(frame=dict(session="run", sourceRevision="v1", contentRevision="assets", runtime=40,
                               **version["selected"]), revision="v1",
                    authority=dict(observation=dict(sha256="obs"), grant=dict(sha256="grant"),
                                   actor="qa-isolated-copy", permissions=["editSource"]),
                    readSet=dict(files={"Assets/hangar.json": dict(sha256="scene"),
                                        "Assets/ship.json": dict(sha256="prefab")}))
        proposal = dict(plan=plan, snapshot="v1")
        inputs = {HANGAR: "scene", SHIP: "prefab", "application.json": "host"}
        approved.binding(proposal, inputs, version, "grant")
        for other, current, grant in ((inputs | {SHIP: "new"}, version, "grant"),
                                      (inputs, version | dict(session="another"), "grant"),
                                      (inputs, version, "different")):
            with self.assertRaises(ValueError):
                approved.binding(proposal, other, current, grant)

    def test_session_local_sequence_cannot_redirect_a_query(self):
        old = dict(session="old", seq=1, command="language", role="read")
        flight = dict(session="current", seq=1, command="flight")
        missing = dict(session="current", seq=1, command=None, result="missing", state=None, receipt=None)
        for current in (flight, missing):
            edge = dict(session="current", history=[flight] if current is flight else [])
            for wrong in ("", "old", "current", "capture"):
                win = Mock()
                win.trace = dict(frames=[dict(session="old", name="switch", history=[old])])
                win.query.side_effect = [dict(ok=True, reply=old if wrong == "current" else current),
                                         dict(ok=True, reply=current if wrong == "old" else old)]
                win.supplement.return_value = dict(ok=wrong == "capture", reason="session_mismatch", reply=None)
                if wrong:
                    with self.assertRaises(ValueError):
                        approved.previous_command(win, edge)
                else:
                    report = approved.previous_command(win, edge)
                    self.assertEqual(report["currentCommand"], current["command"])
                    win.query.assert_called_with(1, session="old")
                    win.supplement.assert_called_once_with(1, session="old")

    def test_width_review_rejects_expansion_before_commit(self):
        raw = project("starport", PORT)
        path = "Assets/port.json"
        start = raw.index(b"378")
        proposal = dict(committed=False, plan=dict(requireRecheck=True, scope="source",
            frame=dict(hostBound=True, shared=["one"]), address=approved.address("starport"),
            before=dict(effective=378), after=dict(effective=420, overrideExists=True),
            references=dict(placement=1), target=dict(file=path, placements=["18"]), dynamicUsers="unknown",
            reload=dict(automatic=False, mode="explicit_reopen", progressLoss="unsaved_instance_state"),
            readSet=dict(files={path: dict(sha256=sha256(raw).hexdigest())}),
            change=dict(file=path, start=start, end=start+3, replacement="420"),
            writeSet={path: sha256(raw.replace(b"378", b"420")).hexdigest()}))
        self.assertEqual(approved.review("starport", proposal, raw, raw, False), raw.replace(b"378", b"420"))
        for wrong in (dict(writeSet={}), dict(frame=dict(hostBound=False)),
                      dict(address=approved.address("starfall")), dict(reload=dict(automatic=True))):
            refused = deepcopy(proposal)
            refused["plan"].update(wrong)
            with self.assertRaises(ValueError):
                approved.review("starport", refused, raw, raw, False)


if __name__ == "__main__":
    unittest.main()
