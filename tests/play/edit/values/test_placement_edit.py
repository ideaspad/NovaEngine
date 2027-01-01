"""PLEDIT-02 placement identity, lexical edits and project transactions."""
from dataclasses import replace
from decimal import Decimal
from hashlib import sha256
import json
from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory
import unittest


ROOT = Path(__file__).resolve().parents[4]
sys.path[:0] = [str(ROOT / "tools" / item) for item in ("asset_baker", "binding_generator")]
try:
    from nova_baker import edit_transaction as tx
    from nova_baker import placement_edit
    from nova_baker import scene_edits
    from nova_baker.asset_impact import analyze_source
    from nova_baker.placement_edit import LiveSelection, restore_candidate, validate_live, verify_restore
    from nova_baker.placement_patch import PatchError, plan_patch
finally:
    del sys.path[:2]


SCENE, SHIP = "assets/hangar.json", "assets/ship.json"
ADDRESS = dict(rootGuid="c211000000000001", placements=["18"], node="9", component="11",
               typeGuid="f211000000000001", stableId="1", field="speed")
OLD = dict(effective=40, overrideExists=False)
FAST = dict(effective=80, overrideExists=True)


def encode(value):
    return (json.dumps(value, indent=2, ensure_ascii=False).replace("\n", "\r\n") + "\r\n").encode()


def row(field="speed", value=80):
    return dict(placements=[], node="9", component="11", field=field, value=value)


def project(*, rows=None, writable=True, speed=40):
    permissions = ["create", "read", "prefab"] + (["update"] if writable else [])
    field = dict(name="speed", member="Speed", stableId="1", type="float32", unit="px/s",
                 finite=True, referenceType=None, development=False, required=False,
                 aliases=["velocity"], permissions=permissions, minimumText="0",
                 maximumText=None, defaultText="15")
    thruster = dict(name="Thruster", guid=ADDRESS["typeGuid"], origin="managed",
                    managedType="Starfall.Thruster", provider="Starfall", isValueType=False,
                    retiredIds=[], fields=[field, dict(field, name="limit", member="Limit",
                                                        stableId="2", aliases=[])])
    types = encode(dict(schemaVersion=1, version=1, development=False, types=[thruster]))
    config = dict(namespace="game", assetRoots=["assets"], identityFiles=["assets.ids.json"],
                  declarations=dict(version=1, path="types.json", sha256=sha256(types).hexdigest()),
                  groups=dict(startup=["game:hangar"], onDemand=[]))
    ids = ["16", "17", "18"]
    children = [dict(localId=i, prefab=dict(key="ship"), name="飞船 " + i) for i in ids]
    if rows is not None:
        children[-1]["overrides"] = rows
    scene = dict(schemaVersion=1, guid=ADDRESS["rootGuid"], type="Scene", key="hangar", children=children)
    fields = {} if speed is None else dict(velocity=speed)
    component = dict(localId="11", type="Thruster", fields=fields)
    ship = dict(schemaVersion=1, guid="c211000000000002", type="Prefab", key="ship",
                children=[dict(localId="9", name="Ship", components=[component])])
    events = [dict(allocate=scene["guid"], key="game:hangar", locals=ids),
              dict(allocate=ship["guid"], key="game:ship", locals=["9", "11"])]
    return {"types.json": types, "nova.project.json": encode(config), "assets.ids.json": encode(dict(events=events)),
            SCENE: encode(scene), SHIP: encode(ship)}


def speeds(files):
    return [analyze_source(files, dict(ADDRESS, placements=[i]))["runtime"] for i in ("16", "17", "18")]


def reorder(files):
    scene = json.loads(files[SCENE])
    scene["children"].insert(0, scene["children"].pop())
    return files | {SCENE: encode(scene)}


