"""PLEDIT-01/02. Drive the public offline CLI in fresh processes on local NTFS."""
import argparse
from copy import deepcopy
from hashlib import sha256
import json
from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory
import unittest


ROOT = Path(__file__).resolve().parents[4]
CLI = ROOT / "tools/asset_baker/nova_edit.py"
PYTHON = [sys.executable, "-I", "-B", "-S", "-X", "utf8"]
SCENE, PREFAB, TYPE = "a701000000000001", "a701000000000002", "b701000000000001"
BOARD, PIECE, HISTORY = "Art/board.json", "Art/marker.json", "assets.ids.json"
ADD = dict(op="add", scene=SCENE, prefab="marker")
ADDRESS = dict(rootGuid=SCENE, placements=["12"], node="3", component="4",
               typeGuid=TYPE, field="size", stableId="1")
BINDING = dict(scene=SCENE, prefab="marker", prefab_guid=PREFAB, node="3", component="4",
               type_guid=TYPE, selector="variant", selector_id="2", field="size", field_id="1")
BASE = dict(effective=24, overrideExists=False)
SET = dict(op="set", address=ADDRESS, expected=BASE, value=48)


def encode(value):
    return (json.dumps(value, ensure_ascii=False, indent=2).replace("\n", "\r\n") + "\r\n").encode()


def project(root):
    def field(name, stable, kind, default):
        return dict(name=name, member=name.title(), stableId=stable, type=kind, unit="unit",
                    finite=kind == "float32", referenceType=None, development=False, required=False,
                    aliases=[], permissions=["create", "prefab", "read", "update"],
                    minimumText="0", maximumText=None, defaultText=default)

    fields = [field("size", "1", "float32", "6"), field("variant", "2", "int32", "0")]
    marker = dict(name="Marker", guid=TYPE, origin="managed", managedType="Grid.Marker",
                  provider="Grid", isValueType=False, retiredIds=[], fields=fields)
    types = encode(dict(schemaVersion=1, version=1, development=False, types=[marker]))
    config = dict(namespace="grid", assetRoots=["Art"], identityFiles=[HISTORY],
                  declarations=dict(version=1, path="types.json", sha256=sha256(types).hexdigest()),
                  groups=dict(startup=["grid:board"], onDemand=[]))
    children = [dict(localId=local, name=name, prefab=dict(key="marker"))
                for local, name in (("10", "棋子甲"), ("11", "棋子乙"))]
    children[-1]["overrides"] = [dict(placements=[], node="3", component="4", field="variant", value=2)]
    scene = dict(schemaVersion=1, guid=SCENE, type="Scene", key="board", children=children)
    component = dict(localId="4", type="Marker", fields=dict(size=24))
    piece = dict(schemaVersion=1, guid=PREFAB, type="Prefab", key="marker",
                 children=[dict(localId="3", name="棋子", components=[component])])
    events = [dict(allocate=SCENE, key="grid:board", locals=["10", "11"]),
              dict(allocate=PREFAB, key="grid:marker", locals=["3", "4"])]
    files = {"types.json": types, "nova.project.json": encode(config), HISTORY: encode(dict(events=events)),
             BOARD: encode(scene), PIECE: encode(piece)}
    for name, raw in files.items():
        path = root / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(raw)
    return files


