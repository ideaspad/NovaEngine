"""PLEDIT-02 source checks. Use NOVA_EDIT_PORT_PROJECT for a generated project."""
from dataclasses import replace
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest


HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
from operate import BUTTON, CHINESE_GROUND, INHERITED, REPO, WIDENED, operate, propose
from nova_baker import edit_transaction as tx, placement_edit, scene_edits, state_edit
from nova_baker.placement_patch import PatchError
import declared_types
import library_metadata as lib


AUTHORING = REPO / "games/authoring/Starport"
SCENE = "Assets/port.json"
PREFAB = "Assets/launch.json"
LEDGER = "assets.ids.json"


def pin(project, catalog):
    raw = lib.canonical(catalog)
    (project / "types.json").write_bytes(raw.encode())
    path = project / "nova.project.json"
    doc = json.loads(path.read_bytes())
    doc["declarations"] = dict(path="types.json", version=1, sha256=lib.checksum(raw))
    path.write_bytes(lib.canonical(doc).encode())


def fixture(root):
    project = root / "project"
    generated = os.environ.get("NOVA_EDIT_PORT_PROJECT")
    if generated:
        return shutil.copytree(Path(generated), project)
    # The unit suite also runs without Roslyn. Generate a data-only catalog
    # from an isolated declaration input through the normal catalog checks.
    shutil.copytree(AUTHORING, project)

    def field(stable, name, kind, unit, low, high, default):
        return dict(stableId=stable, name=name, member=name.capitalize(), type=kind, unit=unit,
                    aliases=[], permissions=["create", "prefab", "read", "update"],
                    minimumText=low, maximumText=high, defaultText=default)

    button = dict(guid=BUTTON.type_guid, name="LaunchButton", provider="Starport",
                  managedType="Starport.LaunchButton", isValueType=False, retiredIds=[],
                  fields=[field("1", "width", "float32", "px", "1", "540", "378"),
                          field("2", "state", "int32", "state", "0", "2", "0")])
    managed = root / "managed.json"
    managed.write_bytes(lib.canonical(dict(schemaVersion=1, types=[button])).encode())
    pin(project, declared_types.build_catalog(managed=[managed]))
    return project


def apply(plan):
    return tx.commit(plan, approved=plan.digest)


def inspect(snapshot, state=CHINESE_GROUND):
    return state_edit.inspect_state(snapshot, BUTTON, state)


class StateEditTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.project = fixture(Path(temp.name))
        self.initial = tx.snapshot(self.project)

    def test_shared_requires_separate_split_and_value_authorizations(self):
        before = inspect(self.initial)
        self.assertEqual((before["shared"], before["resolvedState"], before["routes"]),
                         (True, 0, {0: "16", 2: "17"}))
        self.assertEqual(before["source"]["references"]["inRoot"], 2)
        for action in ("widen", "restore"):
            with self.subTest(action=action), self.assertRaisesRegex(PatchError, "shared_state"):
                propose(self.initial, action)
        split = propose(self.initial, "split")
        self.assertEqual(set(split.updates), {SCENE, LEDGER})
        self.assertEqual(tx.snapshot(self.project).files, self.initial.files)
        separate = apply(split)
        selected = inspect(separate)
        self.assertEqual(selected["routes"], {0: "16", 1: "18", 2: "17"})
        self.assertEqual(selected["selector"]["layer"], "placement")
        self.assertEqual(selected["source"]["layer"], "field")
        self.assertEqual(selected["source"]["runtime"], 378)
        self.assertEqual(json.loads(separate.files[LEDGER])["events"][-1],
                         dict(addLocal=BUTTON.scene, localId="18"))
        with self.assertRaisesRegex(PatchError, "cannot_split_state"):
            propose(separate, "split")
        widen = propose(separate, "widen")
        self.assertEqual(set(widen.updates), {SCENE})
        with self.assertRaisesRegex(tx.TransactionError, "approval_required"):
            tx.commit(widen, approved=split.digest)
        wide = apply(widen)
        self.assertEqual(wide.files[PREFAB], self.initial.files[PREFAB])
        self.assertEqual(wide.files[LEDGER], separate.files[LEDGER])
        self.assertEqual([inspect(wide, role)["source"]["runtime"] for role in (0, 1, 2)], [378, 420, 378])
        self.assertEqual(inspect(wide)["source"]["layer"], "placement")
        with self.assertRaisesRegex(PatchError, "override_mismatch"):
            propose(wide, "widen")
        after = apply(propose(wide, "restore"))
        self.assertEqual(after.files, separate.files)
        self.assertFalse(inspect(after)["source"]["override"]["supplied"])
        with self.assertRaisesRegex(PatchError, "override_mismatch"):
            propose(after, "restore")

    def test_reorder_rejects_old_plan_and_preserves_identity_and_inheritance(self):
        separate = apply(propose(self.initial, "split"))
        stale = propose(separate, "widen")
        moved = apply(scene_edits.plan_reorder(separate, BUTTON.scene, ["18", "16", "17"]))
        with self.assertRaisesRegex(tx.TransactionError, "stale"):
            apply(stale)
        wide = apply(propose(moved, "widen"))
        self.assertEqual(inspect(wide)["placement"], "18")
        self.assertEqual(inspect(wide)["source"]["path"], "/children/0/overrides/1/value")
        restored = apply(propose(wide, "restore"))
        self.assertEqual(restored.files, moved.files)
        raw = restored.files[PREFAB].replace(b"378", b"402")
        changed = apply(tx.plan(restored, {PREFAB: raw}, action="change template"))
        self.assertEqual(inspect(changed)["source"]["runtime"], 402)
        self.assertEqual(inspect(changed)["source"]["layer"], "field")

    def test_undo_retires_added_identity_and_next_split_uses_fresh_local(self):
        plan = propose(self.initial, "split")
        separate = apply(plan)
        reverted = apply(scene_edits.plan_undo_add(plan, separate))
        self.assertEqual(reverted.files[SCENE], self.initial.files[SCENE])
        self.assertEqual(json.loads(reverted.files[LEDGER])["events"][-1],
                         dict(retireLocal=BUTTON.scene, localId="18"))
        self.assertTrue(inspect(reverted)["shared"])
        replaced = apply(propose(reverted, "split"))
        self.assertEqual(inspect(replaced)["placement"], "19")
        widen = propose(replaced, "widen")
        wide = apply(widen)
        undone = apply(tx.undo_plan(widen, wide))
        self.assertEqual(undone.files, replaced.files)

    def test_invalid_role_or_field_id_never_changes_the_source(self):
        for role in (False, True, "1", 1.0):
            with self.subTest(role=role), self.assertRaisesRegex(PatchError, "invalid_state"):
                inspect(self.initial, role)
        for patch, failure in ((dict(selector_id="3"), "field_identity_mismatch"),
                               (dict(field_id="3"), "field_identity_mismatch"),
                               (dict(field_id="2", field="state"), "selector_is_target"),
                               (dict(scene=[]), "invalid_binding"),
                               (dict(fallback=False), "invalid_state"),
                               (dict(prefab_guid=BUTTON.scene), "prefab_identity_mismatch")):
            with self.subTest(patch=patch), self.assertRaisesRegex(ValueError, failure):
                state_edit.plan_split(self.initial, replace(BUTTON, **patch), CHINESE_GROUND, expected=INHERITED)
        with self.assertRaisesRegex(PatchError, "value_mismatch"):
            state_edit.plan_split(self.initial, BUTTON, CHINESE_GROUND, expected=dict(INHERITED, effective=377))
        with self.assertRaisesRegex(PatchError, "field_out_of_range"):
            state_edit.plan_split(self.initial, BUTTON, 3, expected=INHERITED)
        self.assertEqual(tx.snapshot(self.project).files, self.initial.files)

    def test_split_refuses_loss_of_shared_overrides_or_numeric_precision(self):
        shared = apply(placement_edit.plan_value(self.initial, BUTTON.address("16"),
                                                expected=INHERITED, raw_value=b"420"))
        with self.assertRaisesRegex(PatchError, "shared_overrides"):
            state_edit.plan_split(shared, BUTTON, CHINESE_GROUND, expected=WIDENED)
        self.assertEqual(tx.snapshot(self.project).files, shared.files)
        clean = apply(placement_edit.plan_restore(shared, BUTTON.address("16"), expected=WIDENED))
        raw = clean.files[PREFAB].replace(b"378", b"378.000000000000001")
        precise = apply(tx.plan(clean, {PREFAB: raw}, action="change authored precision"))
        self.assertEqual(inspect(precise)["source"]["runtime"], 378)
        with self.assertRaisesRegex(PatchError, "value_mismatch"):
            propose(precise, "split")

    def test_same_bytes_new_file_rejects_old_split_authorization(self):
        split = propose(self.initial, "split")
        replacement = self.project.parent / "replacement"
        replacement.write_bytes(self.initial.files[PREFAB])
        replacement.replace(self.project / PREFAB)
        with self.assertRaisesRegex(tx.TransactionError, "stale"):
            apply(split)
        changed = tx.snapshot(self.project)
        self.assertEqual(changed.files, self.initial.files)
        self.assertNotEqual(changed.digest, self.initial.digest)
        self.assertNotEqual(propose(changed, "split").digest, split.digest)

    def test_starport_requires_an_independent_control(self):
        missing = apply(scene_edits.plan_remove(self.initial, BUTTON.scene, "17"))
        with self.assertRaisesRegex(PatchError, "missing_independent_button"):
            propose(missing, "split")

    def test_duplicate_missing_and_nested_states_are_not_silently_resolved(self):
        for parent, failure in ((None, "ambiguous_state"), ("16", "nested_state")):
            with self.subTest(parent=parent):
                addition = scene_edits.plan_add(self.initial, BUTTON.scene, "launch", parent_id=parent)
                current = apply(addition)
                with self.assertRaisesRegex(PatchError, failure):
                    propose(current, "split")
                self.initial = apply(scene_edits.plan_undo_add(addition, current))
        missing = apply(scene_edits.plan_remove(self.initial, BUTTON.scene, "16"))
        with self.assertRaisesRegex(PatchError, "missing_fallback"):
            inspect(missing)

    def test_read_only_selector_does_not_leak_an_extra_placement(self):
        catalog = json.loads(self.initial.files["types.json"])
        catalog["types"][0]["fields"][1]["permissions"].remove("update")
        pin(self.project, catalog)
        before = tx.snapshot(self.project)
        with self.assertRaisesRegex(PatchError, "read_only"):
            propose(before, "split")
        self.assertEqual(tx.snapshot(self.project).files, before.files)

    def test_read_only_width_and_out_of_range_rejections(self):
        separate = apply(propose(self.initial, "split"))
        for raw in (b"0", b"541"):
            with self.subTest(raw=raw), self.assertRaisesRegex(PatchError, "field_out_of_range"):
                state_edit.plan_value(separate, BUTTON, CHINESE_GROUND, expected=INHERITED, raw_value=raw)
        catalog = json.loads(separate.files["types.json"])
        catalog["types"][0]["fields"][0]["permissions"].remove("update")
        pin(self.project, catalog)
        before = tx.snapshot(self.project)
        with self.assertRaisesRegex(PatchError, "read_only"):
            propose(before, "widen")
        self.assertEqual(tx.snapshot(self.project).files, before.files)

    def test_masked_or_shared_live_scope_is_rejected(self):
        live = placement_edit.LiveSelection("slot1", ("slot1", "slot2"), "instance")
        with self.assertRaisesRegex(PatchError, "shared_instance"):
            state_edit.plan_split(self.initial, BUTTON, CHINESE_GROUND, expected=INHERITED, live=live)
        wide = apply(propose(apply(propose(self.initial, "split")), "widen"))
        with self.assertRaisesRegex(PatchError, "masked"):
            state_edit.plan_restore(wide, BUTTON, CHINESE_GROUND, expected=WIDENED,
                                    live=replace(live, scope="source", masked=True))

    def test_live_split_requires_rechecking_the_observation_at_commit(self):
        live = placement_edit.LiveSelection("slot1", ("slot1", "slot2"), "source")
        split = state_edit.plan_split(self.initial, BUTTON, CHINESE_GROUND, expected=INHERITED, live=live)
        self.assertNotEqual(split.digest, propose(self.initial, "split").digest)
        with self.assertRaisesRegex(tx.TransactionError, "recheck_required"):
            apply(split)
        with self.assertRaisesRegex(tx.TransactionError, "stale"):
            tx.commit(split, approved=split.digest, recheck=lambda: False)
        self.assertEqual(tx.snapshot(self.project).files, self.initial.files)

    def test_cli_failure_is_structured_and_explicit_approval_is_bound(self):
        result = subprocess.run([sys.executable, "-I", "-B", "-S", "-X", "utf8", str(HERE / "operate.py"),
                                 "--project", str(self.project), "--action", "widen"], capture_output=True)
        self.assertEqual(result.returncode, 2, result.stderr)
        self.assertEqual(json.loads(result.stdout)["error"]["code"], "shared_state")
        preview = operate(self.project, "split", dry_run=True)
        self.assertFalse(preview["committed"])
        self.assertEqual(tx.snapshot(self.project).files, self.initial.files)
        report = operate(self.project, "split", approved=preview["plan"])
        self.assertEqual((report["committed"], report["placement"], report["width"]), (True, "18", 378))
        with self.assertRaisesRegex(PatchError, "isolated_project_required"):
            operate(AUTHORING, "split")


if __name__ == "__main__":
    unittest.main()
