"""PLEDIT-01. Exercise a generated Starfall project in disposable copies.

Pass the bound project directory with --project. Point TEMP to an external
Windows volume with TxF and USN support. Each case creates a private copy.
"""
import argparse
import json
from pathlib import Path
import shutil
import sys
from tempfile import TemporaryDirectory
import unittest

ROOT = Path(__file__).resolve().parents[4]
sys.path[:0] = [str(ROOT / d) for d in ("tools/asset_baker", "tools/binding_generator")]
from nova_baker import edit_transaction as tx, scene_edits as edits
from nova_baker.placement_patch import plan_patch
from nova_baker.structured_graph import GraphError

HANGAR, SHIP = "c211000000000001", "c211000000000002"
SCENE, LEDGER = "Assets/hangar.json", "assets.ids.json"
THRUSTER = "f211000000000001"


def locals_in(snapshot):
    return [row["localId"] for row in json.loads(snapshot.files[SCENE])["children"]]


def events(snapshot):
    return json.loads(snapshot.files[LEDGER])["events"]


class StructureTests(unittest.TestCase):
    def setUp(self):
        temp = TemporaryDirectory(prefix="Nova 放置 ")
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name) / "Starfall"
        shutil.copytree(self.project, self.root)

    def commit(self, plan):
        result = tx.commit(plan, approved=plan.digest)
        self.assertEqual(result.files, plan.before.files | plan.updates)
        self.assertEqual(result.files, tx.snapshot(self.root).files)
        return result

    def test_add_undo_retire_and_reinsert(self):
        before = tx.snapshot(self.root)
        addition = edits.plan_add(before, HANGAR, "ship")
        self.assertEqual(set(addition.updates), {SCENE, LEDGER})
        self.assertEqual(tx.snapshot(self.root).files, before.files)
        after = self.commit(addition)
        self.assertEqual(locals_in(after), ["16", "17", "18"])
        self.assertEqual(events(after), events(before) + [dict(addLocal=HANGAR, localId="18")])
        graph = tx.graph(after)
        self.assertEqual([graph.resolve(HANGAR, [i], "9", "11", "speed").value
                          for i in locals_in(after)], [40, 40, 40])

        undo = edits.plan_undo_add(addition, after)
        removed = self.commit(undo)
        self.assertEqual(removed.files[SCENE], before.files[SCENE])
        self.assertEqual(events(removed), events(after) + [dict(retireLocal=HANGAR, localId="18")])
        with self.assertRaisesRegex(edits.StructureError, "reused_local"):
            edits.plan_reinsert(undo, removed, local_id="18")
        with self.assertRaisesRegex(edits.StructureError, "reused_local"):
            edits.plan_add(removed, HANGAR, "ship", local_id="18")
        reinsert, remap = edits.plan_reinsert(undo, removed)
        self.assertEqual(remap, {"18": "19"})
        restored = self.commit(reinsert)
        self.assertEqual(locals_in(restored), ["16", "17", "19"])
        self.assertEqual(events(restored), events(removed) + [dict(addLocal=HANGAR, localId="19")])

    def test_incomplete_proposal_rejected_and_retry_is_idempotent(self):
        before = tx.snapshot(self.root)
        addition = edits.plan_add(before, HANGAR, "ship")
        for target, payload in addition.updates.items():
            with self.subTest(target=target), self.assertRaisesRegex(tx.TransactionError, "invalid_candidate"):
                tx.plan(before, {target: payload}, action="incomplete")
        with self.assertRaisesRegex(tx.TransactionError, "approval_required"):
            tx.commit(addition, approved=before.digest)
        self.assertEqual(tx.snapshot(self.root).files, before.files)
        first = self.commit(addition)
        second = self.commit(addition)
        self.assertEqual(first.digest, second.digest)
        self.assertEqual(len(events(second)), len(events(before)) + 1)

    def test_reorder_preserves_exact_tokens_and_removal_keeps_position(self):
        # Mixed whitespace, escaped key, multiple occurrences of the same
        # digits and a noncanonical float distinguish span edits from rewrites.
        head = b'{"schemaVersion":1,"type":"Scene","guid":"' + HANGAR.encode() + b'","key":"hangar","children":[\n'
        left = '{"localId":"16","name":"机库18","prefab":{"key":"ship"}}'.encode()
        right = br'{"local\u0049d": "17", "prefab":{"key":"ship"}}'
        sep, tail = b' ,\r\n\t', b'\n]}\r\n'
        (self.root / SCENE).write_bytes(head + left + sep + right + tail)
        before = tx.snapshot(self.root)
        added = edits.plan_add(before, HANGAR, {"guid": SHIP})
        address = dict(rootGuid=HANGAR, placements=["18"], node="9", component="11",
                       typeGuid=THRUSTER, stableId="1", field="speed")
        files, _ = plan_patch(before.files | added.updates, address,
                              expected=dict(effective=40, overrideExists=False), raw_value=b"6.000e1")
        compound = tx.plan(before, {key: files[key] for key in added.updates}, action="add with override")
        current = self.commit(compound)
        self.assertEqual(edits.plan_undo_add(compound, current).updates[SCENE], before.files[SCENE])
        third = current.files[SCENE].removeprefix(head + left + sep + right + sep).removesuffix(tail)
        self.assertIn(b"6.000e1", third)
        reordered = edits.plan_reorder(current, HANGAR, ["18", "16", "17"])
        self.assertEqual(reordered.updates, {SCENE: head + third + sep + left + sep + right + tail})
        moved = self.commit(reordered)
        self.assertEqual(moved.files[LEDGER], current.files[LEDGER])
        graph = tx.graph(moved)
        self.assertEqual([graph.resolve(HANGAR, [i], "9", "11", "speed").value
                          for i in locals_in(moved)], [60, 40, 40])
        removal = edits.plan_remove(moved, HANGAR, "18")
        removed = self.commit(removal)
        self.assertEqual(removed.files[SCENE], before.files[SCENE])
        reinsert, remap = edits.plan_reinsert(removal, removed, local_id="42")
        self.assertEqual(remap, {"18": "42"})
        restored = self.commit(reinsert)
        expected = head + third.replace(b'"18"', b'"42"') + sep + left + sep + right + tail
        self.assertEqual(restored.files[SCENE], expected)
        self.assertEqual(tx.graph(restored).resolve(HANGAR, ["42"], "9", "11", "speed").value, 60)

    def test_reject_dangling_external_override(self):
        wing = "c211000000000003"
        inner = dict(schemaVersion=1, guid=wing, key="wing", type="Prefab",
                     children=[dict(localId="18", prefab={"key": "ship"})])
        (self.root / "Assets/wing.json").write_bytes(json.dumps(inner).encode())
        outer = json.loads((self.root / SCENE).read_bytes())
        outer["children"][1].update(prefab={"key": "wing"}, overrides=[
            dict(placements=["18"], node="9", component="11", field="speed", value=80)])
        (self.root / SCENE).write_bytes(json.dumps(outer).encode())
        ledger = json.loads((self.root / LEDGER).read_bytes())
        ledger["events"].append(dict(allocate=wing, key="starfall:wing", locals=["18"]))
        (self.root / LEDGER).write_bytes(json.dumps(ledger).encode())
        before = tx.snapshot(self.root)
        self.assertEqual(tx.graph(before).resolve(HANGAR, ["17", "18"], "9", "11", "speed").value, 80)
        with self.assertRaises(ValueError) as caught:
            edits.plan_remove(before, wing, "18")
        cause = caught.exception
        while not isinstance(cause, GraphError) and cause.__cause__:
            cause = cause.__cause__
        self.assertIsInstance(cause, GraphError)
        self.assertEqual((cause.code, cause.file, cause.path),
                         ("missing_placement", SCENE, ("children", 1, "overrides", 0, "placements", 0)))
        self.assertEqual(tx.snapshot(self.root).files, before.files)

    def test_nested_siblings_and_first_child_undo(self):
        before = tx.snapshot(self.root)
        first = edits.plan_add(before, HANGAR, "ship", parent_id="16")
        current = self.commit(first)
        self.assertEqual(edits.plan_undo_add(first, current).updates[SCENE], before.files[SCENE])
        current = self.commit(edits.plan_add(current, HANGAR, "ship", parent_id="16"))
        with self.assertRaisesRegex(edits.StructureError, "non_leaf_placement"):
            edits.plan_remove(current, HANGAR, "16")
        with self.assertRaisesRegex(edits.StructureError, "invalid_sibling_order"):
            edits.plan_reorder(current, HANGAR, ["17", "18"], parent_id="16")
        ordered = self.commit(edits.plan_reorder(current, HANGAR, ["19", "18"], parent_id="16"))
        self.assertEqual(locals_in(ordered), ["16", "17"])
        nested = json.loads(ordered.files[SCENE])["children"][0]["children"]
        self.assertEqual([child["localId"] for child in nested], ["19", "18"])
        self.assertEqual(ordered.files[LEDGER], current.files[LEDGER])

    def test_invalid_requests_have_no_side_effects(self):
        before = tx.snapshot(self.root)
        for local in ("0", "01", "16", "17", 18, True, [], str(2**64)):
            with self.subTest(local=local), self.assertRaises(edits.StructureError):
                edits.plan_add(before, HANGAR, "ship", local_id=local)
        for order in (["16"], ["16", "16"], ["16", "17"], ["17", 16], ["17", "18"], "17", None):
            with self.subTest(order=order), self.assertRaises(edits.StructureError):
                edits.plan_reorder(before, HANGAR, order)
        for prefab, reason in (("hangar", "wrong_type"), ("absent", "missing_target"),
                               ({"key": "ship", "guid": SHIP}, "invalid_reference")):
            with self.subTest(prefab=prefab), self.assertRaisesRegex(ValueError, reason):
                edits.plan_add(before, HANGAR, prefab)
        with self.assertRaisesRegex(edits.StructureError, "missing_node"):
            edits.plan_remove(before, SHIP, "11")
        with self.assertRaisesRegex(edits.StructureError, "missing_placement"):
            edits.plan_remove(before, SHIP, "9")
        with self.assertRaises(tx.TransactionError) as cycle:
            edits.plan_add(before, SHIP, "ship")
        self.assertEqual(cycle.exception.__cause__.code, "asset_cycle")
        self.assertEqual(tx.snapshot(self.root).files, before.files)

    def test_empty_children_and_maximum_used_local(self):
        current = tx.snapshot(self.root)
        for local in ("16", "17"):
            current = self.commit(edits.plan_remove(current, HANGAR, local))
        self.assertEqual(locals_in(current), [])
        high = str(2**64 - 1)
        addition = edits.plan_add(current, HANGAR, "ship", local_id=high)
        full = self.commit(addition)
        self.assertEqual(locals_in(full), [high])
        empty = self.commit(edits.plan_undo_add(addition, full))
        self.assertEqual(empty.files[SCENE], current.files[SCENE])
        next_add = self.commit(edits.plan_add(empty, HANGAR, "ship"))
        self.assertEqual(locals_in(next_add), ["1"])

    def test_stale_dependencies_cannot_authorize_structure(self):
        before = tx.snapshot(self.root)
        proposal = edits.plan_add(before, HANGAR, "ship")
        template = self.root / "Assets/ship.json"
        template.write_bytes(template.read_bytes() + b"\n")
        updated = tx.snapshot(self.root)
        with self.assertRaisesRegex(ValueError, "stale"):
            tx.commit(proposal, approved=proposal.digest)
        self.assertEqual(tx.snapshot(self.root).files, updated.files)
        change = edits.plan_add(updated, HANGAR, "ship")
        self.commit(change)
        template.write_bytes(template.read_bytes() + b" ")
        later = tx.snapshot(self.root)
        with self.assertRaisesRegex(ValueError, "stale"):
            edits.plan_undo_add(change, later)
        self.assertEqual(tx.snapshot(self.root).files, later.files)

    def test_same_bytes_new_revision_blocks_undo_and_reorder(self):
        before = tx.snapshot(self.root)
        addition = edits.plan_add(before, HANGAR, "ship")
        initial = self.commit(addition)
        proposal = edits.plan_reorder(initial, HANGAR, ["18", "16", "17"])
        template = self.root / "Assets/ship.json"
        template.write_bytes(template.read_bytes())
        current = tx.snapshot(self.root)
        self.assertEqual(current.files, initial.files)
        self.assertNotEqual(current.digest, initial.digest)
        with self.assertRaisesRegex(tx.TransactionError, "stale"):
            edits.plan_undo_add(addition, current)
        with self.assertRaisesRegex(tx.TransactionError, "stale"):
            tx.commit(proposal, approved=proposal.digest)
        self.assertEqual(tx.snapshot(self.root).files, current.files)

    def test_concurrent_sibling_edit_survives_undo_attempt(self):
        before = tx.snapshot(self.root)
        addition = edits.plan_add(before, HANGAR, "ship")
        self.commit(addition)
        path = self.root / SCENE
        source = json.loads(path.read_bytes())
        source["children"][0]["name"] = "更名"
        path.write_bytes(json.dumps(source).encode())
        current = tx.snapshot(self.root)
        with self.assertRaisesRegex(tx.TransactionError, "stale"):
            edits.plan_undo_add(addition, current)
        self.assertEqual(tx.snapshot(self.root).files, current.files)

    def test_inverse_rejects_unrelated_edits(self):
        before = tx.snapshot(self.root)
        addition = edits.plan_add(before, HANGAR, "ship")
        extra = dict(addition.updates)
        extra[SCENE] += b"\n"
        actual = tx.plan(before, extra, action="add and change unrelated bytes")
        current = self.commit(actual)
        with self.assertRaisesRegex(edits.StructureError, "wrong_operation"):
            edits.plan_undo_add(actual, current)
        with self.assertRaisesRegex(edits.StructureError, "wrong_operation"):
            edits.plan_reinsert(addition, current)
        self.assertEqual(tx.snapshot(self.root).files, current.files)

    def test_resume_removal_restores_original_slot_with_fresh_id(self):
        before = tx.snapshot(self.root)
        removal = edits.plan_remove(before, HANGAR, "16")
        old = {name: before.files[name] for name in removal.updates}
        operation = removal.digest
        self.commit(removal)
        after = tx.snapshot(self.root)
        with self.assertRaisesRegex(tx.TransactionError, "invalid_inverse"):
            tx.resume(after, operation, old | {SCENE: old[SCENE] + b" "})
        resumed = tx.resume(after, operation, old)
        proposal, remap = edits.plan_reinsert(resumed, after)
        self.assertEqual(remap, {"16": "18"})
        current = self.commit(proposal)
        self.assertEqual(locals_in(current), ["18", "17"])
        self.assertEqual(current.files[SCENE], before.files[SCENE].replace(b'"16"', b'"18"'))

    def test_moved_dependency_requires_a_new_plan(self):
        before = tx.snapshot(self.root)
        proposal = edits.plan_add(before, HANGAR, "ship")
        template = self.root / "Assets/ship.json"
        target = template.with_name("moved.json")
        self.assertTrue(target.resolve().is_relative_to(self.root.resolve()))
        self.assertFalse(target.exists())
        template.rename(target)
        current = tx.snapshot(self.root)
        with self.assertRaisesRegex(tx.TransactionError, "stale"):
            tx.commit(proposal, approved=proposal.digest)
        self.assertEqual(tx.snapshot(self.root).files, current.files)
        retry = self.commit(edits.plan_add(current, HANGAR, "ship"))
        self.assertEqual(tx.graph(retry).identities.paths[SHIP], "Assets/moved.json")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--project", required=True, type=Path, help="Bound Starfall project with types.json")
    options, remaining = parser.parse_known_args()
    StructureTests.project = options.project.resolve(strict=True)
    unittest.main(argv=[sys.argv[0], *remaining])