class Commands(unittest.TestCase):
    def setUp(self):
        directory = TemporaryDirectory(prefix="Nova 命令 ")
        self.addCleanup(directory.cleanup)
        self.work = Path(directory.name).resolve()
        self.assertFalse(self.work.is_relative_to(ROOT))
        self.root = self.work / "独立工程"
        self.initial = project(self.root)

    def files(self):
        return {p.relative_to(self.root).as_posix(): p.read_bytes()
                for p in self.root.rglob("*") if p.is_file()}

    def invoke(self, command, data=None, *options, error=None, pipe=False, interrupt=False):
        before = self.files()
        old = {p.name for p in self.work.glob(".nova-edit-*")}
        args = [*PYTHON, str(self.cli), *self.launch]
        if interrupt:
            # Stop after the durable intent, using the same public launcher
            # (including its SDK pin check) and without loading a second CLI.
            setup = """
import runpy, sys
def stop(frame, event, arg):
    if (event == "call" and frame.f_code.co_name == "_checkpoint"
            and frame.f_globals.get("__name__") == "nova_baker.edit_transaction"
            and frame.f_locals.get("stage") == "intent"):
        raise OSError("stopped")
sys.argv.pop(0)
sys.settrace(stop)
runpy.run_path(sys.argv[0], run_name="__main__")
"""
            args = [*PYTHON, "-c", setup, str(self.cli), *self.launch]
        args += [command, "--project", str(self.root), *options]
        body = None
        if data is not None:
            body = data if type(data) is bytes else encode(data)
            path = self.work / "本次请求.json"
            if not pipe:
                path.write_bytes(body)
            args += ["--request", "-" if pipe else str(path)]
        output = subprocess.run(args, cwd=self.work, input=body if pipe else None,
                                capture_output=True, timeout=30)
        self.assertEqual(output.stderr, b"", output.stderr.decode(errors="replace"))
        result = json.loads(output.stdout)
        self.assertEqual(output.returncode, 2 if error else 0, result)
        self.assertIs(result["ok"], error is None, result)
        if error:
            self.assertEqual(result["error"]["code"], error, result)
        if command != "commit" or error:
            self.assertEqual(self.files(), before)
            if not interrupt:
                self.assertEqual({p.name for p in self.work.glob(".nova-edit-*")}, old)
        return result

    def apply(self, request, *options):
        before = self.files()
        review = self.invoke("plan", request, *options)
        self.assertFalse(review["committed"])
        plan = review["plan"]
        self.assertEqual(review["snapshot"], plan["revision"])
        self.assertEqual(set(plan["changes"]), set(plan["writeSet"]))
        for name, patch in plan["changes"].items():
            raw = before[name]
            updated = raw[:patch["start"]] + patch["replacement"].encode() + raw[patch["end"]:]
            self.assertEqual(sha256(updated).hexdigest(), plan["writeSet"][name])
            before[name] = updated
        done = self.invoke("commit", request, *options, "--approve", plan["digest"])
        self.assertTrue(done["committed"])
        self.assertEqual(done["plan"], plan)
        self.assertEqual(done["undo"], review["undo"])
        self.assertNotEqual(review["snapshot"], done["snapshot"])
        self.assertEqual(self.files(), before)
        return done

    def test_inventory_approval_and_replay(self):
        index = self.invoke("inspect")
        self.assertEqual(index["dynamicUsers"], "unknown")
        self.assertEqual(index["assets"][0]["entries"][1]["targetGuid"], PREFAB)
        self.assertEqual(index["assets"][1]["entries"][1]["parentId"], "3")
        self.assertEqual(index["types"][0]["guid"], TYPE)
        self.assertEqual(set(index["readSet"]), set(self.initial))
        key = self.invoke("dry-run", ADD, pipe=True)["plan"]["digest"]
        self.invoke("commit", ADD, error="approval_required")
        self.invoke("commit", ADD, "--approve", "a" * 64, error="approval_required")
        self.invoke("commit", dict(ADD, localId="12"), "--approve", key, error="approval_required")
        status = dict(op="status", operation=key)
        self.assertEqual(self.invoke("inspect", status)["receipt"]["state"], "missing")
        added = self.apply(ADD, "--if-snapshot", index["snapshot"])
        self.assertEqual(added["plan"]["digest"], key)
        self.assertEqual(added["plan"]["identity"], dict(addLocal=SCENE, localId="12"))
        self.invoke("commit", ADD, "--approve", key, error="approval_required")
        self.invoke("plan", ADD, "--if-snapshot", index["snapshot"], error="stale")
        receipt = self.invoke("inspect", status)["receipt"]
        self.assertEqual((receipt["state"], receipt["after"]), ("committed", added["snapshot"]))
        reverted = self.apply(added["undo"])
        self.assertEqual(reverted["plan"]["identity"], dict(retireLocal=SCENE, localId="12"))
        self.assertEqual(self.files()[BOARD], self.initial[BOARD])
        self.invoke("plan", dict(ADD, localId="12"), error="reused_local")

    def test_inventory_includes_texture_sidecar_and_slices(self):
        image = self.root / "Art/pixel.png"
        image.write_bytes(bytes.fromhex(
            "89504e470d0a1a0a0000000d49484452000000010000000108060000001f15c4890000000d49444154"
            "789c6360606060000000050001a5f645400000000049454e44ae426082"))
        row = dict(localId="7", name="透明", rect=[0, 0, 1, 1])
        texture = dict(type="Texture", key="pixel", guid="a701000000000003")
        (self.root / "Art/pixel.png.meta").write_bytes(encode(texture | {"import": dict(slices=[row])}))
        history = json.loads(self.initial[HISTORY])
        history["events"].append(dict(allocate=texture["guid"], key="grid:pixel", locals=["7"]))
        (self.root / HISTORY).write_bytes(encode(history))
        index = self.invoke("inspect")
        self.assertEqual(index["assets"][-1], dict(texture, path="Art/pixel.png.meta", image="Art/pixel.png",
                                                 entries=[dict(row, kind="slice")]))

    def test_edit_restore_reorder_and_lexical_undo(self):
        self.apply(ADD)
        source = self.invoke("inspect", dict(op="inspect", address=ADDRESS))["source"]
        self.assertEqual((source["runtime"], source["references"]["inRoot"]), (24, 3))
        precise = encode(SET).replace(b'"value": 48', b'"value": 48.000000000000000001')
        planned = self.apply(precise)["plan"]
        self.assertEqual(planned["before"]["runtime"], 24)
        self.assertEqual(planned["after"]["authoredText"], "48.000000000000000001")
        data = self.files()
        self.assertIn(b"48.000000000000000001", data[BOARD])
        new = dict(SET, expected=dict(effective=48, overrideExists=True), value=36)
        self.invoke("plan", new, error="value_mismatch")
        exact = encode(new).replace(b'"effective": 48', b'"effective": 48.000000000000000001')
        change = self.apply(exact)
        self.apply(change["undo"])
        self.assertEqual(self.files(), data)
        self.apply(exact)
        current = dict(effective=36, overrideExists=True)
        invalid = self.invoke("plan", dict(SET, value=-1, expected=current), error="field_out_of_range")
        self.assertIn("value", invalid["error"]["path"])
        self.apply(dict(op="reorder", scene=SCENE, order=["12", "10", "11"]))
        preview = self.apply(dict(op="restore", address=ADDRESS, expected=current))["plan"]
        self.assertEqual((preview["before"]["overrideExists"], preview["after"]["overrideExists"]),
                         (True, False))
        self.assertEqual(preview["after"]["runtime"], 24)
        restored = self.invoke("inspect", dict(op="inspect", address=ADDRESS))["source"]
        self.assertFalse(restored["override"]["supplied"])
        self.assertEqual(restored["runtime"], 24)
        self.assertEqual(self.files()[HISTORY], data[HISTORY])
        self.assertEqual(json.loads(self.files()[BOARD])["children"][0]["localId"], "12")

    def test_remove_preserves_overrides_with_new_identity(self):
        removed = self.apply(dict(op="remove", scene=SCENE, localId="11"))
        malformed = deepcopy(removed["undo"])
        malformed["changes"][BOARD]["replacement"] += " "
        self.invoke("plan", malformed, error="invalid_inverse")
        malformed["changes"]["../other"] = malformed["changes"].pop(BOARD)
        self.invoke("plan", malformed, error="invalid_inverse")
        recovered = self.apply(removed["undo"])
        self.assertEqual(recovered["plan"]["remap"], {"11": "12"})
        self.assertEqual(self.files()[BOARD], self.initial[BOARD].replace(b'"11"', b'"12"'))
        self.invoke("plan", removed["undo"], error="stale")

    def test_shared_state_requires_split(self):
        query = dict(op="inspect", binding=BINDING, state=1)
        change = dict(query, op="set", expected=BASE, value=48)
        self.assertTrue(self.invoke("inspect", query)["shared"])
        self.invoke("plan", change, error="shared_state")
        split = self.apply(dict(query, op="split", expected=BASE))
        self.assertEqual(split["plan"]["identity"]["localId"], "12")
        self.assertEqual(split["plan"]["before"]["address"]["placements"], ["10"])
        self.assertEqual(split["plan"]["after"]["address"], ADDRESS)
        digest = self.invoke("plan", change)["plan"]["digest"]
        self.invoke("commit", SET, "--approve", digest, error="approval_required")
        self.apply(change)
        for variant in (0, 1, 2):
            facts = self.invoke("inspect", dict(query, state=variant))
            self.assertEqual(facts["source"]["runtime"], 48 if variant == 1 else 24)
        self.apply(dict(query, op="restore", expected=dict(effective=48, overrideExists=True)))
        self.assertEqual(self.invoke("inspect", query)["source"]["runtime"], 24)

    def test_same_bytes_stale_and_malformed_requests(self):
        proposal = self.invoke("plan", ADD)
        (self.root / PIECE).write_bytes(self.initial[PIECE])
        self.invoke("commit", ADD, "--approve", proposal["plan"]["digest"], error="approval_required")
        added = self.apply(ADD)
        (self.root / PIECE).write_bytes(self.initial[PIECE])
        self.invoke("plan", added["undo"], error="stale")
        self.invoke("inspect", None, "--project", str(self.root), error="invalid_arguments")
        self.invoke("plan", None, error="invalid_arguments")
        self.invoke("plan", b'{"op":"add","op":"remove"}', error="duplicate_key")
        self.invoke("plan", dict(ADD, unexpected=True), error="unknown_key")
        self.invoke("inspect", ADD, error="invalid_operation")
        self.invoke("plan", dict(SET, binding=BINDING, state=1), error="unknown_key")
        self.invoke("plan", dict(SET, live={}), error="unknown_key")
        self.invoke("plan", dict(SET, expected=dict(BASE, effective=23)), error="value_mismatch")
        self.invoke("plan", dict(SET, expected=dict(BASE, overrideExists=True)), error="override_mismatch")

    def test_only_confirmed_rollback_can_be_retried(self):
        key = self.invoke("plan", ADD)["plan"]["digest"]
        retry = ("--retry-of", key)
        self.invoke("plan", ADD, *retry, error="retry_denied")
        self.invoke("commit", ADD, "--approve", key, interrupt=True, error="write_failed")
        receipt = self.invoke("inspect", dict(op="status", operation=key))["receipt"]
        self.assertEqual(receipt["state"], "not_committed")
        self.invoke("commit", ADD, "--approve", key, error="not_committed")
        self.invoke("plan", dict(ADD, localId="12"), *retry, error="retry_denied")
        self.invoke("commit", ADD, *retry, "--approve", key, error="approval_required")
        done = self.apply(ADD, *retry)
        self.assertEqual(done["plan"]["retryOf"], key)
        self.assertNotEqual(done["plan"]["digest"], key)
        self.apply(done["undo"])


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cli", type=Path, default=CLI)
    parser.add_argument("--install-pin")
    args, tests = parser.parse_known_args()
    Commands.cli = args.cli.resolve(strict=True)
    Commands.launch = ["--install-pin", args.install_pin] if args.install_pin else []
    unittest.main(argv=[sys.argv[0], *tests], verbosity=2)
