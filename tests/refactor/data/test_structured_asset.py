"""TEST-011-03 single-source checks. See README for the full declared catalog."""
from decimal import Decimal
from hashlib import sha256
import json
import os
from pathlib import Path
import sys
from tempfile import TemporaryDirectory
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[3]
sys.path[:0] = [str(ROOT / "tools/asset_baker"), str(ROOT / "tools/binding_generator")]
try:
    from nova_baker.structured_asset import read_asset, replace_value, save_value, SourceError
    from type_catalog import Catalog
finally:
    del sys.path[:2]


def encode(value):
    return json.dumps(value, indent=2, ensure_ascii=False).encode() + b"\n"


def from_snapshot(root):
    raw = encode(root)
    return Catalog.from_bytes(raw, digest=sha256(raw).hexdigest(), version=1)


def cards():
    def card(local, x, width, label):
        return dict(localId=local, name=label, type="Button", text=label, action="claim",
                    effect={"key": "fx/stars"}, prefab={"key": "ui/card"},
                    layout=dict(x=x, y=238, width=width, height=64))
    left = card("16", 180, 120, "左卡")
    right = card("17", 660, 80, "右卡")
    right["overrides"] = [dict(placements=["4"], node="9", component="11",
                               field="opacity", value=0.5)]
    return dict(schemaVersion=1, type="UI", guid="c300000000000021", key="shop/main",
                children=[left, right])


def stars():
    return dict(schemaVersion=1, type="VFX", guid="c300000000000025", key="fx/stars",
                emitters=[dict(localId="9007199254740992", count=12, lifetimeMs=500, capacity=48,
                               seed=42, texture={"key": "gear/blade", "localId": "7"}),
                          dict(localId="9007199254740993", count=2, lifetimeMs=200, capacity=32,
                               seed=7, dependencies=["9007199254740992"])])


def prefab(components):
    return dict(schemaVersion=1, type="Prefab", guid="c300000000000023", key="ui/sword",
                children=[dict(localId="9", components=components)])


def halo():
    return dict(localId="12", type="Halo", fields={"texture": {"key": "gear/blade", "localId": "7"}})


class SourceTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        public = os.environ.get("NOVA_REF_TYPES")
        if public:
            raw = Path(public).read_bytes()
            digest = "78940a00adbb5d51a612ef85c7b8e723a7eb34e3a7e66eb3cdc6e0f830c77ab8"
            cls.catalog = Catalog.from_bytes(raw, digest=digest, version=1)
            cls.declarations = json.loads(raw)
        else:
            sys.path.insert(0, str(ROOT / "tools/binding_generator"))
            try:
                from declared_types import build_catalog
                cls.declarations = build_catalog(native=[ROOT / "tests/library/metadata/halo.json"])
            finally:
                sys.path.pop(0)
            cls.catalog = from_snapshot(cls.declarations)

    def rejected(self, value, code, *, path=None):
        with self.assertRaises(SourceError) as raised:
            read_asset(value if isinstance(value, bytes) else encode(value), self.catalog)
        self.assertEqual(raised.exception.code, code)
        if path is not None:
            self.assertEqual(raised.exception.path, path)
        return raised.exception

    def test_order_spans_and_layout(self):
        data = cards()
        raw = encode(data).replace(b"\n", b"\r\n").replace(b"0.5", b"5.00E-1")
        doc = read_asset(raw, self.catalog)
        self.assertEqual(list(doc.entries), ["16", "17"])
        path = doc.entries["17"].path + ("layout", "width")
        start, end = doc.document.spans[path]
        changed = replace_value(doc, self.catalog, "17", ("layout", "width"), b"120")
        self.assertEqual(changed.document.raw, raw[:start] + b"120" + raw[end:])
        self.assertEqual(changed.at(path), 120)
        self.assertEqual(doc.at(path), 80)
        self.assertEqual([ref.kind for ref in doc.references], ["VFX", "Prefab"] * 2)
        data["children"].reverse()
        moved = read_asset(encode(data), self.catalog)
        self.assertEqual(moved.entries["17"].path, ("children", 0))
        renamed = replace_value(moved, self.catalog, "17", ("text",), b'"Claim"')
        self.assertEqual(renamed.at(("children", 1, "text")), "左卡")

    def test_nested_prefab_and_quoted_identities(self):
        data = cards()
        data["type"] = "Scene"
        data["children"] = [dict(localId="18446744073709551615", children=[
            dict(localId="1", components=[halo()]), dict(localId="2", prefab={"key": "ui/card"})])]
        asset = read_asset(encode(data), self.catalog)
        self.assertEqual(list(asset.entries), ["18446744073709551615", "1", "12", "2"])
        self.assertEqual(asset.entries["1"].parent, "18446744073709551615")
        self.assertEqual(asset.entries["12"].parent, "1")
        self.assertFalse(asset.fields["12"]["2"].supplied)
        self.assertEqual(asset.fields["12"]["2"].value, 1)
        self.assertEqual(asset.at(asset.references[0].path), {"key": "gear/blade", "localId": "7"})
        for ident in (0, 2, True, None, "", "0", "-1", "01", "18446744073709551616", "１２"):
            data["children"][0]["localId"] = ident
            with self.subTest(ident=ident):
                self.rejected(data, "invalid_local_id", path=("children", 0, "localId"))
        data["children"][0]["localId"] = "12"
        self.rejected(data, "duplicate_local_id")

    def test_vfx_source(self):
        data = stars()
        asset = read_asset(encode(data), self.catalog)
        ids = ["9007199254740992", "9007199254740993"]
        self.assertEqual(list(asset.entries), ids)
        self.assertEqual(asset.entries[ids[1]].kind, "emitter")
        changed = replace_value(asset, self.catalog, ids[0], ("count",), b"8")
        self.assertEqual(changed.at(("emitters", 0, "count")), 8)
        self.assertEqual(changed.at(("emitters", 1)), data["emitters"][1])
        for count in (False, 0.5, -1, 2**32):
            data["emitters"][0]["count"] = count
            self.rejected(data, "invalid_emitter_parameter")
        data = stars()
        data["emitters"][1]["dependencies"] = [1]
        self.rejected(data, "invalid_local_id")
        data["emitters"] = []
        self.rejected(data, "empty_emitters")

    def test_unknown_and_invalid_members(self):
        raw = encode(cards())
        unknown = raw.replace(b'"width"', b'"wid\\u0078h"')
        err = self.rejected(unknown, "unknown_field", path=("children", 0, "layout", "widxh"))
        self.assertEqual(err.offset, unknown.index(b'"wid'))
        self.rejected(raw.replace(b'"width": 80', b'"width": 80, "width": 81'), "duplicate_key")
        self.rejected(raw.replace(b'"width": 80', b'"width": -1'), "invalid_layout")
        self.rejected(raw.replace(b'"placements": [', b'"placements": [1,'), "invalid_local_id")
        self.rejected(raw.replace(b'"node": "9"', b'"node": 9'), "invalid_local_id")
        self.rejected(raw.replace(b'"key": "ui/card"', b'"key": "ui/card", "guid":"c300000000000022"'),
                      "invalid_reference")
        self.rejected(raw.replace(b'"c300000000000021"', b'"C300000000000021"'), "invalid_guid")
        self.rejected(raw.replace(b'"ui/card"', b'"../card"'), "invalid_key")
        self.rejected(raw.replace(b'"schemaVersion": 1', b'"schemaVersion": true'), "unsupported_schema")
        self.rejected(raw.replace(b'"schemaVersion": 1', b'"schemaVersion": 2'), "unsupported_schema")
        data = cards()
        del data["children"][1]["prefab"]
        self.rejected(data, "missing_placement")
        data = prefab([halo()])
        data["children"][0]["components"][0]["fields"]["texture"]["localId"] = 7
        self.rejected(data, "invalid_reference")

    def test_declared_field_locations_and_alias(self):
        item = halo()
        raw = encode(prefab([item]))
        self.rejected(raw.replace(b'"Halo"', b'"Unknown"'), "unknown_type",
                      path=("children", 0, "components", 0, "type"))
        item["fields"]["unused"] = 1
        err = self.rejected(prefab([item]), "unknown_field")
        self.assertEqual(err.offset, encode(prefab([item])).index(b'"unused"'))
        self.rejected(prefab([dict(localId="12", type="Halo")]), "missing_field")
        schema = json.loads(encode(self.declarations))
        decl = next(t for t in schema["types"] if t["name"] == "Halo")
        opacity = next(f for f in decl["fields"] if f["name"] == "opacity")
        opacity.update(aliases=["alpha"], maximumText="0.1", defaultText="0.1")
        catalog = from_snapshot(schema)
        item = halo()
        item["fields"]["alpha"] = 0.1
        doc = read_asset(encode(prefab([item])), catalog)
        field = doc.fields["12"]["2"]
        self.assertEqual((field.name, field.source_name, field.value), ("opacity", "alpha", Decimal("0.1")))
        self.assertGreater(field.runtime, 0.1)
        with self.assertRaisesRegex(SourceError, "field_out_of_range"):
            replace_value(doc, catalog, "12", ("fields", "alpha"), str(field.runtime).encode())
        item["fields"]["opacity"] = 0.1
        with self.assertRaisesRegex(SourceError, "duplicate_field"):
            read_asset(encode(prefab([item])), catalog)
        with self.assertRaisesRegex(SourceError, "catalog_digest_mismatch"):
            replace_value(doc, self.catalog, "12", ("fields", "alpha"), b"0")
        opacity["permissions"].remove("prefab")
        with self.assertRaisesRegex(SourceError, "permission_denied"):
            read_asset(doc.document.raw, from_snapshot(schema))

    @unittest.skipUnless(os.environ.get("NOVA_REF_TYPES"), "requires RFTYPE-03 full/types.json")
    def test_selected_managed_and_native_records(self):
        doc = read_asset(encode(prefab([dict(localId="11", type="Sprite", fields={"opacity": 1}), halo()])),
                         self.catalog)
        self.assertEqual(doc.fields["11"]["2"].value, 1)
        self.assertTrue(doc.fields["11"]["2"].supplied)
        self.assertFalse(doc.fields["12"]["2"].supplied)
        changed = replace_value(doc, self.catalog, "11", ("fields", "opacity"), b"0.5")
        self.assertEqual(changed.fields["11"]["2"].runtime, 0.5)
        self.assertEqual(changed.fields["12"]["2"].runtime, 1)
        data = dict(schemaVersion=1, type="Data", dataType="Health", guid="c300000000000029",
                    fields={"maxHp": 150})
        asset = read_asset(encode(data), self.catalog)
        self.assertEqual(asset.fields[None]["2"].value, 5)
        self.assertFalse(asset.fields[None]["2"].supplied)
        revised = replace_value(asset, self.catalog, None, ("fields", "maxHp"), b"175")
        self.assertEqual(revised.fields[None]["1"].value, 175)
        data["fields"]["maxHp"] = False
        self.rejected(data, "invalid_field_value")

    def test_local_edit_fails_closed_and_recovers(self):
        data = encode(cards())
        with TemporaryDirectory() as work:
            path = Path(work) / "商城.json"
            path.write_bytes(data)
            edit = ("layout", "width")
            for local, member, raw, reason in (
                ("17", ("localId",), b'"18"', "invalid_path"),
                ("18", edit, b"120", "unknown_local_id"),
                ("17", edit, b"false", "invalid_layout"),
                ("17", edit, b'90, "height": 7', "invalid_replacement"),
            ):
                with self.subTest(reason=reason):
                    with self.assertRaisesRegex(SourceError, reason):
                        save_value(path, data, self.catalog, local, member, raw)
                    self.assertEqual(path.read_bytes(), data)
            with patch("os.replace", side_effect=OSError("disk")):
                with self.assertRaises(OSError):
                    save_value(path, data, self.catalog, "17", edit, b"120")
            self.assertEqual(list(Path(work).iterdir()), [path])
            self.assertEqual(path.read_bytes(), data)
            timestamp = path.stat()
            newer = data.replace(b'"width": 80', b'"width": 85')
            path.write_bytes(newer)
            os.utime(path, ns=(timestamp.st_atime_ns, timestamp.st_mtime_ns))
            with self.assertRaisesRegex(SourceError, "stale_source"):
                save_value(path, data, self.catalog, "17", edit, b"120")
            self.assertEqual(path.read_bytes(), newer)
            saved = save_value(path, newer, self.catalog, "17", edit, b"120")
            self.assertEqual(path.read_bytes(), newer.replace(b'"width": 85', b'"width": 120'))
            self.assertEqual(read_asset(path.read_bytes(), self.catalog), saved)


if __name__ == "__main__":
    unittest.main()
