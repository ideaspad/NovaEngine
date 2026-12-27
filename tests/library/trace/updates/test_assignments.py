"""TEST-010-12 / E13 / V07. Offline checks of the source that won a submitted field.

NOVA_UPDATE_DATA selects the update fixture's real projects and deliveries. Only
the protocol inputs (frame, record and project proof) are constructed here.
"""
from copy import deepcopy
from hashlib import sha256
import json
import os
from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[4] / "tools/qa_cli"))
from trace_assignments import resolve, resolve_live
from trace_catalog import load

TARGETS = ("windows", "web")
BLADE = "c300000000000012"
GREEN = "c300000000000013"
MAIN = "c300000000000021"
PREVIEW = "c300000000000022"
LAYOUT = "c300000000000023"
PREFAB = "b500000000000002"
PREFABS = {MAIN: "main", PREVIEW: "preview", LAYOUT: "layout"}
TEXTURES = {BLADE: "blade", GREEN: "green"}


def digest(path):
    return sha256(path.read_bytes()).hexdigest()


class Publication:
    """Derive expected declaration edges from authoring files, separately from the resolver."""

    def __init__(self, data, target, version):
        self.version = version
        self.project = data / "projects" / version
        self.delivery = data / "out/d" / target / version
        raw = json.loads((self.delivery / "delivery.json").read_bytes())
        self.identity = {
            "platform": target, "buildId": raw["buildId"],
            "contentRevision": digest(self.delivery / "catalog.json"),
            "delivery": digest(self.delivery / "delivery.json"),
            "sourceMap": digest(self.delivery / "sources.json"),
        }
        self.catalog = load(self.delivery, target=target)

    def texture(self, guid):
        path = "art/" + TEXTURES[guid] + ".png"
        meta = self.project / (path + ".meta")
        row = json.loads(meta.read_bytes())
        part, = row["import"]["slices"]
        return {
            "guid": row["guid"], "localId": part["localId"], "key": "game:" + row["key"],
            "path": path, "declaredAt": path + ".meta",
            "sha256": digest(self.project / path), "declarationSha256": digest(meta),
            "slice": {"field": "import.slices[0]", "localId": part["localId"], "rect": part["rect"]},
        }

    def edge(self, guid, node, field="image"):
        path = "prefabs/" + PREFABS[guid] + ".json"
        asset = json.loads((self.project / path).read_bytes())
        (index, ref), = [(i, row[field]) for i, row in enumerate(asset["nodes"]) if row["localId"] == node]
        target = ref["guid"] if "guid" in ref else {"gear/blade": BLADE}[ref["key"]]
        return {
            "source": asset["guid"], "path": path, "key": "game:" + asset["key"],
            "sha256": digest(self.project / path),
            "field": f"nodes[{index}].{field}", "nodeLocalId": node, "typeGuid": PREFAB,
            "stableFieldId": "1" if field == "image" else "2",
            "expectedType": "Texture" if field == "image" else "Prefab", "target": target,
            "localId": ref.get("localId"), "original": ref,
        }

    def frame(self, *, sequence=45, mount=None):
        return {
            **self.identity, "mount": str(mount or (1 if self.version in "AP" else 2)),
            "frame": str(sequence), "submission": str(sequence + 3), "value": str(sequence + 7),
            "device": "5", "epoch": "8", "target": "11", "targetGeneration": "12",
            "width": 64, "height": 32, "records": 2, "presented": True, "readback": "ready",
        }


