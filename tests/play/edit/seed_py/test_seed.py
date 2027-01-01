"""PLEDIT-04. Preserve E5 token spelling through source edits and shipping builds."""
from hashlib import sha256
import json
import os
from pathlib import Path
import sys
from tempfile import TemporaryDirectory
import unittest


ROOT = Path(__file__).resolve().parents[4]
sys.path[:0] = [str(ROOT / item) for item in ("tools/asset_baker", "tools/binding_generator", "tests/refactor/data")]
try:
    import card_fixture as cards
    from declared_types import build_catalog
    from nova_baker.ref_delivery import build_delivery
    from nova_baker.structured_asset import SourceError, read_asset, save_value
    from nova_baker.structured_graph import GraphError
    from type_catalog import Catalog
finally:
    del sys.path[:3]


EMITTER = "9007199254740992"
SEED = ("emitters", 0, "seed")


def make_project(root):
    """Use the full card project when supplied, otherwise build a minimal VFX project."""
    if types := os.environ.get("NOVA_REF_TYPES"):
        cards.make_project(root, Path(types))
        return
    types = json.dumps(build_catalog(native=[ROOT / "tests/library/metadata/halo.json"])).encode()
    key = "game:fx/stars"
    project = dict(namespace="game", assetRoots=["assets"], identityFiles=[cards.HISTORY_PATH],
                   declarations=dict(path=cards.TYPES_PATH, version=1, sha256=sha256(types).hexdigest()),
                   groups=dict(startup=[key]))
    events = [dict(allocate=cards.FX_GUID, key=key, locals=[EMITTER])]
    stars = dict(schemaVersion=1, guid=cards.FX_GUID, key="fx/stars", type="VFX", emitters=[
        dict(localId=EMITTER, name="星光", count=12, lifetimeMs=500, capacity=48, seed=42)])
    (root / cards.FX_PATH).parent.mkdir(parents=True)
    (root / cards.TYPES_PATH).write_bytes(types)
    for name, data in ((cards.PROJECT_PATH, project), (cards.HISTORY_PATH, dict(events=events)),
                       (cards.FX_PATH, stars)):
        (root / name).write_bytes(json.dumps(data, indent=2, ensure_ascii=False).encode())


class SeedTests(unittest.TestCase):
    def setUp(self):
        temp = TemporaryDirectory(prefix="VFX E5 ")
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.project = self.root / "project"
        make_project(self.project)
        types = (self.project / cards.TYPES_PATH).read_bytes()
        self.catalog = Catalog.from_bytes(types, digest=sha256(types).hexdigest(), version=1)
        self.stars = self.project / cards.FX_PATH
        self.source = self.stars.read_bytes()
        self.offset = self.source.index(b'"seed": 42') + len(b'"seed": ')

    def build(self, destination):
        build_delivery(self.project, destination, target="windows", abi=1,
                       build_id=sha256(b"review").hexdigest(), types_sha256=self.catalog.digest)

    def check_fault(self, fault):
        self.assertEqual((fault.code, fault.path, fault.offset), ("invalid_emitter_parameter", SEED, self.offset))

    def test_reject_then_publish_without_losing_the_seed_token(self):
        for token in (b"-0", b"-1", b"0.0", b"0e0", b"4294967296", b"true", b'"0"', b"null"):
            with self.subTest(token=token):
                destination = self.root / "bundle"
                with self.assertRaises(SourceError) as failed_edit:
                    save_value(self.stars, self.source, self.catalog, EMITTER, ("seed",), token)
                self.check_fault(failed_edit.exception)
                self.assertEqual(self.stars.read_bytes(), self.source)

                invalid = self.source[:self.offset] + token + self.source[self.offset + 2:]
                self.stars.write_bytes(invalid)
                with self.assertRaises(SourceError) as direct:
                    read_asset(invalid, self.catalog)
                self.check_fault(direct.exception)
                with self.assertRaises(GraphError) as packed:
                    self.build(destination)
                self.check_fault(packed.exception)
                self.assertEqual(packed.exception.file, cards.FX_PATH)
                self.assertIn("/emitters/0/seed", str(packed.exception))
                self.assertFalse(destination.exists())
                self.assertEqual(self.stars.read_bytes(), invalid)
                self.stars.write_bytes(self.source)

        for token, name in ((b"0", "bundle"), (b"4294967295", "maximum")):
            with self.subTest(token=token):
                saved = save_value(self.stars, self.stars.read_bytes(), self.catalog, EMITTER, ("seed",), token)
                expected = self.source[:self.offset] + token + self.source[self.offset + 2:]
                self.assertEqual(self.stars.read_bytes(), expected)
                self.assertEqual(saved.at(SEED), int(token))
                destination = self.root / name
                self.build(destination)
                delivery = destination / "delivery"
                row = json.loads((delivery / "catalog.json").read_bytes())["assets"][cards.FX_GUID]
                data = (delivery / (row["pack"] + ".pack")).read_bytes()
                block = row["document"]
                raw = data[block["offset"]:block["offset"] + block["size"]]
                self.assertEqual(sha256(raw).hexdigest(), block["sha256"])
                asset = read_asset(raw, self.catalog)
                self.assertEqual(raw[slice(*asset.document.spans[SEED])], token)

    def test_negative_zero_is_checked_at_the_decoded_key_in_the_second_emitter(self):
        document = json.loads(self.source)
        document["emitters"].append(dict(document["emitters"][0], localId="2", seed=33, count=77))
        raw = json.dumps(document, ensure_ascii=False).encode()
        for key, literal, replacement in (("seed", b'"seed": 33', br'"se\u0065d":  -0'),
                                          ("count", b'"count": 77', b'"count": -0')):
            with self.subTest(key=key):
                edited = raw.replace(literal, replacement)
                with self.assertRaises(SourceError) as raised:
                    read_asset(edited, self.catalog)
                self.assertEqual(raised.exception.code, "invalid_emitter_parameter")
                self.assertEqual(raised.exception.path, ("emitters", 1, key))
                self.assertEqual(raised.exception.offset, edited.index(b"-0"))


if __name__ == "__main__":
    unittest.main()
