"""TEST-010-08. Read the actual V05 sample as an external file-based project."""
import hashlib
import json
from pathlib import Path
import re
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "tools/asset_baker"))
from nova_baker.registry import CookError
from nova_baker.source_index import scan_project

PROJECT = "nova.project.json"
HISTORY = "assets.ids.json"
PNG = "art/blade.png"
META = PNG + ".meta"
MAIN = "prefabs/main.json"
PREVIEW = "prefabs/preview.json"
BLADE = "c300000000000012"
OTHER = "c300000000000033"
KEY = "game:gear/blade"


def write(root, path, obj):
    dst = root / path
    dst.parent.mkdir(parents=True, exist_ok=True)
    dst.write_text(json.dumps(obj, ensure_ascii=False), encoding="utf-8")


def create_sample(root):
    text = (ROOT / "specs/010-library/contracts/project-sample.md").read_text(encoding="utf-8")
    sources = json.loads(re.search(r"\x60{3}json\s*(.*?)\s*\x60{3}", text, re.S)[1])
    for name, obj in sources.items():
        write(root, name, obj)
    data = (ROOT / "tests/authoring/fixture_project/assets_src/hero.png").read_bytes()
    if hashlib.sha256(data).hexdigest() != "de11064a1fe6798bb786999d9c0ed73dc92aa15971772899eaebf7df62bb1fe0":
        raise ValueError("V05 input changed")
    (root / PNG).write_bytes(data)
    return sources


def snapshot(root):
    return {p.relative_to(root).as_posix(): hashlib.sha256(p.read_bytes()).hexdigest()
            for p in root.rglob("*") if p.is_file()}