def scene(data, index=1):
    nested = index == 1 and data.version in "PQ"
    component = {
        "type": "b720000000000010", "store": "9007199254740993",
        "world": index, "worldGeneration": 7, "entity": 4, "entityGeneration": 3, "slot": 5, "generation": 9,
    }
    asset = PREVIEW if index else MAIN
    green = nested and data.version == "Q"
    return {
        "index": index, "kind": "scene", "source": "image", "view": 0, "span": index, "item": 0,
        "pass": 0, "viewport": "1", "order": str(index + 1), "field": "1", "opacityField": "0",
        "localId": "11", "tag": "0", "batch": None,
        "texture": {"guid": GREEN if green else BLADE, "localId": "8" if green else "7", "variant": 0},
        "origin": {"root": LAYOUT if nested else asset, "asset": asset,
                   "node": "1", "sites": ["20"] if nested else []},
        "component": component, "transform": [16, 0, 16 * index, 0, 16, 0],
        "clip": {"x": 0, "y": 0, "width": 64, "height": 32},
    }


def properties(data):
    """Decimal properties of one submitted preview, including the application-held declaration."""
    row = scene(data)
    origin, component = row["origin"], row["component"]
    texture = row["texture"]
    nested = bool(origin["sites"])
    return {
        "store": component["store"], "world": str(component["world"]), "worldGen": str(component["worldGeneration"]),
        "collection": "2", "collectionGen": "6",
        "entity": str(component["entity"]), "entityGen": str(component["entityGeneration"]),
        "type": str(int(component["type"], 16)), "component": str(component["slot"]),
        "componentGen": str(component["generation"]), "revision": "5", "localId": row["localId"],
        "field": row["field"], "root": str(int(origin["root"], 16)), "asset": str(int(origin["asset"], 16)),
        "node": origin["node"], "siteCount": "1" if nested else "0", "site": "20" if nested else "0",
        "lease": "9007199254740995", "guid": str(int(texture["guid"], 16)), "slice": texture["localId"],
        "variant": str(texture["variant"]), "write": "2" if data.version == "Q" else "1",
        "layer": "2" if nested else "1", "mainState": str(0xa5010001), "previewState": str(0xa5010002),
        "siblingState": str(0xa5010003 if nested else 0),
    }


def submission(data, index=1, *, current=None, sequence=45, mount=None):
    frame = data.frame(sequence=sequence, mount=mount)
    live = properties(current or data)
    project = {
        **live, "nested": live["siteCount"], "visible": "2", "device": "5",
        "mainWorld": "0", "mainWorldGen": "7", "mainCollection": "3", "mainCollectionGen": "6",
        "mainEntity": "4", "mainEntityGen": "3", "mainComponent": "5", "mainComponentGen": "9",
        "hFrame": frame["frame"], "hSubmission": frame["submission"], "hTarget": frame["target"],
        "hTargetGen": frame["targetGeneration"], "hDevice": frame["device"],
        "hEpoch": frame["epoch"], "hValue": frame["value"],
    }
    project.update({"h" + k[0].upper() + k[1:]: value for k, value in properties(data).items()})
    return dict(frame=frame, record=scene(data, index), project=project, catalog=data.catalog)


def invalid_handles(proof, prefix):
    # Zero is a legal slot but never a legal generation.
    for name in ("world", "worldGen", "collection", "collectionGen", "entity", "entityGen",
                 "component", "componentGen"):
        field = prefix + name[0].upper() + name[1:] if prefix else name
        missing = dict(proof)
        del missing[field]
        yield field, missing, "assignment_missing", "missing"
        values = ["01", str(1 << 32)]
        if name.endswith("Gen"):
            values.append("0")
        for value in values:
            yield field, {**proof, field: value}, "owner_mismatch", "mismatch"


def canonical(value):
    return json.dumps(value, sort_keys=True, allow_nan=False)


