"""TEST-010-09. Check the V05 startup closure using the catalog reader and the Builder CLI.

Set NOVA_LIBRARY_TOOLS to use an installed NovaModules and NovaMetadata prefix.
Without it the tests stage the two source generators in a temporary tools directory.
"""
from copy import deepcopy
from hashlib import sha256
import json
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
sys.path[:0] = [str(HERE), str(ROOT / "tools/asset_baker"), str(ROOT / "tools/project_builder")]

from project_fixture import BLADE, MAIN, PREVIEW, write_project
from nova_baker.library_catalog import read_catalog, write_catalog
from nova_baker.library_graph import build_import_graph
from nova_baker.library_groups import resolve_groups
from nova_baker.registry import CookError
from nova_baker.source_index import scan_project
from nova_builder.library_project import build_project, inspect_project, plan_project


# Decode v1 independently of the writer and its reader. All offsets are bytes.
PACK = struct.Struct("<4sHBBII32s32s")
BLOCK = struct.Struct("<4sHBBQII")
CLI = ROOT / "tools/project_builder/nova_library.py"


def canonical(value):
    return json.dumps(value, sort_keys=True, separators=(",", ":"), ensure_ascii=False).encode("utf-8")


def snapshot(root):
    return {file.relative_to(root): sha256(file.read_bytes()).hexdigest()
            for file in root.rglob("*") if file.is_file()}


def catalog_digest(catalog):
    unsealed = deepcopy(catalog)
    for pack in unsealed["packs"].values():
        del pack["sha256"]
    return sha256(canonical(unsealed)).digest()


def write_candidate(directory, catalog, packs):
    """Refresh every digest after a structural change so stale hashes cannot mask the error."""
    semantic = catalog_digest(catalog)
    for name, data in packs.items():
        data[PACK.size - 32:PACK.size] = semantic
        catalog["packs"][name]["sha256"] = sha256(data).hexdigest()
        (directory / (name + ".pack")).write_bytes(data)
    (directory / "catalog.json").write_bytes(canonical(catalog))


