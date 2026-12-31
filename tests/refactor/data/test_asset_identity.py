"""TEST-011-03. Cold identity validation against the ordered V05 ledger."""
from copy import deepcopy
from hashlib import sha256
import json
from pathlib import Path
import sys
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[3]
sys.path[:0] = [str(ROOT / "tools/asset_baker"), str(ROOT / "tools/binding_generator")]
try:
    from declared_types import build_catalog
    from type_catalog import Catalog
    from nova_baker import asset_identity
    from nova_baker.asset_identity import IdentityError, check_identities
    from nova_baker.structured_asset import read_asset
finally:
    del sys.path[:2]


BLADE, UNIT, SECOND = "c300000000000012", "c300000000000021", "c300000000000022"
META, MAIN = "art/blade.png.meta", "prefabs/main.json"
KEY = "game:gear/blade"


def encode(value):
    return json.dumps(value, ensure_ascii=False, indent=2).encode()


class IdentityTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        data = encode(build_catalog(native=[ROOT / "tests/library/metadata/halo.json"]))
        cls.catalog = Catalog.from_bytes(data, digest=sha256(data).hexdigest(), version=1)

    def setUp(self):
        self.texture = {"guid": BLADE, "key": "gear/blade", "type": "Texture",
                        "import": {"slices": [dict(localId="7", name="tip", rect=[0, 0, 1, 1])]}}
        self.component = dict(localId="11", type="Halo",
                              fields={"texture": dict(key="gear/blade", localId="7")})
        self.prefab = dict(schemaVersion=1, type="Prefab", guid=UNIT, key="unit/main",
                           children=[dict(localId="9", components=[self.component])])
        self.assets = {MAIN: self.prefab}
        self.metadata = {META: self.texture}
        self.events = [dict(allocate=BLADE, key=KEY, locals=["7"]),
                       dict(allocate=UNIT, key="game:unit/main", locals=["9", "11"])]

    def scan(self):
        assets = {name: read_asset(encode(obj), self.catalog) for name, obj in self.assets.items()}
        return check_identities(assets, {name: encode(obj) for name, obj in self.metadata.items()},
                                encode({"events": self.events}), "game")

    def reject(self, code, action=None):
        with self.assertRaises(IdentityError) as result:
            (action or self.scan)()
        self.assertEqual(result.exception.code, code)
        return result.exception

    def test_move_to_new_path_and_reuse_old_path(self):
        original = self.scan()
        moved = "art/武器/sword.png.meta"
        self.metadata[moved] = self.metadata.pop(META)
        self.metadata[META] = dict(deepcopy(self.texture), guid=SECOND, key="new")
        self.events.append(dict(allocate=SECOND, key="game:new", locals=["7"]))
        revised = self.scan()
        self.assertEqual(original.paths[BLADE], META)
        self.assertEqual(revised.paths[BLADE], moved)
        self.assertEqual(revised.resolve(self.component["fields"]["texture"], "Texture", owner=UNIT), BLADE)
        self.assertEqual(revised.resolve({"key": "new", "localId": "7"}, "Texture"), SECOND)
        self.assertEqual(revised.resolve({"guid": UNIT}, "Prefab"), UNIT)
        with self.assertRaises(TypeError):
            revised.paths[BLADE] = META

    def test_qualified_cross_package_and_hex_shaped_keys(self):
        self.prefab["key"] = self.events[1]["key"] = "addon:unit/main"
        self.metadata["art/other.png.meta"] = dict(self.texture, guid=SECOND, key="addon:gear/blade")
        self.events.append(dict(allocate=SECOND, key="addon:gear/blade", locals=["7"]))
        ids = self.scan()
        self.assertEqual(ids.resolve({"key": "gear/blade"}, "Texture"), BLADE)
        self.assertEqual(ids.resolve({"key": "gear/blade"}, "Texture", owner=UNIT), SECOND)
        self.assertEqual(ids.resolve({"key": KEY}, "Texture", owner=UNIT), BLADE)
        self.reject("unknown_owner", lambda: ids.resolve({"key": KEY}, "Texture", owner="unknown"))
        self.texture["key"] = SECOND
        self.events[0]["key"] = "game:" + SECOND
        ids = self.scan()
        self.assertEqual(ids.resolve({"key": SECOND}, "Texture"), BLADE)
        self.assertEqual(ids.resolve({"guid": SECOND}, "Texture"), SECOND)

    def test_private_asset_has_no_implicit_key(self):
        del self.texture["key"], self.events[0]["key"]
        ids = self.scan()
        self.assertEqual(ids.resolve({"guid": BLADE}, "Texture"), BLADE)
        for key in ("gear/blade", BLADE, "art/blade"):
            self.reject("missing_target", lambda: ids.resolve({"key": key}, "Texture"))

    def test_rename_redirect_and_retire_seal_all_names(self):
        self.texture["key"] = "gear/sword"
        self.events.append(dict(rename=BLADE, old=KEY, new="game:gear/sword", redirect=False))
        self.reject("missing_target", lambda: self.scan().resolve({"key": KEY}, "Texture"))
        self.events[-1]["redirect"] = True
        self.assertEqual(self.scan().resolve({"key": KEY}, "Texture"), BLADE)
        self.events.append(dict(retire=BLADE))
        self.reject("retired_asset")
        self.metadata.clear()
        ids = self.scan()
        for ref in ({"guid": BLADE}, {"key": KEY}, {"key": "gear/sword"}):
            self.reject("retired_asset", lambda: ids.resolve(ref, "Texture"))
        self.events.append(dict(allocate=SECOND, key=KEY))
        self.reject("reused_key")
        self.events[-1] = dict(allocate=BLADE)
        self.reject("reused_guid")

    def test_slice_retirement_retry_and_precision(self):
        original = self.scan()
        slices = self.texture["import"]["slices"]
        row = slices.pop()
        self.reject("identity_mismatch")
        self.events.append(dict(retireLocal=BLADE, localId="7"))
        ids = self.scan()
        self.assertEqual(ids.resolve({"guid": BLADE}, "Texture"), BLADE)
        self.reject("retired_slice", lambda: ids.resolve(dict(key=KEY, localId="7"), "Texture"))
        self.reject("missing_slice", lambda: ids.resolve(dict(key=KEY, localId="8"), "Texture"))
        self.events.append(dict(addLocal=BLADE, localId="7"))
        self.reject("reused_local")
        self.events.pop()
        numbers = ("9007199254740992", "9007199254740993", "18446744073709551615")
        for number in numbers:
            self.events.append(dict(addLocal=BLADE, localId=number))
            slices.insert(0, dict(row, localId=number, name="renamed"))
        fixed = self.scan()
        for number in numbers:
            self.assertEqual(fixed.resolve(dict(guid=BLADE, localId=number), "Texture"), BLADE)
        self.assertEqual(original.resolve(dict(guid=BLADE, localId="7"), "Texture"), BLADE)
        self.reject("retired_slice", lambda: fixed.resolve(dict(guid=BLADE, localId="7"), "Texture"))

    def test_ledger_checks_nodes_components_and_missing_sources(self):
        self.events[1]["locals"] = ["9"]
        self.reject("identity_mismatch")
        self.events.append(dict(addLocal=UNIT, localId="11"))
        self.assertEqual(self.scan().paths[UNIT], MAIN)
        self.assets.clear()
        missing = self.reject("missing_asset")
        self.assertEqual((missing.path, missing.field), ("assets.ids.json", ("events", 1, "allocate")))
        self.events.append(dict(retire=UNIT))
        self.assertEqual(set(self.scan().paths), {BLADE})
        self.events.clear()
        self.reject("unregistered_asset")

    def test_collisions_identify_both_declarations(self):
        other = "art/copy.png.meta"
        self.metadata[other] = deepcopy(self.texture)
        self.assertEqual(set(self.reject("duplicate_guid").paths), {META, other})
        self.metadata[other].update(guid=SECOND, key="GAME:GEAR/BLADE")
        self.assertEqual(set(self.reject("duplicate_key").paths), {META, other})
        self.metadata["ART/blade.png.meta"] = self.metadata.pop(other)
        self.assertEqual(set(self.reject("duplicate_path").paths), {META, "ART/blade.png.meta"})

    def test_invalid_declaration_paths(self):
        for path in ("a/../blade.png.meta", "/absolute.meta", "C:/a.png.meta", "art//blade.png.meta",
                     "a\\b.meta", "art/CON.png.meta", "art/bad?.meta", "a.meta.meta", "art/loose.png"):
            with self.subTest(path=path):
                self.metadata = {path: self.texture}
                self.reject("invalid_path")
        self.metadata = {MAIN + ".meta": self.texture}
        self.reject("duplicate_declaration")

    def test_strict_slice_fields_and_error_location(self):
        rows = self.texture["import"]["slices"]
        rows.append(dict(rows[0], name="相同"))
        duplicate = self.reject("duplicate_local")
        self.assertEqual(duplicate.field, ("import", "slices", 1, "localId"))
        self.assertEqual(duplicate.offset, encode(self.texture).rindex(b'"7"'))
        rows.pop()
        for rect in (None, [], [True, 0, 1, 1], [0, 0, 0, 1], [0, -1, 1, 1], [0, 0, 1.5, 1]):
            with self.subTest(rect=rect):
                rows[0]["rect"] = rect
                self.reject("invalid_import")
        rows[0]["rect"] = [0, 0, 1, 1]
        self.texture["slices"] = self.texture.pop("import")["slices"]
        self.reject("unsupported_import")

    def test_bad_local_ids_in_metadata_history_and_reference(self):
        ids = self.scan()
        row = self.texture["import"]["slices"][0]
        for invalid in ("0", 7, False, "01", "18446744073709551616", "７", "-1", 0.5, None):
            with self.subTest(invalid=invalid):
                row["localId"] = invalid
                self.reject("invalid_local_id")
                row["localId"] = "7"
                self.events[0]["locals"] = [invalid]
                self.reject("invalid_local_id")
                self.events[0]["locals"] = ["7"]
                self.reject("invalid_local_id", lambda: ids.resolve(dict(key=KEY, localId=invalid), "Texture"))

    def test_references_must_match_declared_kind_and_spelling(self):
        ids = self.scan()
        for value, code in (({}, "invalid_reference"), (dict(key=KEY, guid=BLADE), "invalid_reference"),
                            (dict(key=KEY, other=1), "invalid_reference"), (None, "invalid_reference"),
                            (dict(key="GEAR/blade"), "invalid_key"), (dict(key="../gear"), "invalid_key"),
                            (dict(guid="0"*16), "invalid_guid"), (dict(guid=SECOND), "missing_target"),
                            (dict(guid=UNIT), "wrong_type")):
            with self.subTest(value=value):
                self.reject(code, lambda: ids.resolve(value, "Texture"))
        self.reject("invalid_reference", lambda: ids.resolve(dict(guid=UNIT, localId="9"), "Prefab"))

    def test_history_is_strict_json_and_ordered(self):
        for raw, code in ((b'{"events":[],"\\u0065vents":[]}', "duplicate_key"),
                          (b'{"events":[{"allocate":0.1}]}', "invalid_guid"),
                          (b'{"events":[{"retire":"c300000000000012"}]}', "inactive_guid"),
                          (b'{"events":[{}]}', "invalid_event"), (b'{}', "invalid_history")):
            with self.subTest(raw=raw):
                error = self.reject(code, lambda: check_identities({}, {}, raw, "game"))
                self.assertEqual(error.path, "assets.ids.json")
        self.reject("invalid_namespace", lambda: check_identities({}, {}, b'{"events":[]}', "bad:ns"))
        self.assertFalse(check_identities({}, {}, b'{"events":[]}', "game").paths)

    def test_budget_includes_history_and_sidecars(self):
        limit = len(encode(self.texture)) + len(encode({"events": self.events}))
        with patch.object(asset_identity, "MAX_METADATA_BYTES", limit):
            self.assertEqual(len(self.scan().paths), 2)
            self.texture["import"]["slices"][0]["name"] += "x"
            self.reject("metadata_budget")
        with patch.object(asset_identity, "MAX_ASSETS", 1):
            self.reject("asset_limit")
        with patch.object(asset_identity, "MAX_SOURCE_BYTES", 0):
            self.reject("source_budget")


if __name__ == "__main__":
    unittest.main()