class TraceAssignments(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        data = Path(os.environ["NOVA_UPDATE_DATA"]).resolve(strict=True)
        cls.published = {(target, v): Publication(data, target, v) for target in TARGETS for v in "ABPQ"}

    def lookup(self, frame, record, project, catalog):
        args = frame, record, project, catalog
        original = canonical(args)
        result = resolve(*args)
        self.assertEqual(canonical(args), original, "resolution mutated the retained input")
        self.assertEqual(canonical(result["owner"]), canonical(record))
        return result

    def accepted(self, data, sample, *, runtime=False, write=None):
        row = sample["record"]
        result = self.lookup(**sample)
        preview = row["index"] == 1
        placed = preview and data.version in "PQ"
        template = data.edge(PREVIEW if preview else MAIN, "1")
        winner = data.edge(LAYOUT, "20") if placed else template
        assignment = {
            "layer": "runtime" if runtime else "placement" if placed else "template",
            "write": write or ("2" if placed and data.version == "Q" else "1"),
            "template": template, "include": data.edge(LAYOUT, "20", "prefab") if placed else None,
            "collection": {"slot": 2 if preview else 3, "generation": 6},
        }
        self.assertEqual(result, {
            "status": "resolved", "reason": "ok", "owner": row, "texture": data.texture(row["texture"]["guid"]),
            "candidates": [] if runtime else [winner], "assignment": assignment,
        })
        return result

    def reject(self, sample, reason="owner_mismatch", status="mismatch", **changes):
        original = self.lookup(**sample)
        self.assertEqual(original["status"], "resolved")
        bad = self.lookup(**{**sample, **changes})
        self.assertEqual((bad["status"], bad["reason"]), (status, reason))
        self.assertEqual(bad["candidates"], [])
        self.assertIsNone(bad["assignment"])
        self.assertIsNone(bad["texture"])
        self.assertEqual(self.lookup(**sample), original)

    def reject_live(self, data, proof, broken, reason="owner_mismatch", status="mismatch"):
        version = dict(data.identity, mount=data.frame()["mount"])
        before = canonical((version, proof, broken, data.catalog))
        original = resolve_live(version, proof, data.catalog)
        self.assertEqual(original["status"], "resolved")
        self.assertEqual(resolve_live(version, broken, data.catalog), {
            "status": status, "reason": reason, "owner": None, "candidates": [],
            "texture": None, "assignment": None,
        })
        self.assertEqual(resolve_live(version, proof, data.catalog), original)
        self.assertEqual(canonical((version, proof, broken, data.catalog)), before)

    def test_one_changed_texture_keeps_each_authored_field_on_both_draws(self):
        for target in TARGETS:
            a, b = (self.published[target, v] for v in "AB")
            self.assertEqual(a.identity["buildId"], b.identity["buildId"])
            self.assertNotEqual(a.identity["contentRevision"], b.identity["contentRevision"])
            for index in (0, 1):
                with self.subTest(target=target, index=index):
                    original = self.accepted(a, submission(a, index, current=b))
                    changed = self.accepted(b, submission(b, index, sequence=46))
                    self.assertEqual(original["owner"], changed["owner"])
                    self.assertEqual(original["assignment"], changed["assignment"])
                    self.assertNotEqual(original["texture"]["sha256"], changed["texture"]["sha256"])
                    self.assertEqual(self.accepted(a, submission(a, index, sequence=47, mount=3)), original)
                    self.assertEqual(self.accepted(a, submission(a, index)), original)

    def test_equal_values_still_require_the_placement_declaration(self):
        for target in TARGETS:
            with self.subTest(target=target):
                p, q = (self.published[target, v] for v in "PQ")
                original = submission(p, current=q)
                before = self.accepted(p, original)
                after = self.accepted(q, submission(q, sequence=46))
                self.assertEqual(self.accepted(p, submission(p, 0)), self.accepted(q, submission(q, 0)))
                self.assertEqual(before["assignment"]["template"], after["assignment"]["template"])
                self.assertEqual(before["assignment"]["template"]["target"], before["candidates"][0]["target"])
                self.assertNotEqual(before["assignment"]["template"]["source"], before["candidates"][0]["source"])
                self.assertEqual(before["owner"]["component"], after["owner"]["component"])
                self.assertEqual(before["owner"]["origin"], after["owner"]["origin"])
                self.assertEqual((before["texture"]["guid"], before["texture"]["localId"]), (BLADE, "7"))
                self.assertEqual((after["texture"]["guid"], after["texture"]["localId"]), (GREEN, "8"))
                self.reject(original, project=dict(original["project"], hLayer="1"))
                self.assertEqual(self.accepted(p, original), before)

    def test_live_preview_cannot_replace_a_historical_assignment(self):
        for target in TARGETS:
            with self.subTest(target=target):
                p, q = (self.published[target, v] for v in "PQ")
                sample = submission(p, current=q)
                old = self.accepted(p, sample)
                current = self.accepted(q, submission(q))
                project = sample["project"]
                version = dict(q.identity, mount="2")
                names = ("kind", "source", "component", "origin", "field", "localId", "texture")
                current["owner"] = {k: current["owner"][k] for k in names}
                self.assertEqual(resolve_live(version, project, q.catalog), current)
                frozen = dict(project, revision="19", layer="3", write="9007199254740997", guid="0", slice="0")
                self.assertEqual(self.lookup(**dict(sample, project=frozen)), old)
                for mapping, reason in ((None, "map_missing"), (p.catalog, "map_mismatch")):
                    bad = resolve_live(version, project, mapping)
                    self.assertEqual(bad["reason"], reason)
                    self.assertIsNone(bad["assignment"])
                    self.assertEqual(resolve_live(version, project, q.catalog), current)
                self.assertEqual(self.accepted(p, sample), old)

    def test_reclaimed_history_and_proof_from_a_different_submission(self):
        for key, data in self.published.items():
            sample = submission(data)
            proof = sample["project"]
            with self.subTest(key=key):
                self.reject(sample, "assignment_missing", "missing", project=None)
                live = {k: v for k, v in proof.items() if not k.startswith("h")}
                self.reject(sample, "assignment_missing", "missing", project=live)
                self.reject(sample, project=submission(data, sequence=99)["project"])
            for field in ("hFrame", "hSubmission", "hTarget", "hTargetGen", "hDevice", "hEpoch", "hValue"):
                with self.subTest(key=key, field=field):
                    self.reject(sample, project={**proof, field: str(int(proof[field]) + 1)})
            self.assertEqual(len(proof) - len(live), 34)
            for field in sorted(proof.keys() - live.keys()):
                with self.subTest(key=key, missing=field):
                    partial = dict(proof)
                    del partial[field]
                    self.reject(sample, "assignment_missing", "missing", project=partial)

    def test_wrong_catalog_and_retired_map_do_not_use_the_next_delivery(self):
        for target in TARGETS:
            other = "windows" if target == "web" else "web"
            for version, replacement in ("AB", "BA", "PQ", "QP"):
                data, newer = self.published[target, version], self.published[target, replacement]
                sample = submission(data, current=newer)
                peer = self.published[other, version]
                with self.subTest(target=target, version=version):
                    self.reject(sample, "map_missing", "missing", catalog=None)
                    for wrong in (newer, peer):
                        self.reject(sample, "map_mismatch", catalog=wrong.catalog)
                for k, value in peer.identity.items():
                    with self.subTest(target=target, version=version, mixed=k):
                        self.assertNotEqual(sample["frame"][k], value)
                        self.reject(sample, "map_mismatch", frame={**sample["frame"], k: value})

    def test_undrawn_sibling_is_not_the_submitted_preview(self):
        for target in TARGETS:
            for v in "PQ":
                data = self.published[target, v]
                sample = submission(data)
                record = sample["record"]
                self.assertEqual(data.edge(LAYOUT, "10", "prefab")["target"], PREVIEW)
                for sites in (["10"], ["30"], ["20", "10"], [], [20], ["020"]):
                    with self.subTest(target=target, version=v, sites=sites):
                        origin = dict(record["origin"], sites=sites)
                        self.reject(sample, record=dict(record, origin=origin))
                # Both parent nodes contain the same template. Even agreeing with
                # a forged site in the proof does not make the sibling a draw.
                sibling = dict(record, origin=dict(record["origin"], sites=["10"]))
                with self.subTest(target=target, version=v, proof="sibling"):
                    self.reject(sample, project=dict(sample["project"], hSite="10"))
                    self.reject(sample, record=sibling, project=dict(sample["project"], hSite="10"))

    def test_wrong_component_generation_and_draw_slot_are_rejected(self):
        for target in TARGETS:
            data = self.published[target, "P"]
            for index in (0, 1):
                sample = submission(data, index)
                row = sample["record"]
                for name, value in row["component"].items():
                    with self.subTest(target=target, index=index, component=name):
                        if name == "type":
                            changed = "b720000000000011"
                        elif name == "store":
                            changed = str(int(value) - 1)
                        else:
                            changed = value + 1
                        self.reject(sample, record=dict(row, component={**row["component"], name: changed}))
                for field, value in (("view", 1), ("span", 1 - index), ("item", 1), ("item", False),
                                     ("field", "2"), ("localId", "12"), ("source", "unknown")):
                    with self.subTest(target=target, index=index, field=field):
                        self.reject(sample, record={**row, field: value})
                with self.subTest(target=target, index=index, field="typed handle"):
                    component = dict(row["component"], world=bool(index))
                    self.reject(sample, record=dict(row, component=component))

    def test_scene_records_are_owned_by_their_original_submission_slot(self):
        for target in TARGETS:
            data = self.published[target, "P"]
            preview, main = submission(data), submission(data, 0)
            with self.subTest(target=target, field="outside submission"):
                self.reject(preview, frame=dict(preview["frame"], records=1))
            for field, value in (("index", 0), ("index", 2), ("index", True), ("batch", "7")):
                with self.subTest(target=target, field=field, value=value):
                    self.reject(preview, record={**preview["record"], field: value})
            with self.subTest(target=target, field="invalid preview in main proof"):
                self.reject(main, project=dict(main["project"], hEntityGen="0"))
            with self.subTest(target=target, field="two draws in one World"):
                self.reject(main, project=dict(main["project"], hWorld=main["project"]["mainWorld"]))
            with self.subTest(target=target, field="runtime preview outside delivery"):
                standalone = submission(self.published[target, "A"], 0)
                invalid = dict(standalone["project"], hWrite="2", hLayer="3", hGuid=str(int(GREEN, 16)), hSlice="8")
                self.reject(standalone, "texture_missing", "missing", project=invalid)

    def test_main_and_preview_cannot_share_a_world_slot(self):
        # A and P use the same slice on both draws. Even matching component
        # records cannot make two generations of one World slot coexist.
        for key, data in self.published.items():
            main, preview = submission(data, 0), submission(data)
            proof = preview["project"]
            with self.subTest(key=key, changed="mainWorld", query="preview"):
                self.reject(preview, project=dict(proof, mainWorld=proof["hWorld"]))
            with self.subTest(key=key, changed="mainWorld", query="live"):
                self.reject_live(data, proof, dict(proof, mainWorld=proof["world"]))
            for generation in (proof["mainWorldGen"], str(int(proof["mainWorldGen"]) + 1)):
                with self.subTest(key=key, generation=generation, query="live"):
                    self.reject_live(data, proof, dict(proof, world=proof["mainWorld"], worldGen=generation))
                with self.subTest(key=key, generation=generation, query="main"):
                    self.reject(main, project=dict(proof, hWorld=proof["mainWorld"], hWorldGen=generation))
                with self.subTest(key=key, generation=generation, query="preview"):
                    record = deepcopy(preview["record"])
                    record["component"].update(world=int(proof["mainWorld"]), worldGeneration=int(generation))
                    alias = dict(proof, hWorld=proof["mainWorld"], hWorldGen=generation)
                    self.reject(preview, project=alias, record=record)

    def test_both_worlds_require_complete_handles(self):
        for target in TARGETS:
            data = self.published[target, "P"]
            main, preview = submission(data, 0), submission(data)
            proof = preview["project"]
            for prefix in ("main", ""):
                for field, broken, reason, status in invalid_handles(proof, prefix):
                    with self.subTest(target=target, query="live", field=field, value=broken.get(field)):
                        self.reject_live(data, proof, broken, reason, status)
            for prefix in ("main", "h"):
                for field, broken, reason, status in invalid_handles(proof, prefix):
                    for query, sample in (("main", main), ("preview", preview)):
                        with self.subTest(target=target, query=query, field=field, value=broken.get(field)):
                            self.reject(sample, reason, status, project=broken)

    def test_current_and_frozen_preview_handles_are_independent(self):
        for target in TARGETS:
            p, q = (self.published[target, v] for v in "PQ")
            old = submission(p, current=q)
            proof = old["project"]
            with self.subTest(target=target, query="live"):
                version = dict(q.identity, mount="2")
                current = resolve_live(version, proof, q.catalog)
                self.assertEqual(current["status"], "resolved")
                broken = dict(proof, hWorld=proof["mainWorld"])
                self.assertEqual(resolve_live(version, broken, q.catalog), current)
                self.reject(old, project=broken)
            broken = dict(proof, world=proof["mainWorld"])
            with self.subTest(target=target, query="live alias"):
                self.reject_live(q, proof, broken)
            for index in (0, 1):
                with self.subTest(target=target, query="history", index=index):
                    sample = submission(p, index, current=q)
                    frozen = self.accepted(p, sample)
                    self.assertEqual(self.lookup(**dict(sample, project=broken)), frozen)

    def test_reused_slots_require_the_new_generations_and_keep_the_old_owner(self):
        for target in TARGETS:
            with self.subTest(target=target):
                data = self.published[target, "Q"]
                old = submission(data)
                before = self.accepted(data, old)
                later = submission(data, sequence=46)
                later["record"]["component"].update(worldGeneration=8, entityGeneration=4, generation=10)
                later["project"].update(hWorldGen="8", hEntityGen="4", hComponentGen="10", hCollectionGen="7")
                now = self.lookup(**later)
                self.assertEqual(now["status"], "resolved")
                self.assertEqual(later["project"]["collectionGen"], "6")
                self.assertEqual(now["assignment"]["collection"], {"slot": 2, "generation": 7})
                self.assertEqual(now["candidates"], before["candidates"])
                self.reject(old, record=later["record"])
                self.reject(later, record=old["record"])
                self.assertEqual(self.accepted(data, old), before)

    def test_an_overlay_using_the_same_slice_has_no_preview_assignment(self):
        for target in TARGETS:
            sample = submission(self.published[target, "P"])
            for kind in ("ui", "direct"):
                with self.subTest(target=target, kind=kind):
                    overlay = dict(sample["record"], kind=kind, source="unknown", tag="101", batch="7",
                                   component=None, origin=None, field="0", localId="0")
                    self.reject(sample, record=overlay)

    def test_proof_uses_decimal_ids_and_checks_every_matching_identity(self):
        for target in TARGETS:
            sample = submission(self.published[target, "Q"])
            proof = sample["project"]
            for key in ("hStore", "hWorld", "hWorldGen", "hEntity", "hEntityGen", "hType", "hComponent",
                        "hComponentGen", "hLocalId", "hField", "hRoot", "hAsset", "hNode", "hSiteCount",
                        "hGuid", "hSlice", "hVariant"):
                with self.subTest(target=target, field=key):
                    self.reject(sample, project={**proof, key: str(int(proof[key]) + 1)})
            for key, value in (("hWrite", "0"), ("hWrite", str(1 << 64)), ("hLayer", "4"), ("hLayer", "02"),
                               ("hLayer", 2), ("hGuid", GREEN), ("hSite", "２０"), ("hCollectionGen", "0"),
                               ("hComponentGen", True), ("hCollection", str(1 << 32))):
                with self.subTest(target=target, malformed=key, value=value):
                    self.reject(sample, project={**proof, key: value})

    def test_equal_png_bytes_do_not_make_guid_and_slice_interchangeable(self):
        for target in TARGETS:
            b, p, q = (self.published[target, v] for v in "BPQ")
            self.assertEqual(b.texture(BLADE)["sha256"], q.texture(GREEN)["sha256"])
            for data, wrong in ((b, q), (p, q), (q, p)):
                with self.subTest(target=target, version=data.version):
                    sample = submission(data)
                    row, proof = sample["record"], sample["project"]
                    foreign = scene(wrong)["texture"]
                    self.reject(sample, record=dict(row, texture=foreign))
                    if data is not b:
                        # Swapping the matching proof as well still contradicts this map's winner.
                        forged = dict(proof, hGuid=str(int(foreign["guid"], 16)), hSlice=foreign["localId"])
                        self.reject(sample, record=dict(row, texture=foreign), project=forged)
                    missing = dict(row["texture"], guid="c300000000000099")
                    self.reject(sample, record=dict(row, texture=missing))
                    for local in ("0", "9", "07", 7):
                        texture = dict(row["texture"], localId=local)
                        self.reject(sample, record=dict(row, texture=texture))

    def test_runtime_write_keeps_the_original_template_without_claiming_a_static_winner(self):
        for target in TARGETS:
            p, q = (self.published[target, v] for v in "PQ")
            for actual in (p, q):
                with self.subTest(target=target, actual=actual.version):
                    sample = submission(p)
                    texture = scene(actual)["texture"]
                    sample["record"]["texture"] = texture
                    for write in ("9007199254740993", "9007199254740994"):
                        sample["project"].update(hLayer="3", hWrite=write,
                                                 hGuid=str(int(texture["guid"], 16)), hSlice=texture["localId"])
                        self.accepted(p, sample, runtime=True, write=write)

    def test_ambiguous_authoring_rows_do_not_select_the_first_candidate(self):
        # Inject a duplicate into a private copy only. Recheck the real, immutable
        # catalog after each failure. Both candidate rows have the same value.
        for target in TARGETS:
            data = self.published[target, "Q"]
            sample = submission(data)
            for asset, field in ((LAYOUT, "nodes[1].image"), (PREVIEW, "nodes[0].image")):
                with self.subTest(target=target, field=field):
                    corrupt = json.loads(canonical(data.catalog))
                    edges = corrupt["mapping"]["assets"][asset]["references"]
                    edges.append(deepcopy(next(edge for edge in edges if edge["field"] == field)))
                    self.reject(sample, "ambiguous_field", "ambiguous", catalog=corrupt)

    def test_missing_or_modified_mapping_does_not_borrow_the_template_texture(self):
        for target in TARGETS:
            data = self.published[target, "Q"]
            sample = submission(data)
            for part, reason in (("texture", "texture_missing"), ("slices", "slice_missing"),
                                 ("field", "field_missing"), ("path", "map_mismatch")):
                with self.subTest(target=target, part=part):
                    copy = json.loads(canonical(data.catalog))
                    assets = copy["mapping"]["assets"]
                    if part == "texture":
                        del assets[GREEN]
                    elif part == "slices":
                        assets[GREEN]["slices"].clear()
                    elif part == "field":
                        refs = assets[LAYOUT]["references"]
                        refs.remove(next(r for r in refs if r["field"] == "nodes[1].image"))
                    else:
                        assets[GREEN]["path"] = assets[BLADE]["path"]
                    self.reject(sample, reason, "mismatch" if part == "path" else "missing", catalog=copy)

    def test_explanations_do_not_retain_mutable_aliases(self):
        for target in TARGETS:
            q = self.published[target, "Q"]
            sample = submission(q)
            result = self.accepted(q, sample)
            result["owner"]["origin"]["sites"].clear()
            result["texture"]["slice"]["rect"][0] = 17
            result["assignment"]["template"]["original"]["localId"] = "99"
            result["assignment"]["include"]["original"].clear()
            result["assignment"]["collection"]["generation"] = 0
            result["candidates"][0]["original"].clear()
            self.assertEqual(sample, submission(q))
            self.accepted(q, sample)


if __name__ == "__main__":
    unittest.main()