class StartupPacks(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory(prefix="nova packs ")
        self.addCleanup(tmp.cleanup)
        self.work = Path(tmp.name)
        self.out = self.work / "build output"

    def tools(self):
        prefix = os.getenv("NOVA_LIBRARY_TOOLS")
        if prefix:
            return Path(prefix).resolve()
        tools = self.work / "source tools"
        for name, file in (("NovaModules", "engine/bridges/registration/generate.py"),
                           ("NovaMetadata", "tools/binding_generator/library_metadata.py")):
            destination = tools / "share" / name
            destination.mkdir(parents=True)
            shutil.copyfile(ROOT / file, destination / Path(file).name)
        return tools

    def check_pack(self, directory, catalog, group, expected):
        descriptor = catalog["packs"][group]
        self.assertEqual(descriptor["file"], group + ".pack")
        raw = (directory / descriptor["file"]).read_bytes()
        self.assertEqual(descriptor["size"], len(raw))
        self.assertEqual(descriptor["sha256"], sha256(raw).hexdigest())
        self.assertEqual(PACK.unpack_from(raw), (
            b"NPK1", 1, {"windows": 1, "web": 2}[catalog["target"]],
            {"startup": 1, "onDemand": 2}[group], len(expected), 0,
            bytes.fromhex(catalog["compatibility"]), catalog_digest(catalog)))
        pos = PACK.size
        for guid in expected:
            row = catalog["assets"][guid]
            self.assertEqual((row["pack"], row["offset"]), (group, pos))
            size = row["size"]
            block = raw[pos:pos + size]
            self.assertEqual((len(block), size % 8), (size, 0))
            self.assertEqual(sha256(block).hexdigest(), row["sha256"])
            kind = 1 if guid == BLADE else 2
            self.assertEqual((row["typeGuid"], row["version"]), (f"b50000000000000{kind}", 1))
            self.assertEqual(BLOCK.unpack_from(block), (b"NBL1", 1, kind, 0, int(guid, 16), size, 0))
            if guid == BLADE:
                self.assertEqual(row["type"], "Texture")
                self.assertEqual((row["width"], row["height"]), (2, 2))
                self.assertEqual([(r["localId"], r["rect"]) for r in row["slices"]], [("7", [0, 0, 1, 1])])
                self.assertEqual(block[BLOCK.size:], struct.pack("<IIIIQIIII", 2, 2, 1, 16, 7, 0, 0, 1, 1)
                                 + bytes((255, 0, 0, 255)) * 4)
            else:
                self.assertEqual(row["type"], "Prefab")
                self.assertEqual([node["localId"] for node in row["nodes"]], ["1"])
                # V05 node 1, implicit Prefab component, image field 1 -> blade/7.
                tables = (struct.pack("<IIII", 1, 1, 1, 0)
                          + struct.pack("<QII", 1, 0, 1)
                          + struct.pack("<QII", 0xb500000000000002, 0, 1)
                          + struct.pack("<QQQBB6x", 1, int(BLADE, 16), 7, 1, 1))
                self.assertEqual(block[BLOCK.size:], tables)
            pos += size
        self.assertEqual(pos, len(raw))

    def test_texture_only_without_toolchain(self):
        project = write_project(self.work / "source")
        config = project / "nova.project.json"
        manifest = json.loads(config.read_bytes())
        manifest.update(assetRoots=["art"], groups={"startup": ["game:gear/blade"]})
        config.write_bytes(canonical(manifest))
        ids = project / "assets.ids.json"
        ids.write_bytes(canonical({"events": [row for row in json.loads(ids.read_bytes())["events"]
                                              if row["allocate"] == BLADE]}))
        index = scan_project(project)
        self.assertFalse(index.references)
        graph = build_import_graph(index, resolve_groups(index), [])
        self.out.mkdir()
        compatibility = sha256(b"texture-only test profile").hexdigest()
        catalog = write_catalog(self.out, index, graph, target="windows", compatibility=compatibility)
        self.assertEqual(set(catalog["assets"]), {BLADE})
        self.assertEqual(set(catalog["packs"]), {"startup"})
        self.check_pack(self.out, catalog, "startup", [BLADE])
        self.assertEqual(read_catalog(self.out, target="windows", compatibility=compatibility), catalog)
        with self.assertRaises(CookError):
            read_catalog(self.out, target="web")
        with self.assertRaises(CookError):
            read_catalog(self.out, compatibility=sha256(b"other profile").hexdigest())
        self.assertEqual(read_catalog(self.out, startup_only=True), catalog)

    def check_receipt(self, receipt, target):
        self.assertIs(receipt["linked"], False)
        self.assertEqual(receipt["target"], target)
        self.assertFalse(Path(receipt["directory"]).is_absolute())
        directory = (self.out / receipt["directory"]).resolve()
        self.assertTrue(directory.is_relative_to(self.out.resolve()))
        self.assertTrue((self.out / "current.json").is_file())
        raw = (directory / "catalog.json").read_bytes()
        catalog = json.loads(raw)
        self.assertEqual(raw, canonical(catalog))
        self.assertEqual(sha256(raw).hexdigest(), receipt["contentRevision"])
        self.assertEqual((catalog["schema"], catalog["version"], catalog["target"]),
                         ("nova.library.catalog", 1, target))
        for path in (str(self.work), self.work.as_posix()):
            self.assertNotIn(canonical(path)[1:-1], raw)
        self.assertEqual(inspect_project(self.out), catalog)
        return directory, catalog

    def check_v05(self, directory, catalog):
        graph = catalog["graph"]
        self.assertEqual(graph["startup"], [BLADE, MAIN])
        self.assertEqual(graph["onDemand"], [PREVIEW])
        self.assertEqual(graph["dependencies"], {BLADE: [], MAIN: [BLADE], PREVIEW: [BLADE]})
        self.assertCountEqual([(e["source"], e["field"], e["target"], e["localId"]) for e in graph["edges"]],
                              [(guid, "nodes[0].image", BLADE, "7") for guid in (MAIN, PREVIEW)])
        self.assertEqual({guid: row["key"] for guid, row in catalog["assets"].items()},
                         {BLADE: "game:gear/blade", MAIN: "game:unit/main", PREVIEW: "game:unit/preview"})
        self.assertEqual(set(catalog["packs"]), {"startup", "onDemand"})
        self.check_pack(directory, catalog, "startup", [BLADE, MAIN])
        self.check_pack(directory, catalog, "onDemand", [PREVIEW])

    def test_builder_publishes_the_imported_graph_and_bytes(self):
        tools = self.tools()
        project = write_project(self.work / "V05 source")
        before = snapshot(project)
        planned = plan_project(project, target="windows", tools=tools)
        receipt = build_project(project, self.out, target="windows", tools=tools)
        directory, catalog = self.check_receipt(receipt, "windows")
        self.assertEqual(snapshot(project), before)
        self.assertEqual(catalog["graph"], planned["graph"])
        self.assertEqual(catalog["compatibility"], planned["compatibility"])
        self.check_v05(directory, catalog)

        startup = directory / "startup.pack"
        demand = directory / "onDemand.pack"
        original = startup.read_bytes()
        for name, data in (("truncated", original[:-1]), ("swapped", demand.read_bytes()),
                           ("extra", original + b"\0"), ("empty", b"")):
            with self.subTest(name=name):
                startup.write_bytes(data)
                with self.assertRaises(CookError):
                    inspect_project(self.out, startup_only=True)
                startup.write_bytes(original)
                self.assertEqual(inspect_project(self.out), catalog)

    def cli(self, *args, success=True):
        process = subprocess.run([sys.executable, "-B", "-X", "utf8", str(CLI), *map(str, args)],
                                 cwd=self.work, capture_output=True, encoding="utf-8", timeout=120)
        self.assertEqual(process.returncode, 0 if success else 2, process.stdout + process.stderr)
        response = json.loads(process.stdout)
        self.assertIs(response["ok"], success)
        self.assertTrue(response["requestId"])
        self.assertEqual(response["stage"], args[0])
        if success:
            self.assertEqual(response["target"], response["result"]["target"])
        return response["result" if success else "error"]

    def test_dynamic_group_allows_startup_only_read_without_its_pack(self):
        tools = self.tools()
        project = write_project(self.work / "dynamic source", variant="dynamic")
        receipt = self.cli("build", project, "--out", self.out, "--target", "web", "--tools", tools)
        directory, catalog = self.check_receipt(receipt, "web")
        self.check_v05(directory, catalog)
        root, = catalog["graph"]["groups"]["onDemand"]
        self.assertEqual((root["guid"], root["field"], root["collection"]), (PREVIEW, "collections.gear[0]", "gear"))
        startup = directory / "startup.pack"
        demand = directory / "onDemand.pack"
        held = self.work / "held.pack"
        demand.rename(held)
        self.assertEqual(self.cli("inspect", self.out, "--startup-only"), catalog)
        self.check_pack(directory, catalog, "startup", [BLADE, MAIN])
        self.assertEqual(self.cli("inspect", self.out, success=False)["code"], "pack_missing")
        held.rename(demand)
        self.assertEqual(self.cli("inspect", self.out), catalog)
        startup.rename(held)
        with self.assertRaises(CookError) as failure:
            inspect_project(self.out, startup_only=True)
        self.assertEqual(failure.exception.diagnostic["code"], "pack_missing")
        held.rename(startup)
        self.assertEqual(inspect_project(self.out), catalog)

    def test_nested_prefab_promotes_the_full_on_demand_closure(self):
        tools = self.tools()
        project = write_project(self.work / "nested source", variant="dynamic")
        source = project / "prefabs/main.json"
        main = json.loads(source.read_bytes())
        main["nodes"] = [{"localId": "1", "prefab": {"guid": PREVIEW}}]
        source.write_bytes(canonical(main))
        receipt = build_project(project, self.out, target="windows", tools=tools)
        directory, catalog = self.check_receipt(receipt, "windows")
        graph = catalog["graph"]
        self.assertEqual(graph["dependencies"], {BLADE: [], PREVIEW: [BLADE], MAIN: [PREVIEW]})
        self.assertEqual(graph["startup"], [BLADE, PREVIEW, MAIN])
        self.assertEqual(graph["onDemand"], [])
        self.assertEqual(set(catalog["packs"]), {"startup"})
        self.assertFalse((directory / "onDemand.pack").exists())
        self.assertEqual(read_catalog(directory, startup_only=True), catalog)
        raw = (directory / "startup.pack").read_bytes()
        row = catalog["assets"][MAIN]
        self.assertEqual(row["pack"], "startup")
        end = row["offset"] + row["size"]
        self.assertEqual(raw[end - 32:end], struct.pack("<QQQBB6x", 2, int(PREVIEW, 16), 0, 2, 0))

    def test_reject_inconsistent_directory_and_blocks_even_with_fresh_digests(self):
        tools = self.tools()
        project = write_project(self.work / "semantic checks")
        receipt = build_project(project, self.out, target="windows", tools=tools)
        directory, original = self.check_receipt(receipt, "windows")
        candidate = self.work / "candidate"
        candidate.mkdir()
        files = {group: (directory / (group + ".pack")).read_bytes() for group in original["packs"]}

        def emit_good():
            write_candidate(candidate, deepcopy(original), {name: bytearray(raw) for name, raw in files.items()})
            self.assertEqual(read_catalog(candidate), original)

        emit_good()
        for case in ("slice", "dependency", "promotion", "offset", "count", "target", "binding", "reserved"):
            with self.subTest(case=case):
                catalog = deepcopy(original)
                packs = {name: bytearray(raw) for name, raw in files.items()}
                startup = packs["startup"]
                graph = catalog["graph"]
                main = catalog["assets"][MAIN]
                if case == "slice":
                    # Different in-bounds rectangle, with the unmodified binary slice table.
                    catalog["assets"][BLADE]["slices"][0]["rect"] = [1, 0, 1, 1]
                elif case == "dependency":
                    graph["dependencies"][MAIN] = []
                elif case == "promotion":
                    graph["startup"].remove(BLADE)
                    graph["onDemand"].insert(0, BLADE)
                elif case == "offset":
                    main["offset"] = (1 << 64) - 8
                elif case == "count":
                    struct.pack_into("<I", startup, 8, 0xffffffff)
                elif case == "target":
                    startup[6] = 2
                else:
                    # V05 has one field at the end. Alter its slice or a reserved byte
                    # and refresh the affected block digest before sealing the catalog.
                    start = main["offset"]
                    end = start + main["size"]
                    if case == "binding":
                        struct.pack_into("<Q", startup, end - 16, 8)
                    else:
                        startup[end - 1] = 1
                    main["sha256"] = sha256(startup[start:end]).hexdigest()
                write_candidate(candidate, catalog, packs)
                for startup_only in (False, True):
                    with self.assertRaises(CookError):
                        read_catalog(candidate, startup_only=startup_only)
                emit_good()
        self.assertEqual(inspect_project(self.out), original)

    def test_receipt_must_match_the_published_catalog(self):
        tools = self.tools()
        project = write_project(self.work / "receipt source")
        receipt = build_project(project, self.out, target="windows", tools=tools)
        _, catalog = self.check_receipt(receipt, "windows")
        pointer = self.out / "current.json"
        original = pointer.read_bytes()
        for key, value, code in (("target", "web", "catalog_mismatch"),
                                 ("compatibility", sha256(b"incompatible").hexdigest(), "catalog_mismatch"),
                                 ("contentRevision", sha256(b"unrelated").hexdigest(), "revision_mismatch")):
            with self.subTest(key=key):
                pointer.write_bytes(canonical({**receipt, key: value}))
                with self.assertRaises(CookError) as error:
                    inspect_project(self.out, startup_only=True)
                self.assertEqual(error.exception.diagnostic["code"], code)
                pointer.write_bytes(original)
                self.assertEqual(inspect_project(self.out), catalog)

    def test_invalid_collection_preserves_previous_publication(self):
        tools = self.tools()
        project = write_project(self.work / "mutable source", variant="dynamic")
        first = build_project(project, self.out, target="windows", tools=tools)
        directory, original = self.check_receipt(first, "windows")
        previous = snapshot(directory)
        pointer = (self.out / "current.json").read_bytes()
        config = project / "nova.project.json"
        manifest = json.loads(config.read_bytes())
        del manifest["collections"]
        config.write_bytes(canonical(manifest))
        with self.assertRaises(CookError) as failure:
            build_project(project, self.out, target="windows", tools=tools)
        diagnostic = failure.exception.diagnostic
        self.assertEqual((diagnostic["code"], diagnostic["path"], diagnostic["field"]),
                         ("undeclared_collection", "nova.project.json", "groups.onDemand[0]"))
        self.assertEqual((self.out / "current.json").read_bytes(), pointer)
        self.assertEqual(snapshot(directory), previous)
        self.assertEqual(inspect_project(self.out), original)
        manifest["collections"] = {"gear": ["game:unit/main"]}
        config.write_bytes(canonical(manifest))
        repaired = build_project(project, self.out, target="windows", tools=tools)
        self.assertNotEqual(first["contentRevision"], repaired["contentRevision"])
        updated, catalog = self.check_receipt(repaired, "windows")
        self.assertEqual(set(catalog["assets"]), {MAIN, BLADE})
        self.check_pack(updated, catalog, "startup", [BLADE, MAIN])


if __name__ == "__main__":
    unittest.main()