class PlacementTests(unittest.TestCase):
    def test_stable_address_and_inheritance(self):
        source = project()
        fast, add = plan_patch(source, ADDRESS, expected=OLD, raw_value=b"80")
        self.assertEqual(speeds(fast), [40, 40, 80])
        self.assertEqual(add["before"]["path"], "/children/0/components/0/fields/velocity")
        self.assertEqual(source, project())
        invalid = r"field_out_of_range at assets/hangar\.json/children/2/overrides/0/value"
        with self.assertRaisesRegex(PatchError, invalid):
            plan_patch(fast, ADDRESS, expected=FAST, raw_value=b"-1")
        self.assertEqual(speeds(fast), [40, 40, 80])
        fixed, _ = plan_patch(fast, ADDRESS, expected=FAST, raw_value=b"60")
        moved = reorder(fixed)
        self.assertEqual(speeds(moved), [40, 40, 60])
        expected = dict(FAST, effective=60)
        inherited, edit = restore_candidate(moved, ADDRESS, expected=expected)
        self.assertEqual(verify_restore(moved, inherited, ADDRESS, expected=expected), edit)
        self.assertEqual(edit["before"]["path"], "/children/0/overrides/0/value")
        self.assertEqual(edit["after"]["authoredText"], "40")
        self.assertFalse(edit["after"]["overrideExists"])
        self.assertEqual(edit["replacement"], "")
        self.assertEqual(inherited, reorder(source))
        self.assertEqual(speeds(inherited), [40, 40, 40])
        self.assertEqual(speeds(inherited | {SHIP: project(speed=60)[SHIP]}), [60, 60, 60])
        self.assertEqual(speeds(inherited | {SHIP: project(speed=None)[SHIP]}), [15, 15, 15])
        again, _ = plan_patch(inherited, ADDRESS, expected=OLD, raw_value=b"80")
        self.assertEqual(speeds(again), [40, 40, 80])

    def test_remove_exact_member_and_preserve_aliases_and_siblings(self):
        other = row("limit", 80)
        for rows in ([row("velocity"), other], [other, row()], [row()]):
            with self.subTest(rows=rows):
                before = project(rows=rows)
                after, edit = restore_candidate(before, ADDRESS, expected=FAST)
                self.assertEqual(after, project(rows=[other] if len(rows) == 2 else None))
                self.assertEqual(after[SCENE], before[SCENE][:edit["start"]] + before[SCENE][edit["end"]:])
                for bad in (after | {SHIP: after[SHIP] + b" "}, after | {SCENE: after[SCENE] + b" "},
                            after | {"other": b"{}"}):
                    with self.assertRaisesRegex(PatchError, "unexpected_(edit|files)"):
                        verify_restore(before, bad, ADDRESS, expected=FAST)

    def test_restore_default_and_equal_value(self):
        source = project(rows=[row(value=15)], speed=None)
        after, edit = restore_candidate(source, ADDRESS, expected=dict(FAST, effective=15))
        self.assertEqual(after, project(speed=None))
        self.assertEqual((edit["after"]["layer"], edit["after"]["authoredText"]), ("default", "15"))
        self.assertEqual(edit["before"]["effective"], edit["after"]["effective"])

    def test_nested_placement_keeps_inner_override(self):
        source = project()
        squad = dict(schemaVersion=1, guid="c211000000000003", type="Prefab", key="squad",
                     children=[dict(localId="4", prefab=dict(key="ship"), overrides=[row(value=50)])])
        history = json.loads(source["assets.ids.json"])
        history["events"].append(dict(allocate=squad["guid"], key="game:squad", locals=["4"]))
        scene = json.loads(source[SCENE])
        scene["children"][-1]["prefab"]["key"] = "squad"
        source.update({SCENE: encode(scene), "assets/squad.json": encode(squad), "assets.ids.json": encode(history)})
        address = dict(ADDRESS, placements=["18", "4"])
        newer, _ = plan_patch(source, address, expected=dict(OLD, effective=50), raw_value=b"80")
        result, edit = restore_candidate(newer, address, expected=FAST)
        self.assertEqual(result, source)
        self.assertEqual(edit["after"]["file"], "assets/squad.json")
        self.assertEqual(edit["after"]["layer"], "placement")
        self.assertFalse(edit["after"]["overrideExists"])
        self.assertEqual(edit["after"]["effective"], 50)

    def test_first_member_in_unicode_scene(self):
        source = project()
        scene = json.loads(source[SCENE])
        last = scene["children"][-1]
        scene["children"][-1] = dict(overrides=[row()], **last)
        after, _ = restore_candidate(source | {SCENE: encode(scene)}, ADDRESS, expected=FAST)
        self.assertEqual(after, source)

    def test_explicit_verb_permission_and_preconditions(self):
        with self.assertRaisesRegex(PatchError, "invalid_snapshot"):
            placement_edit.plan_restore(project(rows=[row()]), ADDRESS, expected=FAST)
        with self.assertRaisesRegex(PatchError, "invalid_replacement"):
            plan_patch(project(rows=[row()]), ADDRESS, expected=FAST, raw_value=None)
        with self.assertRaisesRegex(PatchError, "missing_override"):
            restore_candidate(project(), ADDRESS, expected=OLD)
        with self.assertRaisesRegex(PatchError, "override_mismatch"):
            restore_candidate(project(rows=[row()]), ADDRESS, expected=OLD)
        with self.assertRaisesRegex(PatchError, "value_mismatch"):
            restore_candidate(project(rows=[row()]), ADDRESS, expected=dict(FAST, effective=60))
        with self.assertRaisesRegex(PatchError, "override_mismatch"):
            plan_patch(project(rows=[row()]), ADDRESS, expected=OLD, raw_value=b"80")
        with self.assertRaisesRegex(PatchError, "read_only"):
            plan_patch(project(writable=False), ADDRESS, expected=OLD, raw_value=b"80")
        readonly = project(rows=[row()], writable=False)
        self.assertEqual(speeds(readonly), [40, 40, 80])
        with self.assertRaisesRegex(PatchError, "read_only"):
            restore_candidate(readonly, ADDRESS, expected=FAST)
        with self.assertRaisesRegex(PatchError, "read_only"):
            plan_patch(readonly, ADDRESS, expected=FAST, raw_value=b"60")

    def test_expectation_uses_authored_precision(self):
        value = b"80.000000000000000000001"
        fast, _ = plan_patch(project(), ADDRESS, expected=OLD, raw_value=value)
        with self.assertRaisesRegex(PatchError, "value_mismatch"):
            restore_candidate(fast, ADDRESS, expected=FAST)
        expected = dict(FAST, effective=Decimal(value.decode()))
        restored, _ = restore_candidate(fast, ADDRESS, expected=expected)
        self.assertEqual(restored, project())

    def test_live_recheck(self):
        live = LiveSelection("a", ("a", "b"), "source")
        validate_live(live, replace(live, instances=("b", "a")))
        validate_live(LiveSelection("a", ("a",), "instance"))
        for code, extra in [
                ("shared_instance", dict(scope="instance")), ("stale_instance", dict(selected="")),
                ("ambiguous_instance", dict(instances=())), ("ambiguous_instance", dict(instances=("a", ""))),
                ("ambiguous_instance", dict(instances=("a", "a"))), ("invalid_scope", dict(scope="session")),
                ("masked", dict(masked=True)), ("incomplete_instances", dict(complete=False)),
                ("stale_instance", dict(selected="b")), ("stale_instance", dict(instances=("a", "c")))]:
            with self.subTest(extra=extra), self.assertRaisesRegex(PatchError, code):
                validate_live(live, replace(live, **extra))


