"""TEST-010-12 / V07. Set NOVA_UPDATE_DATA to the updates/fixtures.py --out directory.

Check suggestions against the original project files and 09 receipts. Only
temporary copies are modified. No host, renderer or running instance is used.
"""
from hashlib import sha256
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[4]
sys.path.insert(0, str(ROOT / "tools/qa_cli"))
try:
    from trace_suggestions import suggest, verify
finally:
    del sys.path[0]

TARGETS = ("windows", "web")
TRANSITIONS = ("A->B", "B->A", "P->Q")
MAIN = "c300000000000021"
PREVIEW = "c300000000000022"
LAYOUT = "c300000000000023"


# Run in a fresh interpreter with just the installed tools, without modules
# inherited from the checkout or from another unittest.
INSTALLED_CHECK = """
import json
from pathlib import Path
import sys

root = Path.cwd()
tools = root / "tools"
sys.path.insert(0, str(tools / "qa_cli"))
from trace_suggestions import suggest, verify

rows = []
for target, transition in json.load(sys.stdin):
    before, after = transition.split("->")
    deliveries = root / "out/d" / target
    paths = (root / "projects" / before, deliveries / before, root / "projects" / after, deliveries / after)
    try:
        proposal = suggest(*paths, target=target, transition=transition)
        rows.append(verify(json.loads(json.dumps(proposal)), *paths, target=target, transition=transition))
    except ValueError as error:
        print(json.dumps({"rejected": str(error)}))
        sys.exit(2)
for name, module in sys.modules.items():
    if name.split(".")[0] in ("nova_baker", "nova_builder", "trace_catalog", "trace_suggestions"):
        if not Path(module.__file__).resolve().is_relative_to(tools):
            raise RuntimeError("unexpected dependency " + name)
print(json.dumps(rows))
"""


def encode(value):
    return json.dumps(value, sort_keys=True, ensure_ascii=False, allow_nan=False,
                      separators=(",", ":")).encode("utf-8")


def file_digest(path):
    return sha256(path.read_bytes()).hexdigest()


def read(path):
    return json.loads(path.read_bytes())


def reference(assets, guid, field):
    owner = assets[guid]
    row, = [r for r in owner["references"] if r["field"] == field]
    return {**row, "path": owner["path"], "sha256": owner["sha256"]}


def images(assets, version):
    rows = []
    if version != "Q":
        rows.extend(reference(assets, guid, "nodes[0].image") for guid in (MAIN, PREVIEW))
    if version in ("P", "Q"):
        rows.append(reference(assets, LAYOUT, "nodes[1].image"))
    return rows


class SuggestionTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        if not os.environ.get("NOVA_UPDATE_DATA"):
            raise RuntimeError("Set NOVA_UPDATE_DATA to the updates/fixtures.py --out directory")
        cls.data = Path(os.environ["NOVA_UPDATE_DATA"]).resolve()
        cls.argv = read(cls.data / "argv.json")
        cls.inputs = read(cls.data / "inputs.json")["hashes"]
        cls.saved = {}
        for target in TARGETS:
            for transition in TRANSITIONS:
                paths = cls.paths(target, transition)
                cls.saved[target, transition] = suggest(*paths, target=target, transition=transition)

    @classmethod
    def paths(cls, target, transition):
        before, after = transition.split("->")
        projects = cls.data / "projects"
        deliveries = cls.data / "out/d" / target
        return projects / before, deliveries / before, projects / after, deliveries / after

    def endpoint(self, target, version):
        key = f"d/{target}/{version}"
        directory = self.data / "out" / key
        receipt = read(directory / "delivery.json")
        delivery = file_digest(directory / "delivery.json")
        self.assertEqual(self.argv[key], [key, target, "development", "1", receipt["compatibility"], delivery])
        revision = file_digest(directory / "catalog.json")
        mapping = file_digest(directory / "sources.json")
        self.assertEqual(receipt["contentRevision"], revision)
        self.assertEqual(receipt["sourceMap"]["sha256"], mapping)
        project = self.data / "projects" / version
        inputs = {p.relative_to(project).as_posix(): file_digest(p) for p in project.rglob("*") if p.is_file()}
        self.assertEqual(inputs, self.inputs[version])
        endpoint = {"target": target, "profile": "development", "abi": 1, "buildId": receipt["buildId"],
                    "compatibility": receipt["compatibility"], "contentRevision": revision,
                    "delivery": delivery, "sourceMap": mapping, "inputs": inputs}
        assets = read(directory / "sources.json")["assets"]
        for owner in assets.values():
            self.assertEqual(owner["sha256"], inputs[owner["path"]])
        return endpoint, assets

    def test_receipts_changes_and_placement(self):
        for (target, transition), suggestion in self.saved.items():
            with self.subTest(target=target, transition=transition):
                old, new = transition.split("->")
                before, a = self.endpoint(target, old)
                after, b = self.endpoint(target, new)
                self.assertNotEqual(before["contentRevision"], after["contentRevision"])
                changed = [path for path, digest in before["inputs"].items() if after["inputs"][path] != digest]
                path = "prefabs/layout.json" if old == "P" else "art/blade.png"
                self.assertEqual(changed, [path])
                refs = {"before": images(a, old), "after": images(b, new)}
                placement = None
                if old == "P":
                    placement = {"root": LAYOUT, "asset": PREVIEW, "node": "1", "sites": ["20"],
                                 "before": reference(a, LAYOUT, "nodes[1].image"),
                                 "after": reference(b, LAYOUT, "nodes[1].image"),
                                 "template": reference(b, PREVIEW, "nodes[0].image"),
                                 "include": reference(b, LAYOUT, "nodes[1].prefab")}
                    self.assertEqual(placement["include"]["nodeLocalId"], "20")
                    self.assertEqual(placement["template"]["original"]["localId"], "7")
                    self.assertEqual(placement["after"]["original"]["localId"], "8")
                changes = [{"path": path, "before": before["inputs"][path], "after": after["inputs"][path]}]
                expected = {"transition": transition, "target": target, "before": before, "after": after,
                            "changes": changes, "placement": placement, "referrers": refs}
                expected["digest"] = sha256(encode(expected)).hexdigest()
                self.assertEqual(encode(suggestion), encode(expected))
                with self.assertRaises(TypeError):
                    suggestion["changes"][0]["path"] = "other"

    def test_saved_proposal_belongs_to_one_target_and_transition(self):
        for target, other in (("windows", "web"), ("web", "windows")):
            for stale, current in (("A->B", "B->A"), ("B->A", "P->Q"), ("P->Q", "A->B")):
                with self.subTest(target=target, stale=stale, current=current):
                    paths = self.paths(target, current)
                    with self.assertRaises(ValueError):
                        verify(self.saved[target, stale], *paths, target=target, transition=current)
            with self.subTest(target=target, wrong=other):
                paths = self.paths(target, "A->B")
                with self.assertRaises(ValueError):
                    verify(self.saved[other, "A->B"], *paths, target=target, transition="A->B")
                wire = json.loads(encode(self.saved[target, "A->B"]))
                wire["digest"] = self.saved[target, "B->A"]["digest"]
                with self.assertRaises(ValueError):
                    verify(wire, *paths, target=target, transition="A->B")

    def test_rehashed_proposal_cannot_hide_a_referrer_or_redirect_a_site(self):
        for target in TARGETS:
            for transition in ("A->B", "P->Q"):
                with self.subTest(target=target, transition=transition):
                    saved = self.saved[target, transition]
                    paths = self.paths(target, transition)
                    forged = json.loads(encode(saved))
                    if transition == "A->B":
                        forged["referrers"]["before"].pop()
                    else:
                        assets = read(paths[3] / "sources.json")["assets"]
                        forged["placement"]["sites"] = ["10"]
                        forged["placement"]["include"] = reference(assets, LAYOUT, "nodes[0].prefab")
                    del forged["digest"]
                    forged["digest"] = sha256(encode(forged)).hexdigest()
                    self.assertNotEqual(forged["digest"], saved["digest"])
                    with self.assertRaises(ValueError):
                        verify(forged, *paths, target=target, transition=transition)

    def test_installed_tools_without_checkout(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp).resolve()
            tools = shutil.copytree(self.data / "sdk/tools", root / "tools")
            self.assertFalse((tools / "asset_baker/nova_baker/source_edits.py").exists())
            (tools / "qa_cli").mkdir()
            for name in ("trace_catalog.py", "trace_suggestions.py"):
                shutil.copyfile(ROOT / "tools/qa_cli" / name, tools / "qa_cli" / name)
            shutil.copytree(self.data / "projects", root / "projects")
            shutil.copytree(self.data / "out/d", root / "out/d")

            def installed_check(cases, expected_exit):
                def inventory():
                    return {p.relative_to(root): file_digest(p) for p in root.rglob("*") if p.is_file()}

                original = inventory()
                result = subprocess.run([sys.executable, "-I", "-B", "-S", "-c", INSTALLED_CHECK],
                                        cwd=root, input=encode(cases), capture_output=True)
                self.assertEqual(inventory(), original)
                self.assertEqual(result.returncode, expected_exit, (result.stdout, result.stderr))
                return json.loads(result.stdout)

            for relative in ("NovaModules/generate.py", "NovaMetadata/library_metadata.py"):
                generator = tools / "share" / relative
                saved = generator.read_bytes()
                generator.unlink()
                try:
                    error = installed_check([("windows", "A->B")], 2)
                    self.assertIn(generator.name, error["rejected"])
                finally:
                    generator.write_bytes(saved)
            recovered = installed_check(list(self.saved), 0)
            self.assertEqual(encode(recovered), encode(list(self.saved.values())))

    def test_mixed_publications_and_unapproved_transitions(self):
        for target, other in (("windows", "web"), ("web", "windows")):
            a, da, b, db = self.paths(target, "A->B")
            p, dp, q, dq = self.paths(target, "P->Q")
            shipping = self.data / "out/s" / target / "A"
            other_b = self.data / "out/d" / other / "B"
            for label, transition, pair in (
                ("old delivery", "A->B", (a, da, b, da)),
                ("other target", "A->B", (a, da, b, other_b)),
                ("shipping", "A->B", (a, shipping, b, db)),
                ("no change", "A->B", (a, da, a, da)),
                ("wrong direction", "A->B", (b, db, a, da)),
                ("unsupported", "Q->P", (q, dq, p, dp)),
            ):
                with self.subTest(target=target, fault=label):
                    with self.assertRaises(ValueError):
                        suggest(*pair, target=target, transition=transition)

    def test_unchanged_asset_map_does_not_validate_another_game_entry(self):
        # The entry is absent from the asset map. Change it in both projects
        # so a comparison of just the two source trees still finds only blade.png.
        for target in TARGETS:
            with self.subTest(target=target), tempfile.TemporaryDirectory() as tmp:
                a, da, b, db = self.paths(target, "A->B")
                left = shutil.copytree(a, Path(tmp) / "left")
                right = shutil.copytree(b, Path(tmp) / "right")
                entry = Path("src/game.cpp")
                original = (left / entry).read_bytes()
                self.assertEqual(original, (right / entry).read_bytes())
                for project in (left, right):
                    (project / entry).write_bytes(original + b"\n")
                with self.assertRaises(ValueError):
                    suggest(left, da, right, db, target=target, transition="A->B")
                for project in (left, right):
                    (project / entry).write_bytes(original)
                restored = suggest(left, da, right, db, target=target, transition="A->B")
                self.assertEqual(encode(restored), encode(self.saved[target, "A->B"]))

    def test_relocated_sources_reject_stale_bytes_and_recover(self):
        for (target, transition), saved in self.saved.items():
            with self.subTest(target=target, transition=transition), tempfile.TemporaryDirectory() as tmp:
                original = self.paths(target, transition)
                paths = [shutil.copytree(src, Path(tmp) / str(i)) for i, src in enumerate(original)]
                wire = json.loads(encode(saved))
                options = {"target": target, "transition": transition}
                result = verify(wire, *paths, **options)
                self.assertEqual(encode(result), encode(saved))
                with self.assertRaises(TypeError):
                    result["after"]["inputs"]["src/game.cpp"] = "different"
                if transition == "B->A":
                    continue

                before, old, after, new = paths
                path = "prefabs/layout.json" if transition == "P->Q" else "art/blade.png"
                for file, stale in (
                    (after / path, (before / path).read_bytes()),
                    (before / "art/blade.png.meta", None),
                    (after / "art/blade.png.tmp", b"unfinished"),
                    (new / "sources.json", (old / "sources.json").read_bytes()),
                    (new / "onDemand.pack", (new / "onDemand.pack").read_bytes()[:-1]),
                ):
                    with self.subTest(fault=file.name):
                        contents = file.read_bytes() if file.exists() else None
                        self.assertNotEqual(contents, stale)
                        if stale is None:
                            file.unlink()
                        else:
                            file.write_bytes(stale)
                        if file.name == "layout.json":
                            # Old P and new Q have the same size. Keep even the timestamp.
                            self.assertEqual(len(contents), len(stale))
                            shutil.copystat(original[2] / path, file)
                        try:
                            with self.assertRaises(ValueError):
                                verify(wire, *paths, **options)
                        finally:
                            if contents is None:
                                file.unlink()
                            else:
                                file.write_bytes(contents)
                        self.assertEqual(encode(verify(wire, *paths, **options)), encode(saved))
                self.assertEqual(encode(wire), encode(saved))


if __name__ == "__main__":
    unittest.main()
