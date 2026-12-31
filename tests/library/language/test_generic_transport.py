"""LBLANG-01. Exercise the core transport from both source and a relocated SDK."""
import hashlib
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest


SDK = Path(__file__).resolve().parents[3] / "sdk" / "csharp"
BUILD_ID = "4091a253e8f67cbd" * 4
OUTPUTS = ("include/nova/language.h", "Nova.Language.g.cs", "Nova.Language.cs", "manifest.json", "abi.json")


class GenericTransport(unittest.TestCase):
    def setUp(self):
        scratch = tempfile.TemporaryDirectory(prefix="nova_transport_")
        self.addCleanup(scratch.cleanup)
        self.work = Path(scratch.name)

    def invoke(self, out, *extra, platform="windows", sdk=SDK, failure=None):
        process = subprocess.run(
            [sys.executable, "-I", "-B", sdk / "generate.py", "--no-halo", "--out", out,
             "--build-id", BUILD_ID, "--platform", platform, *extra],
            cwd=self.work, capture_output=True, text=True)
        if failure:
            self.assertNotEqual(process.returncode, 0)
            self.assertIn(failure, process.stderr)
            self.assertFalse(out.exists())
            return
        self.assertEqual(process.returncode, 0, process.stderr)
        return {name: (out / name).read_bytes() for name in OUTPUTS}

    def test_tables_and_independent_sdk_regeneration(self):
        for platform in ("windows", "android", "ios", "web"):
            with self.subTest(platform=platform):
                sdk = self.work / platform
                files = self.invoke(sdk, platform=platform)
                for name, data in files.items():
                    self.assertNotIn(b"halo", data.lower(), name)
                abi = json.loads(files["abi.json"])
                manifest = json.loads(files["manifest.json"])
                self.assertEqual(manifest["platform"], platform)
                self.assertEqual(manifest["types"], [])
                self.assertEqual(manifest["descriptionVersion"], 0)
                self.assertEqual(manifest["abiDigest"], hashlib.sha256(files["abi.json"]).hexdigest())
                self.assertEqual(manifest["functions"], abi["functions"])
                self.assertEqual(list(abi["functions"]["Api"]),
                                 ["batch", "copyUtf8", "beginRequest", "cancelRequest", "postCompletion", "requestStop"])
                for name in abi["functions"]["Api"]:
                    self.assertIn(f" {name};".encode(), files["include/nova/language.h"])
                    self.assertIn(f" {name};".encode(), files["Nova.Language.g.cs"])
                    self.assertIn(f"table->{name} == null".encode(), files["Nova.Language.g.cs"])
                shutil.copyfile(SDK / "generate.py", sdk / "generate.py")
                self.assertEqual(files, self.invoke(sdk / "again", platform=platform, sdk=sdk))

    def test_optional_project_description_bound_to_layout(self):
        statuses = "Ok Invalid Stale Conflict Capacity Denied Incompatible Failed Pending Unsupported Unavailable Cancelled"
        method = dict(id=1, name="read", parameters=["Context&", "Token", "Definition&"], result="Result",
                      noexcept=True)
        record = dict(guid="1001002003004005", records={"Definition": {"members": [{"name": "count", "type": "uint32_t"}]}},
                      methods=[method])
        description = dict(types=[record], statusCodes={name: i for i, name in enumerate(statuses.split())},
                           mismatchCodes={"None": 0, "Version": 1, "Signature": 2, "Digest": 3})
        signature = hashlib.sha256((json.dumps(description, sort_keys=True, separators=(",", ":")) + "\n").encode())
        method.update(phase="active", permissions=["call"], stableId="1")
        record.update(name="Counter", namespace="nova::counter", provider="Score", retiredIds=[],
                      fields=[dict(name="count", id=1, stableId="1", type="uint32", required=True,
                                   permissions=["create", "read"])])
        description.update(generator=1, schema=1, version=8, platform="windows", targets={"game": ["Score"]},
                           signature=signature.hexdigest()[:16])
        path = self.work / "description.json"
        path.write_bytes(json.dumps(description).encode())
        digest = hashlib.sha256(path.read_bytes()).hexdigest()
        files = self.invoke(self.work / "typed", "--description", path, "--digest", digest)
        self.assertIn(b"public struct CounterDefinition", files["Nova.Language.g.cs"])
        self.assertIn(b"words[6] = (uint32_t)(8u);", files["include/nova/language.h"])
        self.assertEqual(json.loads(files["manifest.json"])["descriptionDigest"], digest)
        self.invoke(self.work / "mismatch", "--description", path, "--digest", "0" * 64, failure="project digest mismatch")
        self.invoke(self.work / "missing", "--description", path, failure="required together")
        self.invoke(self.work / "target", "--description", path, "--digest", digest, platform="web",
                    failure="target platform mismatch")

    def test_incomplete_api_and_wrapper_fail_before_output(self):
        sdk = self.work / "fixture"
        sdk.mkdir()
        for name in ("abi.json", "generate.py", "Nova.Language.cs"):
            shutil.copyfile(SDK / name, sdk / name)
        wrapper = sdk / "Nova.Language.cs"
        wrapper.write_bytes(wrapper.read_bytes() + b"\n// <nova-halo>\n")
        self.invoke(self.work / "broken", sdk=sdk, failure="unterminated optional wrapper")
        abi = json.loads((sdk / "abi.json").read_bytes())
        del abi["functions"]["Api"]["cancelRequest"]
        (sdk / "abi.json").write_bytes(json.dumps(abi).encode())
        self.invoke(self.work / "missing_slot", sdk=sdk, failure="unsupported core API table")


if __name__ == "__main__":
    unittest.main()