class ColdProject(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.root = Path(folder.name)
        self.files = create_sample(self.root)

    def scan(self):
        before = snapshot(self.root)
        try:
            return scan_project(self.root)
        finally:
            self.assertEqual(before, snapshot(self.root))

    def reject(self, code):
        with self.assertRaises(CookError) as ctx:
            self.scan()
        self.assertEqual(ctx.exception.diagnostic["code"], code)
        return ctx.exception.diagnostic

    def assert_edges(self, index):
        self.assertEqual(len(index.references), 2)
        self.assertEqual({(index.assets[r.source].path, r.field, r.target, r.local_id)
                          for r in index.references},
                         {(p, "nodes[0].image", BLADE, "7") for p in (MAIN, PREVIEW)})

    def test_cold_move_reuse_and_same_content(self):
        ignored = self.root / "unused.png"
        ignored.write_bytes(b"unregistered")
        old = self.scan()
        self.assertEqual(len(old.assets), 3)
        self.assertEqual(len(old.keys), 3)
        self.assert_edges(old)
        self.assertNotIn("unused.png", old.inputs)
        self.assertEqual(old.inputs[PNG], hashlib.sha256(old.assets[BLADE].data).hexdigest())
        new = self.root / "art/weapons/b.png"
        new.parent.mkdir()
        (self.root / PNG).rename(new)
        self.reject("unpaired_source")
        (self.root / META).rename(str(new) + ".meta")
        moved = self.scan()
        self.assert_edges(moved)
        self.assertEqual(moved.keys[KEY], BLADE)
        self.assertEqual(moved.assets[BLADE].path, "art/weapons/b.png")
        self.assertEqual(old.assets[BLADE].path, PNG)
        (self.root / PNG).write_bytes(new.read_bytes())
        self.reject("unpaired_source")
        write(self.root, META, dict(self.files[META], guid=OTHER, key="gear/second"))
        self.reject("unregistered_asset")
        write(self.root, "gear.ids.json",
              {"events": [{"allocate": OTHER, "key": "game:gear/second", "locals": ["7"]}]})
        write(self.root, PROJECT, dict(self.files[PROJECT], identityFiles=[HISTORY, "gear.ids.json"]))
        reused = self.scan()
        self.assertEqual(reused.assets[OTHER].data, reused.assets[BLADE].data)
        self.assert_edges(reused)

    def test_unpaired_move_lists_unresolved_fields(self):
        dst = self.root / "art/b.png"
        (self.root / PNG).rename(dst)
        result = self.reject("unpaired_source")
        self.assertEqual(result["orphan"], [META])
        self.assertEqual(result["missing"], ["art/b.png"])
        self.assertEqual({(e["path"], e["field"]) for e in result["errors"]},
                         {(MAIN, "nodes[0].image"), (PREVIEW, "nodes[0].image")})
        (self.root / META).rename(str(dst) + ".meta")
        self.assert_edges(self.scan())

    def test_case_conflict_lists_both_declarations_in_either_order(self):
        for copy in ("prefabs/copy.json", "prefabs/z.json"):
            write(self.root, copy, dict(self.files[MAIN], guid=OTHER, key="Unit/Main"))
            error = self.reject("duplicate_key")
            self.assertEqual(set(error["paths"]), {MAIN, copy})
            (self.root / copy).unlink()
            self.assert_edges(self.scan())

    def test_declared_path_conflicts_precede_host_lookup(self):
        for field, path in (("assetRoots", "art"), ("identityFiles", HISTORY)):
            for pair in ([path, path.upper()], [path.upper(), path]):
                with self.subTest(field=field, pair=pair):
                    write(self.root, PROJECT, {**self.files[PROJECT], field: pair})
                    self.assertEqual(self.reject("duplicate_path")["paths"], pair)
            for bad in (None, {}, 1):
                with self.subTest(field=field, bad=bad):
                    write(self.root, PROJECT, {**self.files[PROJECT], field: [bad]})
                    self.reject("invalid_path")
        write(self.root, PROJECT, self.files[PROJECT])
        self.assert_edges(self.scan())

    def test_copy_preview_rejects_nonportable_paths_without_reserving_keys(self):
        from nova_baker.source_edits import commit_copy, plan_copy

        before = snapshot(self.root)
        request = {"guid": OTHER, "key": "gear/con"}
        paths = ["art/dir./copy.png", "art/dir /copy.png"]
        for component in ("NUL", "cOn", "Aux", "prn", "Lpt1", "COM9", "com²", "lPt¹",
                          "LPT³", "CONIN$", "conout$", "nul .bak", "aux.tar.gz",
                          "a?b", "a*b", "a|b", "a<b", "a>b", 'a"b'):
            paths.extend([f"art/{component}.png", f"art/{component}/copy.png"])
        for path in paths:
            with self.subTest(path=path):
                with self.assertRaises(CookError) as raised:
                    plan_copy(self.root, {BLADE: dict(request, path=path)})
                self.assertEqual(raised.exception.diagnostic, {"code": "invalid_path", "path": path})
        self.assertEqual(snapshot(self.root), before)
        path = "art/刀/COM10/.aux/console.png"
        plan = plan_copy(self.root, {BLADE: dict(request, path=path)})
        self.assertEqual(snapshot(self.root), before)
        committed = commit_copy(self.root, plan)
        self.assertEqual(committed.keys["game:gear/con"], OTHER)
        self.assertEqual(committed.assets[OTHER].path, path)
        self.assert_edges(self.scan())

    def test_missing_or_duplicate_identity(self):
        (self.root / META).unlink()
        self.reject("unpaired_source")
        write(self.root, META, {"type": "Texture"})
        self.reject("invalid_guid")
        write(self.root, META, self.files[META])
        copy = "prefabs/copy.json"
        write(self.root, copy, self.files[MAIN])
        error = self.reject("duplicate_guid")
        self.assertEqual(set(error["paths"]), {MAIN, copy})
        write(self.root, copy, dict(self.files[MAIN], guid=OTHER))
        self.reject("duplicate_key")
        (self.root / copy).unlink()
        self.assert_edges(self.scan())

    def test_only_one_identity_source(self):
        for name, error in ((META + ".meta", "unpaired_source"),
                            (MAIN + ".meta", "duplicate_declaration")):
            write(self.root, name, self.files[META])
            self.reject(error)
            (self.root / name).unlink()
        (self.root / META).write_bytes(b'{"guid":"1","guid":"2"}')
        self.reject("duplicate_key")
        write(self.root, META, self.files[META])
        self.assert_edges(self.scan())

    def test_frozen_inputs_and_direct_content_edit(self):
        old = self.scan()
        self.assertEqual(old.inputs, snapshot(self.root))
        with self.assertRaises(TypeError):
            old.assets[BLADE] = None
        old.assets[BLADE].metadata["import"].clear()
        old.project["assetRoots"].clear()
        self.assertEqual(old.project, self.files[PROJECT])
        self.assertEqual(old.assets[BLADE].metadata, self.files[META])
        self.files[META]["import"]["slices"][0]["name"] = "tip2"
        write(self.root, META, self.files[META])
        new = self.scan()
        self.assertEqual(old.keys, new.keys)
        self.assertEqual([n for n in old.inputs if old.inputs[n] != new.inputs[n]], [META])
        self.assert_edges(new)

    def test_old_name_redirect_and_rebinding(self):
        history = self.files[HISTORY]
        history["events"].append({"rename": BLADE, "old": KEY, "new": "game:gear/sword",
                                  "redirect": False})
        write(self.root, META, dict(self.files[META], key="gear/sword"))
        write(self.root, HISTORY, history)
        self.reject("invalid_references")
        history["events"][-1]["redirect"] = True
        write(self.root, HISTORY, history)
        index = self.scan()
        self.assert_edges(index)
        self.assertEqual(index.keys[KEY], index.keys["game:gear/sword"])
        write(self.root, HISTORY, {"events": history["events"] + [{"allocate": OTHER, "key": KEY}]})
        self.reject("reused_key")
        write(self.root, HISTORY, history)
        self.assert_edges(self.scan())

    def test_private_qualified_and_hex_key(self):
        history = self.files[HISTORY]
        del history["events"][0]["key"]
        del self.files[META]["key"]
        image = self.files[MAIN]["nodes"][0]["image"]
        del image["key"]
        image["guid"] = BLADE
        for path in (HISTORY, META, MAIN):
            write(self.root, path, self.files[path])
        self.assertNotIn(KEY, self.scan().keys)
        self.assert_edges(self.scan())
        del image["guid"]
        image["key"] = BLADE
        write(self.root, MAIN, self.files[MAIN])
        self.reject("invalid_references")
        for key in ("game:" + BLADE, "other:weapon"):
            history["events"][0]["key"] = self.files[META]["key"] = key
            image["key"] = key.removeprefix("game:")
            for path in (HISTORY, META, MAIN):
                write(self.root, path, self.files[path])
            self.assert_edges(self.scan())

    def test_strict_names_and_ids(self):
        for field, values, error in [
            ("guid", [None, 15, "0xf", "0"*16, "F"*16, "7", "8"*17], "invalid_guid"),
            ("key", [None, "Bad", "one//two", "..", "/", ":a", "a:b:c", "é"], "invalid_key"),
        ]:
            for bad in values:
                with self.subTest(field=field, bad=bad):
                    write(self.root, META, dict(self.files[META], **{field: bad}))
                    self.reject(error)
        write(self.root, META, self.files[META])
        self.assert_edges(self.scan())

    def test_bad_roots_and_empty_project(self):
        for roots in (["art", "ART"], ["art", "art/sub"], ["../art"], ["art/../art"], ["C:/temp"]):
            write(self.root, PROJECT, dict(self.files[PROJECT], assetRoots=roots))
            with self.assertRaises(CookError):
                self.scan()
        write(self.root, PROJECT, {"assetRoots": []})
        self.assertFalse(self.scan().assets)
        write(self.root, PROJECT, self.files[PROJECT])
        self.assert_edges(self.scan())

    def test_history_and_field_validation(self):
        events = self.files[HISTORY]["events"]
        write(self.root, HISTORY, {"events": events + [{"allocate": OTHER}]})
        self.reject("missing_asset")
        write(self.root, HISTORY, self.files[HISTORY])
        for bad in ({"key": KEY, "guid": BLADE, "localId": "7"}, {}, {"guid": BLADE, "localId": 7},
                    {"key": "unit/main", "localId": "1"}, {"key": KEY, "localId": "8"}):
            write(self.root, MAIN, dict(self.files[MAIN], nodes=[{"localId": "1", "image": bad}]))
            diagnostic = self.reject("invalid_references")
            self.assertIn(MAIN, str(diagnostic))
            self.assertIn("nodes[0].image", str(diagnostic))
        write(self.root, MAIN, self.files[MAIN])
        self.assert_edges(self.scan())

    def test_multipart_history_and_strict_local_numbers(self):
        # Local IDs must survive a JavaScript round trip without loss.
        big = "9007199254740993"
        write(self.root, PROJECT, dict(self.files[PROJECT], identityFiles=[HISTORY, "extra.ids.json"]))
        write(self.root, "extra.ids.json", {"events": [{"addLocal": BLADE, "localId": big}]})
        self.reject("identity_mismatch")
        slices = self.files[META]["import"]["slices"]
        slices.append(dict(slices[0], name="second", localId=big))
        for bad in (7, 7.0, True, "1e5", "-3", None):
            slices[-1]["localId"] = bad
            write(self.root, META, self.files[META])
            self.reject("invalid_local_id")
        slices[-1]["localId"] = big
        write(self.root, META, self.files[META])
        self.files[PREVIEW]["nodes"][0]["image"]["localId"] = big
        write(self.root, PREVIEW, self.files[PREVIEW])
        self.assertEqual({ref.local_id for ref in self.scan().references}, {"7", big})


if __name__ == "__main__":
    unittest.main()