@unittest.skipUnless(sys.platform == "win32", "The transaction backend requires Windows, NTFS and USN.")
class PlacementTransactionTests(unittest.TestCase):
    def setUp(self):
        temp = TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name) / "game"
        self.assertFalse(self.root.resolve().is_relative_to(ROOT), "Set TEMP outside the source tree")
        for key, data in project().items():
            path = self.root / key
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(data)
        self.start = tx.snapshot(self.root)
        self.first = placement_edit.plan_value(self.start, ADDRESS, expected=OLD, raw_value=b"80")
        self.assertEqual(set(self.first.updates), {SCENE})
        self.assertEqual(tx.snapshot(self.root).digest, self.start.digest)

    def test_approve_reread_retry_undo_restore(self):
        with self.assertRaisesRegex(tx.TransactionError, "approval_required"):
            tx.commit(self.first, approved=self.start.digest)
        fast = tx.commit(self.first, approved=self.first.digest)
        self.assertEqual(speeds(fast.files), [40, 40, 80])
        self.assertEqual(tx.commit(self.first, approved=self.first.digest).digest, fast.digest)
        change = placement_edit.plan_value(fast, ADDRESS, expected=FAST, raw_value=b"60")
        fixed = tx.commit(change, approved=change.digest)
        self.assertEqual(speeds(fixed.files), [40, 40, 60])
        inverse = tx.undo_plan(change, fixed)
        with self.assertRaisesRegex(tx.TransactionError, "approval_required"):
            tx.commit(inverse, approved=change.digest)
        back = tx.commit(inverse, approved=inverse.digest)
        self.assertEqual(back.files, fast.files)
        restore = placement_edit.plan_restore(back, ADDRESS, expected=FAST)
        inherited = tx.commit(restore, approved=restore.digest)
        self.assertEqual(inherited.files, project())
        inverse = tx.undo_plan(restore, inherited)
        self.assertEqual(tx.commit(inverse, approved=inverse.digest).files, back.files)

    def test_concurrent_template_same_bytes_invalidates_undo(self):
        fast = tx.commit(self.first, approved=self.first.digest)
        inverse = tx.undo_plan(self.first, fast)
        writer = ("import os,sys\nfrom pathlib import Path\np = Path(sys.argv[1])\n"
                  "s = p.stat()\np.write_bytes(p.read_bytes())\n"
                  "os.utime(p, ns=(s.st_atime_ns, s.st_mtime_ns))")
        subprocess.run([sys.executable, "-I", "-B", "-S", "-c", writer, self.root / SHIP],
                       check=True, timeout=30)
        self.assertNotEqual(tx.snapshot(self.root).digest, fast.digest)
        with self.assertRaisesRegex(tx.TransactionError, "stale"):
            tx.commit(inverse, approved=inverse.digest)
        self.assertEqual(tx.snapshot(self.root).files, fast.files)

    def test_keep_concurrent_template_change(self):
        changed = project(speed=60)
        (self.root / SHIP).write_bytes(changed[SHIP])
        with self.assertRaisesRegex(tx.TransactionError, "stale"):
            tx.commit(self.first, approved=self.first.digest)
        self.assertEqual(tx.snapshot(self.root).files, changed)

    def test_dependency_moved_since_preview(self):
        moved = self.root / "assets/renamed.json"
        (self.root / SHIP).rename(moved)
        with self.assertRaisesRegex(tx.TransactionError, "stale"):
            tx.commit(self.first, approved=self.first.digest)
        self.assertEqual((self.root / SCENE).read_bytes(), self.start.files[SCENE])
        self.assertEqual(moved.read_bytes(), self.start.files[SHIP])
        self.assertFalse((self.root / SHIP).exists())

    def test_reorder_restore_and_reauthorize(self):
        fast = tx.commit(self.first, approved=self.first.digest)
        stale = placement_edit.plan_restore(fast, ADDRESS, expected=FAST)
        move = scene_edits.plan_reorder(fast, ADDRESS["rootGuid"], ["18", "16", "17"])
        moved = tx.commit(move, approved=move.digest)
        self.assertEqual(speeds(moved.files), [40, 40, 80])
        with self.assertRaisesRegex(tx.TransactionError, "stale"):
            tx.commit(stale, approved=stale.digest)
        fresh = placement_edit.plan_restore(moved, ADDRESS, expected=FAST)
        restored = tx.commit(fresh, approved=fresh.digest)
        self.assertEqual(restored.files, reorder(project()))
        set_again = placement_edit.plan_value(restored, ADDRESS, expected=OLD, raw_value=b"80")
        self.assertEqual(tx.commit(set_again, approved=set_again.digest).files, moved.files)

    def test_bind_live_scope_and_recheck_before_commit(self):
        both = LiveSelection("world-a", ("world-a", "world-b"), "source")
        with self.assertRaisesRegex(PatchError, "shared_instance"):
            placement_edit.plan_value(self.start, ADDRESS, expected=OLD, raw_value=b"80",
                                      live=replace(both, scope="instance"))
        plan = placement_edit.plan_value(self.start, ADDRESS, expected=OLD, raw_value=b"80", live=both)
        reverse = replace(both, instances=tuple(reversed(both.instances)))
        same = placement_edit.plan_value(self.start, ADDRESS, expected=OLD, raw_value=b"80", live=reverse)
        self.assertEqual(plan.digest, same.digest)
        self.assertEqual(self.first.updates, plan.updates)
        self.assertNotEqual(self.first.digest, plan.digest)
        with self.assertRaisesRegex(tx.TransactionError, "recheck_required"):
            tx.commit(plan, approved=plan.digest)
        with self.assertRaisesRegex(PatchError, "stale_instance"):
            tx.commit(plan, approved=plan.digest,
                      recheck=lambda: validate_live(both, replace(both, instances=("world-b",))))
        self.assertEqual(tx.snapshot(self.root).files, project())

    def test_recheck_live_undo(self):
        selected = LiveSelection("world-a", ("world-a",), "instance")
        plan = placement_edit.plan_value(self.start, ADDRESS, expected=OLD, raw_value=b"80", live=selected)
        after = tx.commit(plan, approved=plan.digest, recheck=lambda: validate_live(selected, selected))
        inverse = tx.undo_plan(plan, after)
        with self.assertRaisesRegex(tx.TransactionError, "recheck_required"):
            tx.commit(inverse, approved=inverse.digest)
        restored = tx.commit(inverse, approved=inverse.digest, recheck=lambda: validate_live(selected, selected))
        self.assertEqual(restored.files, project())


if __name__ == "__main__":
    unittest.main()
