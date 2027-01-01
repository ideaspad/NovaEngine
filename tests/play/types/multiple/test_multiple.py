"""Component cardinality uses the parent node and exact bound type within one asset."""
import json
from pathlib import Path
import sys
from types import SimpleNamespace
import unittest


ROOT = Path(__file__).resolve().parents[4]
sys.path[:0] = [str(ROOT / "tools/binding_generator"), str(ROOT / "tools/asset_baker")]
from nova_baker.structured_graph import build_graph
from project_build import Failure
from project_types import _check_components, _single_components


def raw(value):
    return json.dumps(value, ensure_ascii=False).encode()


def graph(*nodes):
    # Use the real REF graph index and byte ranges. No field values are supplied.
    sources, events = {}, []
    for n, tree in enumerate(nodes, start=1):
        guid, key = f"{n:016x}", f"item{n}"
        body = dict(schemaVersion=1, type="Prefab", guid=guid, key=key, children=tree)
        sources[f"Assets/{key}.json"] = raw(body)
        ids = []
        pending = list(tree)
        while pending:
            item = pending.pop()
            ids.append(item["localId"])
            pending.extend(item.get("children", []))
            pending.extend(item.get("components", []))
        events.append(dict(allocate=guid, key="game:" + key, locals=ids))
    catalog = SimpleNamespace(digest="a" * 64, validate_fields=lambda kind, fields: {})
    return build_graph(sources, {}, raw(dict(events=events)), catalog)


def node(local, *types):
    return dict(localId=str(local), name="节点", components=[
        dict(localId=str(local * 100 + index), type=value) for index, value in enumerate(types, start=1)])


class MultiplicityTests(unittest.TestCase):
    catalog = dict(types=[dict(name="One", managedType="Left.Behaviour"),
                          dict(name="Two", managedType="Right.Behaviour")])
    rules = {"Left.Behaviour": False, "Right.Behaviour": True}

    def test_reject_missing_extra_or_non_boolean_rules(self):
        for rules in (None, [], {}, {"Left.Behaviour": False},
                      {**self.rules, "Other.Type": True}, {**self.rules, "Left.Behaviour": 1}):
            with self.subTest(rules=rules), self.assertRaises(Failure) as exc:
                _single_components(self.catalog, rules)
            self.assertEqual("invalid_component_rules", exc.exception.code)

    def test_direct_opt_in_applies_only_to_the_exact_type(self):
        singles = _single_components(self.catalog, self.rules)
        self.assertEqual({"One": "Left.Behaviour"}, singles)
        _check_components(graph([node(1, "Two", "One", "Two")]), singles)
        _check_components(graph([node(1, "Two", "One")]), {**singles, "Two": "Right.Behaviour"})

    def test_do_not_merge_parent_child_sibling_or_local_ids_across_assets(self):
        tree = [node(1, "One"), node(2, "One")]
        tree[0]["children"] = [node(3, "One")]
        _check_components(graph(tree, tree), _single_components(self.catalog, self.rules))

    def test_late_duplicate_locates_utf8_type_token_in_nested_node(self):
        parent = node(1, "One")
        parent["children"] = [node(2, "One", "Two", "One")]
        candidate = graph([node(1, "One")], [parent])
        with self.assertRaises(Failure) as exc:
            _check_components(candidate, _single_components(self.catalog, self.rules))
        self.assertEqual("duplicate_component_type", exc.exception.code)
        details = exc.exception.diagnostic
        self.assertEqual("Assets/item2.json", details["file"])
        self.assertEqual("/children/0/children/0/components/2/type", details["path"])
        doc = candidate.assets["0000000000000002"].document
        self.assertEqual(doc.raw.rindex(b'"One"'), details["offset"])
        self.assertIn("Left.Behaviour", str(exc.exception))


if __name__ == "__main__":
    unittest.main()
