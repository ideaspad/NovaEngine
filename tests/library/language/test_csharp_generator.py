"""Unit and negative tests for sdk/csharp/generate.py across windows, web, android, and ios."""

from copy import deepcopy
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import types
import unittest


HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
SDK_CSHARP = ROOT / "sdk" / "csharp"
GENERATOR_PATH = SDK_CSHARP / "generate.py"
ABI_PATH = SDK_CSHARP / "abi.json"
METADATA_GENERATOR = ROOT / "tools" / "binding_generator" / "library_metadata.py"
REGISTRATION_GENERATOR = ROOT / "engine" / "bridges" / "registration" / "generate.py"
METADATA_FIXTURES = ROOT / "tests" / "library" / "metadata"

PLATFORMS = ("windows", "web", "android", "ios")
VALID_BUILD_ID = "0123456789abcdef" * 4
ALT_BUILD_ID = "fedcba9876543210" * 4
ASYMMETRIC_BUILD_ID = "".join(f"{i:02x}" for i in range(1, 33))


def _load_generator_module():
    spec = importlib.util.spec_from_file_location("nova_sdk_csharp_generate", GENERATOR_PATH)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


GEN = _load_generator_module()


def _canonical_signature(desc):
    obj = desc["types"][0]
    signatures = [
        {k: m[k] for k in ("id", "name", "parameters", "result", "noexcept")}
        for m in obj["methods"]
    ]
    contract = {
        "types": [{"guid": obj["guid"], "records": obj["records"], "methods": signatures}],
        "statusCodes": desc["statusCodes"],
        "mismatchCodes": desc["mismatchCodes"],
    }
    canonical = json.dumps(
        contract, sort_keys=True, ensure_ascii=False, allow_nan=False, separators=(",", ":")
    )
    return hashlib.sha256((canonical + "\n").encode("utf-8")).hexdigest()[:16]


def _make_halo_description(platform="windows"):
    """Build a canonical installed Halo description matching library_metadata.py output."""
    status_names = (
        "Ok Invalid Stale Conflict Capacity Denied Incompatible Failed "
        "Pending Unsupported Unavailable Cancelled"
    ).split()
    methods_spec = [
        (1, "open", ["Context*&"], "setup"),
        (2, "close", ["Context*&"], "shutdown"),
        (3, "create", ["Context&", "const Definition&", "Token&"], "active"),
        (4, "setOpacity", ["Context&", "Token", "float"], "active"),
        (5, "commit", ["Context&", "Token"], "active"),
        (6, "read", ["Context&", "Token", "Definition&"], "active"),
        (7, "destroy", ["Context&", "Token"], "active"),
    ]
    records = {
        "Token": {
            "size": 16,
            "alignment": 8,
            "members": [
                {"name": "owner", "type": "uint64_t", "offset": 0},
                {"name": "slot", "type": "uint32_t", "offset": 8},
                {"name": "generation", "type": "uint32_t", "offset": 12},
            ],
        },
        "Texture": {
            "size": 24,
            "alignment": 8,
            "members": [
                {"name": "guid", "type": "uint64_t", "offset": 0},
                {"name": "localId", "type": "uint64_t", "offset": 8},
                {"name": "hasLocalId", "type": "uint32_t", "offset": 16},
            ],
        },
        "Definition": {
            "size": 32,
            "alignment": 8,
            "members": [
                {"name": "texture", "type": "Texture", "offset": 0},
                {"name": "opacity", "type": "float", "offset": 24},
            ],
        },
        "Result": {
            "size": 24,
            "alignment": 8,
            "members": [
                {"name": "status", "type": "Status", "offset": 0},
                {"name": "field", "type": "uint64_t", "offset": 8},
                {"name": "mismatch", "type": "Mismatch", "offset": 16},
            ],
        },
        "Contract": {
            "size": 48,
            "alignment": 8,
            "members": [
                {"name": "version", "type": "uint32_t", "offset": 0},
                {"name": "signature", "type": "uint64_t", "offset": 8},
                {"name": "digest", "type": "uint8_t[32]", "offset": 16},
            ],
        },
    }
    desc = {
        "schema": 1,
        "version": 1,
        "generator": 1,
        "platform": platform,
        "targets": {
            "game": ["RuntimeCore", "Glow"],
            "tool": ["RuntimeCore", "ImportHelpers", "Glow"],
        },
        "statusCodes": {name: i for i, name in enumerate(status_names)},
        "mismatchCodes": {"None": 0, "Version": 1, "Signature": 2, "Digest": 3},
        "types": [
            {
                "guid": "a001002003004005",
                "name": "Halo",
                "provider": "Glow",
                "namespace": "nova::halo",
                "retired": [4],
                "retiredIds": ["4"],
                "fields": [
                    {
                        "id": 1,
                        "stableId": "1",
                        "name": "texture",
                        "type": "Texture",
                        "required": True,
                        "permissions": ["create", "prefab", "read"],
                    },
                    {
                        "id": 2,
                        "stableId": "2",
                        "name": "opacity",
                        "type": "float32",
                        "required": False,
                        "default": 1.0,
                        "range": [0.0, 1.0],
                        "finite": True,
                        "permissions": ["create", "prefab", "read", "update"],
                        "setter": "setOpacity",
                    },
                ],
                "methods": [
                    {
                        "id": mid,
                        "stableId": str(mid),
                        "name": name,
                        "parameters": params,
                        "result": "Result",
                        "permissions": ["call"],
                        "phase": phase,
                        "noexcept": True,
                    }
                    for mid, name, params, phase in methods_spec
                ],
                "records": records,
            }
        ],
    }
    desc["signature"] = _canonical_signature(desc)
    return desc


def _le_words_hex(hex_str):
    return [f"0x{w:08x}u" for w in struct.unpack("<8I", bytes.fromhex(hex_str))]


def _extract_c_layout_words(header_text):
    matches = re.findall(r"^\s*words\[(\d+)\] = \(uint32_t\)\((.+)\);$", header_text, re.M)
    indices = [int(i) for i, _ in matches]
    if indices != list(range(len(indices))):
        raise AssertionError(f"non-contiguous C layout indices: {indices}")
    return [expr for _, expr in matches]


def _extract_cs_layout_words(cs_text):
    match = re.search(r"return new uint\[\]\s*\{\n(.*?)\n\s*\};", cs_text, re.S)
    if not match:
        raise AssertionError("missing Native.Layout() uint[] initializer")
    words = []
    for line in match.group(1).splitlines():
        stripped = line.strip()
        if not stripped.endswith(","):
            raise AssertionError(f"unexpected C# layout line: {line!r}")
        words.append(stripped[:-1])
    return words


class GeneratorTestCase(unittest.TestCase):
    """Shared temporary-directory and CLI harness for sdk/csharp/generate.py."""

    def setUp(self):
        scratch = tempfile.TemporaryDirectory(prefix="nova_csharp_gen_")
        self.addCleanup(scratch.cleanup)
        self.work = Path(scratch.name)
        self.abi_bytes = ABI_PATH.read_bytes()
        self.abi_digest = hashlib.sha256(self.abi_bytes).hexdigest()
        self.abi_data = json.loads(self.abi_bytes.decode("utf-8"))

    def write_json_bytes(self, name, raw_bytes):
        path = self.work / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(raw_bytes)
        return path, hashlib.sha256(raw_bytes).hexdigest()

    def write_description(self, desc, name="halo.json"):
        raw = (json.dumps(desc, indent=2, ensure_ascii=False) + "\n").encode("utf-8")
        return self.write_json_bytes(name, raw)

    def write_abi(self, abi_obj, name="abi.json"):
        raw = (json.dumps(abi_obj, indent=2, ensure_ascii=False) + "\n").encode("utf-8")
        return self.write_json_bytes(name, raw)

    def run_cli(self, *, abi=ABI_PATH, description, digest, platform, build_id=VALID_BUILD_ID, out):
        cmd = [
            sys.executable,
            "-B",
            str(GENERATOR_PATH),
            "--abi",
            str(abi),
            "--description",
            str(description),
            "--digest",
            digest,
            "--platform",
            platform,
            "--build-id",
            build_id,
            "--out",
            str(out),
        ]
        return subprocess.run(cmd, capture_output=True, text=True, check=False)

    def run_direct(self, *, abi=ABI_PATH, description, digest, platform, build_id=VALID_BUILD_ID, out):
        args = types.SimpleNamespace(
            abi=Path(abi),
            description=Path(description),
            digest=digest,
            platform=platform,
            build_id=build_id,
            out=Path(out),
        )
        GEN.generate(args)

    def assert_cli_fails(self, expected_substring, **kwargs):
        out = kwargs["out"]
        proc = self.run_cli(**kwargs)
        self.assertEqual(proc.returncode, 1, f"expected failure, got rc={proc.returncode}, stdout={proc.stdout!r}")
        self.assertIn("language generation failed:", proc.stderr)
        self.assertIn(expected_substring, proc.stderr)
        self.assertFalse(out.exists(), f"failed generation must not create outputs under {out}")
        return proc

    def assert_direct_fails(self, expected_substring, **kwargs):
        out = kwargs["out"]
        with self.assertRaises(ValueError) as ctx:
            self.run_direct(**kwargs)
        self.assertIn(expected_substring, str(ctx.exception))
        self.assertFalse(out.exists(), f"failed generation must not create outputs under {out}")

    def read_outputs(self, out):
        expected_rel = (
            Path("include/nova/language.h"),
            Path("Nova.Language.g.cs"),
            Path("manifest.json"),
        )
        actual_rel = sorted(p.relative_to(out) for p in out.rglob("*") if p.is_file())
        self.assertEqual(actual_rel, sorted(expected_rel))
        return {rel.as_posix(): (out / rel).read_bytes() for rel in expected_rel}


class TestDeterministicEmission(GeneratorTestCase):
    """Verify deterministic C99, C#, and manifest emission across windows, web, android, and ios."""

    def test_deterministic_emission_across_all_platforms(self):
        outputs_by_platform = {}
        digests_by_platform = {}
        for platform in PLATFORMS:
            with self.subTest(platform=platform):
                desc = _make_halo_description(platform=platform)
                desc_path, desc_digest = self.write_description(desc, f"{platform}/halo.json")
                digests_by_platform[platform] = desc_digest

                out_a = self.work / f"out_{platform}_a"
                out_b = self.work / f"out_{platform}_b"
                proc_a = self.run_cli(description=desc_path, digest=desc_digest, platform=platform, out=out_a)
                proc_b = self.run_cli(description=desc_path, digest=desc_digest, platform=platform, out=out_b)
                self.assertEqual(proc_a.returncode, 0, proc_a.stderr)
                self.assertEqual(proc_b.returncode, 0, proc_b.stderr)
                self.assertEqual(proc_a.stderr, "")
                self.assertEqual(proc_b.stderr, "")

                files_a = self.read_outputs(out_a)
                files_b = self.read_outputs(out_b)
                self.assertEqual(files_a, files_b)

                for rel, raw in files_a.items():
                    self.assertNotIn(b"\r\n", raw, f"CRLF emitted in {rel}")
                    self.assertTrue(raw.endswith(b"\n"), f"missing trailing LF in {rel}")

                manifest = json.loads(files_a["manifest.json"].decode("utf-8"))
                self.assertEqual(manifest["schema"], 1)
                self.assertEqual(manifest["platform"], platform)
                self.assertEqual(manifest["buildId"], VALID_BUILD_ID)
                self.assertEqual(manifest["abiDigest"], self.abi_digest)
                self.assertEqual(manifest["haloVersion"], 1)
                self.assertEqual(manifest["haloSignature"], desc["signature"])
                self.assertEqual(manifest["haloDigest"], desc_digest)
                self.assertEqual(manifest["typeGuid"], "a001002003004005")
                self.assertEqual(manifest["abiVersion"], self.abi_data["abiVersion"])
                self.assertEqual(manifest["runtimeVersion"], self.abi_data["runtimeVersion"])
                self.assertEqual(manifest["callConvention"], "cdecl")
                self.assertEqual(manifest["statusCodes"], self.abi_data["statusCodes"])
                self.assertEqual(manifest["records"], self.abi_data["records"])
                self.assertEqual(manifest["functions"], self.abi_data["functions"])

                outputs_by_platform[platform] = files_a

        # Each platform description has distinct bytes (due to platform field), so haloDigest and
        # manifest.platform must differ across all 4 platforms while haloSignature remains identical.
        self.assertEqual(len(set(digests_by_platform.values())), len(PLATFORMS))
        signatures = {
            json.loads(outputs_by_platform[p]["manifest.json"].decode("utf-8"))["haloSignature"]
            for p in PLATFORMS
        }
        self.assertEqual(len(signatures), 1)

    def test_idempotent_regeneration_skips_unchanged_writes(self):
        desc_path, desc_digest = self.write_description(_make_halo_description("web"), "idempotent/halo.json")
        out = self.work / "out_idempotent"
        self.run_direct(description=desc_path, digest=desc_digest, platform="web", out=out)
        first = self.read_outputs(out)

        old_time = 1_700_000_000
        for rel in first:
            os.utime(out / rel, (old_time, old_time))

        self.run_direct(description=desc_path, digest=desc_digest, platform="web", out=out)
        second = self.read_outputs(out)
        self.assertEqual(first, second)
        for rel in first:
            self.assertEqual(int((out / rel).stat().st_mtime), old_time, f"unchanged file rewritten: {rel}")

    def test_c99_and_csharp_structure_and_layout_word_parity(self):
        for platform in PLATFORMS:
            with self.subTest(platform=platform):
                desc = _make_halo_description(platform=platform)
                desc_path, desc_digest = self.write_description(desc, f"parity/{platform}.json")
                out = self.work / f"out_parity_{platform}"
                self.run_direct(
                    description=desc_path,
                    digest=desc_digest,
                    platform=platform,
                    build_id=ASYMMETRIC_BUILD_ID,
                    out=out,
                )
                files = self.read_outputs(out)
                c_text = files["include/nova/language.h"].decode("utf-8")
                cs_text = files["Nova.Language.g.cs"].decode("utf-8")

                # Verify C99 guards, calling convention macro, and identity macros.
                self.assertIn("#ifndef NOVA_LANGUAGE_H\n#define NOVA_LANGUAGE_H", c_text)
                self.assertIn("#include <stddef.h>\n#include <stdint.h>", c_text)
                self.assertIn("#ifdef _WIN32\n#define NOVA_LANG_CALL __cdecl\n#else\n#define NOVA_LANG_CALL\n#endif", c_text)
                self.assertIn('#ifdef __cplusplus\nextern "C" {\n#endif', c_text)
                self.assertIn("#define NOVA_LANG_VERSION 1u", c_text)
                self.assertIn("#define NOVA_LANG_RUNTIME_VERSION 2u", c_text)
                self.assertIn("#define NOVA_LANG_HALO_VERSION 1u", c_text)
                self.assertIn(f"#define NOVA_LANG_HALO_SIGNATURE UINT64_C(0x{desc['signature']})", c_text)
                expected_digest_bytes = ", ".join(f"0x{b:02x}" for b in bytes.fromhex(desc_digest))
                self.assertIn(f"#define NOVA_LANG_HALO_DIGEST_BYTES {{{expected_digest_bytes}}}", c_text)
                self.assertIn(f'#define NOVA_LANG_BUILD_ID "{ASYMMETRIC_BUILD_ID}"', c_text)

                # Verify all 17 status codes exist in both C99 macros and C# enum.
                for name, code in self.abi_data["statusCodes"].items():
                    macro_name = "NOVA_LANG_" + re.sub(r"(?<!^)([A-Z])", r"_\1", name).upper()
                    self.assertIn(f"#define {macro_name} {code}u", c_text)
                    self.assertIn(f"    {name} = {code},", cs_text)

                # Verify all 11 records and all Api/Game function declarations appear in both outputs.
                for kind in self.abi_data["records"]:
                    self.assertIn(f"typedef struct NovaLang{kind} {{", c_text)
                    self.assertIn(f"typedef struct NovaLang{kind}Alignment {{ uint8_t pad; NovaLang{kind} value; }} NovaLang{kind}Alignment;", c_text)
                    self.assertIn(f"[StructLayout(LayoutKind.Sequential)]\npublic unsafe struct NovaLang{kind}", cs_text)
                for fn_name in self.abi_data["functions"]["Api"]:
                    self.assertIn(f"table->{fn_name} == null", cs_text)
                    c_fn_type = "NovaLang" + fn_name[0].upper() + fn_name[1:] + "Fn"
                    self.assertIn(f"*{c_fn_type})", c_text)
                for fn_name in self.abi_data["functions"]["Game"]:
                    c_fn_type = "NovaLang" + fn_name[0].upper() + fn_name[1:] + "Fn"
                    self.assertIn(f"*{c_fn_type})", c_text)

                # Verify 1-to-1 layout word count and literal identity words between C99 and C#.
                c_words = _extract_c_layout_words(c_text)
                cs_words = _extract_cs_layout_words(cs_text)
                self.assertEqual(len(c_words), len(cs_words))
                self.assertIn(f"#define NOVA_LANG_WORD_COUNT {len(c_words)}u", c_text)
                self.assertIn(f"    public const uint WordCount = {len(cs_words)}u;", cs_text)

                # Header words: [version, wordCount, ptrSize, endian, callConv, runtimeVer, haloVer, sigLo, sigHi]
                sig = int(desc["signature"], 16)
                expected_sig = [f"0x{sig & 0xffffffff:08x}u", f"0x{sig >> 32:08x}u"]
                self.assertEqual(c_words[4:9], ["1u", "2u", "1u", *expected_sig])
                self.assertEqual(cs_words[4:9], ["1u", "2u", "1u", *expected_sig])

                # Digest words: haloDigest (8) + abiDigest (8) + buildId (8) = indices 9..32
                expected_digests = (
                    _le_words_hex(desc_digest)
                    + _le_words_hex(self.abi_digest)
                    + _le_words_hex(ASYMMETRIC_BUILD_ID)
                )
                self.assertEqual(c_words[9:33], expected_digests)
                self.assertEqual(cs_words[9:33], expected_digests)

                # Status words: 17 entries at indices 33..49
                expected_c_status = [
                    "NOVA_LANG_" + re.sub(r"(?<!^)([A-Z])", r"_\1", n).upper()
                    for n in self.abi_data["statusCodes"]
                ]
                expected_cs_status = [f"(uint)NovaLangStatus.{n}" for n in self.abi_data["statusCodes"]]
                self.assertEqual(c_words[33:50], expected_c_status)
                self.assertEqual(cs_words[33:50], expected_cs_status)

                # Remaining words: 2 (sizeof + align) + 2 per member across all records
                expected_record_words = 0
                for kind, fields in self.abi_data["records"].items():
                    member_count = len(fields) + len(self.abi_data["functions"].get(kind, {}))
                    expected_record_words += 2 + 2 * member_count
                self.assertEqual(len(c_words) - 50, expected_record_words)
                self.assertEqual(len(cs_words) - 50, expected_record_words)

    def test_real_library_metadata_integration_across_all_platforms(self):
        """Feed real library_metadata.py output for windows/web/android/ios into sdk/csharp/generate.py."""
        self.assertTrue(METADATA_GENERATOR.is_file(), f"missing {METADATA_GENERATOR}")
        self.assertTrue(REGISTRATION_GENERATOR.is_file(), f"missing {REGISTRATION_GENERATOR}")
        for platform in PLATFORMS:
            with self.subTest(platform=platform):
                meta_out = self.work / f"meta_{platform}"
                meta_proc = subprocess.run(
                    [
                        sys.executable,
                        "-B",
                        str(METADATA_GENERATOR),
                        "--project",
                        str(METADATA_FIXTURES / "halo.json"),
                        "--history",
                        str(METADATA_FIXTURES / "history.json"),
                        "--references",
                        str(METADATA_FIXTURES / "references.json"),
                        "--registration",
                        str(REGISTRATION_GENERATOR),
                        "--platform",
                        platform,
                        "--out",
                        str(meta_out),
                    ],
                    capture_output=True,
                    text=True,
                    check=False,
                )
                self.assertEqual(meta_proc.returncode, 0, meta_proc.stderr)
                meta_manifest = json.loads((meta_out / "manifest.json").read_text(encoding="utf-8"))
                desc_path = meta_out / "description.json"
                desc_digest = meta_manifest["digest"]

                lang_out_1 = self.work / f"lang_{platform}_1"
                lang_out_2 = self.work / f"lang_{platform}_2"
                p1 = self.run_cli(description=desc_path, digest=desc_digest, platform=platform, out=lang_out_1)
                p2 = self.run_cli(description=desc_path, digest=desc_digest, platform=platform, out=lang_out_2)
                self.assertEqual(p1.returncode, 0, p1.stderr)
                self.assertEqual(p2.returncode, 0, p2.stderr)
                files_1 = self.read_outputs(lang_out_1)
                files_2 = self.read_outputs(lang_out_2)
                self.assertEqual(files_1, files_2)

                manifest = json.loads(files_1["manifest.json"].decode("utf-8"))
                self.assertEqual(manifest["platform"], platform)
                self.assertEqual(manifest["haloDigest"], desc_digest)
                self.assertEqual(manifest["haloSignature"], meta_manifest["signature"])
                self.assertEqual(manifest["buildId"], VALID_BUILD_ID)


class TestProjectTypes(GeneratorTestCase):
    def metadata(self, standalone):
        project = json.loads((METADATA_FIXTURES / "halo.json").read_text(encoding="utf-8"))
        extra = deepcopy(project["types"][0])
        extra.update(name="Marker", provider="Markers", guid="1001002003004005", retired=[8])
        extra.pop("example")
        extra["fields"][0].update(name="icon", aliases=["image"])
        extra["fields"][1].update(name="scale", range=[-2, 4], default=1.25, setter="setScale")
        extra["methods"][3]["name"] = "setScale"
        extra["fields"].append(dict(id=2**64 - 1, name="event", type="uint32", required=False, default=7,
                                    direction="inout", unit="ticks", permissions=["create", "read"]))
        project["definitions"].append(dict(name="Markers", public=["RuntimeCore"]))
        if standalone:
            project.update(types=[extra], modules=["Markers"], version=3)
        else:
            project["types"].append(extra)
            project["modules"].append("Markers")
        path, _ = self.write_description(project, "project.json")
        history, _ = self.write_description({"types": []}, "history.json")
        references, _ = self.write_description([], "refs.json")
        out = self.work / "metadata"
        result = subprocess.run([sys.executable, "-B", METADATA_GENERATOR, "--project", path, "--history", history,
                                 "--references", references, "--registration", REGISTRATION_GENERATOR,
                                 "--platform", "windows", "--out", out], capture_output=True, text=True)
        self.assertEqual(result.returncode, 0, result.stderr)
        return out / "description.json", json.loads((out / "manifest.json").read_text(encoding="utf-8"))["digest"]

    def test_second_type_precedes_halo_and_is_bound_to_signature(self):
        path, digest = self.metadata(False)
        out = self.work / "out"
        self.run_direct(description=path, digest=digest, platform="windows", out=out)
        files = self.read_outputs(out)
        manifest = json.loads(files["manifest.json"])
        self.assertEqual([t["name"] for t in manifest["types"]], ["Marker", "Halo"])
        self.assertEqual(manifest["typeGuid"], "a001002003004005")
        self.assertEqual(manifest["descriptionDigest"], digest)
        self.assertIn(b"public struct MarkerDefinition", files["Nova.Language.g.cs"])
        self.assertIn(b" haloCreate;", files["Nova.Language.g.cs"])
        self.assertNotIn(b"submittedCount", files["manifest.json"])
        data = json.loads(path.read_bytes())
        for label, mutate, message in (
            ("record", lambda t: t["records"]["Definition"].update(size=128), "signature mismatch"),
            ("field", lambda t: t["fields"][1].update(name="different"), "layout mismatch"),
            ("alias", lambda t: t["fields"][0].update(aliases=["scale"]), "duplicate field name or alias"),
            ("id", lambda t: t["fields"][1].update(id=1, stableId="1"), "duplicate fields ID"),
            ("private", lambda t: t["fields"][0].update(development=True), "private project field"),
            ("provider", lambda t: t.update(provider="Absent"), "missing game provider"),
            ("retired", lambda t: t.update(retiredIds=["1"]), "retired"),
            ("permission", lambda t: t["fields"][0]["permissions"].append("update"), "permissions"),
            ("setter", lambda t: t["fields"][1].update(setter="create"), "invalid project setter"),
            ("name", lambda t: t.update(name="Bad{}"), "invalid project identifier"),
            ("uint", lambda t: t["fields"][2].update(default=2**32), "invalid uint32 default"),
            ("range", lambda t: t["fields"][1].update(range=[0, 1]), "invalid project float default"),
        ):
            with self.subTest(label=label):
                broken = deepcopy(data)
                mutate(broken["types"][0])
                bad_path, bad_digest = self.write_description(broken)
                self.assert_direct_fails(message, description=bad_path, digest=bad_digest,
                                         platform="windows", out=self.work / label)

    def test_types_only_compiles_without_halo_and_preserves_failed_writes(self):
        path, digest = self.metadata(True)
        out = self.work / "app"
        # A relocated copy needs only the two files delivered alongside the SDK.
        for src in (GENERATOR_PATH, ABI_PATH):
            shutil.copyfile(src, self.work / src.name)
        proc = subprocess.run([sys.executable, "-I", "-B", self.work / "generate.py", "--types-only",
                               "--description", path, "--digest", digest, "--platform", "windows",
                               "--build-id", VALID_BUILD_ID, "--out", out], capture_output=True, text=True)
        self.assertEqual(proc.returncode, 0, proc.stderr)
        self.assertEqual({p.name for p in out.iterdir()}, {"Nova.Project.g.cs", "project-manifest.json"})
        manifest = json.loads((out / "project-manifest.json").read_bytes())
        self.assertEqual(manifest["descriptionVersion"], 3)
        self.assertEqual(manifest["descriptionDigest"], digest)
        source = (out / "Nova.Project.g.cs").read_text(encoding="utf-8")
        for forbidden in ("Halo", "TrySetIcon", "TrySetEvent", "SubmittedCount"):
            self.assertNotIn(forbidden, source)
        dotnet = shutil.which("dotnet")
        if not dotnet:
            self.skipTest("dotnet SDK required for managed execution")
        env = dict(os.environ, DOTNET_CLI_HOME=str(self.work / "home"), DOTNET_CLI_TELEMETRY_OPTOUT="1",
                   DOTNET_NOLOGO="1", DOTNET_CLI_WORKLOAD_UPDATE_NOTIFY_DISABLE="true",
                   DOTNET_GENERATE_ASPNET_CERTIFICATE="false")
        version = subprocess.check_output([dotnet, "--version"], cwd=out, text=True, env=env).split(".")[0]
        (out / "NuGet.Config").write_text("<configuration><packageSources><clear/></packageSources></configuration>",
                                         encoding="utf-8")
        (out / "Test.csproj").write_text(f"""<Project Sdk="Microsoft.NET.Sdk"><PropertyGroup>
<TargetFramework>net{int(version)}.0</TargetFramework><OutputType>Exe</OutputType>
<TreatWarningsAsErrors>true</TreatWarningsAsErrors></PropertyGroup></Project>""", encoding="utf-8")
        (out / "Program.cs").write_text("""
using static Nova.Language.ProjectTypes;
MarkerDefinition marker = default;
if (marker.IsCreated || marker.TrySetScale(0)) return 1;
if (!MarkerDefinition.TryCreate(ref marker, out var bad, new Texture(1)) || bad != 0) return 2;
if (!marker.IsCreated || marker.FieldIcon.LocalId != null || marker.FieldScale != 1.25f ||
    marker.FieldEvent != 7 || MarkerDefinition.IdEvent != ulong.MaxValue) return 3;
if (!marker.TrySetScale(-2) || marker.TrySetScale(4.01f) || marker.TrySetScale(float.NaN)) return 4;
if (MarkerDefinition.TryCreate(ref marker, out bad, new Texture(0)) || bad != MarkerDefinition.IdIcon) return 5;
if (MarkerDefinition.TryCreate(ref marker, out bad, new Texture(2), float.PositiveInfinity) ||
    bad != MarkerDefinition.IdScale || marker.FieldScale != -2 || marker.FieldIcon.Guid != 1) return 6;
if (!MarkerDefinition.TryCreate(ref marker, out bad, new Texture(3, 0), 4, uint.MaxValue) ||
    marker.FieldIcon.LocalId != 0 || marker.FieldEvent != uint.MaxValue) return 7;
return 0;
""", encoding="utf-8")
        result = subprocess.run([dotnet, "run", "--configuration", "Release"], cwd=out, capture_output=True,
                                text=True, env=env)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)


class TestRetiredFieldIdRejection(GeneratorTestCase):
    """Verify retired field ID validation and active/retired collision rejection."""

    def test_rejects_missing_required_retired_id_4(self):
        for platform in PLATFORMS:
            for retired in ([], ["5"], ["5", "6"]):
                with self.subTest(platform=platform, retired=retired):
                    desc = _make_halo_description(platform=platform)
                    desc["types"][0]["retiredIds"] = retired
                    path, digest = self.write_description(desc, f"retired_missing_{platform}_{len(retired)}.json")
                    self.assert_direct_fails(
                        "invalid retirement history",
                        description=path,
                        digest=digest,
                        platform=platform,
                        out=self.work / f"out_missing_{platform}_{len(retired)}",
                    )

    def test_rejects_duplicate_retired_ids(self):
        for retired in (["4", "4"], ["4", "9", "9"], ["9", "4", "9"]):
            with self.subTest(retired=retired):
                desc = _make_halo_description("android")
                desc["types"][0]["retiredIds"] = retired
                path, digest = self.write_description(desc, f"retired_dup_{'_'.join(retired)}.json")
                self.assert_cli_fails(
                    "invalid retirement history",
                    description=path,
                    digest=digest,
                    platform="android",
                    out=self.work / f"out_dup_{'_'.join(retired)}",
                )

    def test_rejects_active_field_id_in_retired_ids(self):
        cases = (
            (["1", "4"], "retired or private field texture"),
            (["2", "4"], "retired or private field opacity"),
            (["1", "2", "4"], "retired or private field texture"),
        )
        for platform in PLATFORMS:
            for retired, expected in cases:
                with self.subTest(platform=platform, retired=retired):
                    desc = _make_halo_description(platform=platform)
                    desc["types"][0]["retiredIds"] = retired
                    tag = f"{platform}_{'_'.join(retired)}"
                    path, digest = self.write_description(desc, f"retired_active_{tag}.json")
                    self.assert_direct_fails(
                        expected,
                        description=path,
                        digest=digest,
                        platform=platform,
                        out=self.work / f"out_active_{tag}",
                    )

    def test_rejects_malformed_or_overflow_retired_ids(self):
        bad_values = [
            "0",
            "-1",
            "-4",
            "04",
            "005",
            "",
            " ",
            "4 ",
            "abc",
            "0x10",
            str(2**64),
            str(2**64 + 1),
        ]
        for idx, bad in enumerate(bad_values):
            with self.subTest(bad=bad):
                desc = _make_halo_description("ios")
                desc["types"][0]["retiredIds"] = ["4", bad]
                path, digest = self.write_description(desc, f"retired_bad_{idx}.json")
                self.assert_direct_fails(
                    "invalid retired field ID",
                    description=path,
                    digest=digest,
                    platform="ios",
                    out=self.work / f"out_bad_{idx}",
                )

        # Non-string integer in retiredIds fails CLI cleanly (not an unhandled exception).
        desc = _make_halo_description("windows")
        desc["types"][0]["retiredIds"] = ["4", 5]
        path, digest = self.write_description(desc, "retired_non_str.json")
        proc = self.run_cli(description=path, digest=digest, platform="windows", out=self.work / "out_non_str")
        self.assertEqual(proc.returncode, 1)
        self.assertIn("language generation failed:", proc.stderr)
        self.assertFalse((self.work / "out_non_str").exists())

    def test_accepts_max_uint64_retired_id_boundary(self):
        desc = _make_halo_description("ios")
        desc["types"][0]["retiredIds"] = ["4", str(2**64 - 1)]
        path, digest = self.write_description(desc, "retired_max_u64.json")
        out = self.work / "out_max_u64"
        self.run_direct(description=path, digest=digest, platform="ios", out=out)
        manifest = json.loads(self.read_outputs(out)["manifest.json"].decode("utf-8"))
        self.assertEqual(manifest["platform"], "ios")

    def test_rejects_development_field_and_stable_id_mismatch(self):
        desc_dev = _make_halo_description("windows")
        desc_dev["types"][0]["fields"][1]["development"] = True
        path_dev, digest_dev = self.write_description(desc_dev, "dev_field.json")
        self.assert_direct_fails(
            "retired or private field opacity",
            description=path_dev,
            digest=digest_dev,
            platform="windows",
            out=self.work / "out_dev_field",
        )

        desc_id = _make_halo_description("web")
        desc_id["types"][0]["fields"][0]["id"] = 99
        path_id, digest_id = self.write_description(desc_id, "stable_id_mismatch.json")
        self.assert_direct_fails(
            "retired or private field texture",
            description=path_id,
            digest=digest_id,
            platform="web",
            out=self.work / "out_stable_id_mismatch",
        )


class TestDuplicateJsonKeyRejection(GeneratorTestCase):
    """Verify duplicate JSON keys are rejected at any nesting level in description and ABI inputs."""

    def test_rejects_duplicate_top_level_key_in_description(self):
        for platform in PLATFORMS:
            with self.subTest(platform=platform):
                base = json.dumps(_make_halo_description(platform=platform), indent=2)
                # Inject a duplicate "platform" key at top level with matching raw SHA-256 digest.
                target = f'"platform": "{platform}",'
                self.assertIn(target, base)
                tampered = base.replace(target, f'{target}\n  "platform": "{platform}",', 1)
                path, digest = self.write_json_bytes(f"dup_top_{platform}.json", tampered.encode("utf-8"))
                self.assert_cli_fails(
                    "duplicate key 'platform'",
                    description=path,
                    digest=digest,
                    platform=platform,
                    out=self.work / f"out_dup_top_{platform}",
                )

    def test_rejects_duplicate_nested_key_in_description(self):
        base = json.dumps(_make_halo_description("android"), indent=2)
        cases = (
            ("field_default", '"default": 1.0,', '"default": 1.0,\n          "default": 1.0,', "duplicate key 'default'"),
            ("status_ok", '"Ok": 0,', '"Ok": 0,\n    "Ok": 0,', "duplicate key 'Ok'"),
            ("retired_ids", '"retiredIds": [', '"retiredIds": ["4"],\n      "retiredIds": [', "duplicate key 'retiredIds'"),
        )
        for label, needle, replacement, expected in cases:
            with self.subTest(label=label):
                self.assertIn(needle, base)
                tampered = base.replace(needle, replacement, 1)
                path, digest = self.write_json_bytes(f"dup_nested_{label}.json", tampered.encode("utf-8"))
                self.assert_direct_fails(
                    expected,
                    description=path,
                    digest=digest,
                    platform="android",
                    out=self.work / f"out_dup_nested_{label}",
                )

    def test_rejects_duplicate_keys_in_abi_json(self):
        desc_path, desc_digest = self.write_description(_make_halo_description("windows"), "dup_abi_desc.json")
        abi_text = self.abi_bytes.decode("utf-8")
        cases = (
            ("top_level", '"abiVersion": 1,', '"abiVersion": 1,\n  "abiVersion": 1,', "duplicate key 'abiVersion'"),
            ("status_codes", '"Ok": 0,', '"Ok": 0, "Ok": 0,', "duplicate key 'Ok'"),
            ("record_field", '"id": "u32",', '"id": "u32", "id": "u32",', "duplicate key 'id'"),
            ("function_entry", '"requestStop": ["u32", "const Scope*"]', '"requestStop": ["u32", "const Scope*"], "requestStop": ["u32", "const Scope*"]', "duplicate key 'requestStop'"),
        )
        for label, needle, replacement, expected in cases:
            with self.subTest(label=label):
                self.assertIn(needle, abi_text)
                tampered = abi_text.replace(needle, replacement, 1)
                abi_path, _ = self.write_json_bytes(f"dup_abi_{label}.json", tampered.encode("utf-8"))
                self.assert_cli_fails(
                    expected,
                    abi=abi_path,
                    description=desc_path,
                    digest=desc_digest,
                    platform="windows",
                    out=self.work / f"out_dup_abi_{label}",
                )


class TestInvalidFloatBoundsRejection(GeneratorTestCase):
    """Verify invalid float range/default bounds, bool coercion traps, and non-finite JSON constants are rejected."""

    def test_rejects_out_of_bounds_and_malformed_opacity_range(self):
        bad_ranges = [
            [-0.1, 1.0],
            [-1.0, 1.0],
            [0.0, 1.0001],
            [0.0, 2.0],
            [0.1, 1.0],
            [0.0, 0.9],
            [1.0, 0.0],
            [0.0, 0.0],
            [1.0, 1.0],
            [0.0],
            [0.0, 0.5, 1.0],
            [],
            ["0.0", "1.0"],
        ]
        for idx, bad_range in enumerate(bad_ranges):
            platform = PLATFORMS[idx % len(PLATFORMS)]
            with self.subTest(platform=platform, bad_range=bad_range):
                desc = _make_halo_description(platform=platform)
                desc["types"][0]["fields"][1]["range"] = bad_range
                path, digest = self.write_description(desc, f"bad_range_{idx}.json")
                self.assert_direct_fails(
                    "unsupported field semantics",
                    description=path,
                    digest=digest,
                    platform=platform,
                    out=self.work / f"out_bad_range_{idx}",
                )

    def test_rejects_out_of_bounds_opacity_default(self):
        bad_defaults = [-0.01, -1.0, 0.0, 0.5, 0.999, 1.001, 2.0, "1.0", None]
        for idx, bad_default in enumerate(bad_defaults):
            platform = PLATFORMS[idx % len(PLATFORMS)]
            with self.subTest(platform=platform, bad_default=bad_default):
                desc = _make_halo_description(platform=platform)
                desc["types"][0]["fields"][1]["default"] = bad_default
                path, digest = self.write_description(desc, f"bad_default_{idx}.json")
                self.assert_direct_fails(
                    "unsupported field semantics",
                    description=path,
                    digest=digest,
                    platform=platform,
                    out=self.work / f"out_bad_default_{idx}",
                )

    def test_rejects_boolean_masquerading_as_numeric_bounds(self):
        cases = (
            ("range_bools", {"range": [False, True]}),
            ("range_low_bool", {"range": [False, 1.0]}),
            ("range_high_bool", {"range": [0.0, True]}),
            ("default_bool", {"default": True}),
        )
        for label, patch in cases:
            with self.subTest(label=label):
                desc = _make_halo_description("web")
                desc["types"][0]["fields"][1].update(patch)
                path, digest = self.write_description(desc, f"bool_bound_{label}.json")
                self.assert_cli_fails(
                    "unsupported field semantics",
                    description=path,
                    digest=digest,
                    platform="web",
                    out=self.work / f"out_bool_bound_{label}",
                )

    def test_rejects_non_finite_flag_false(self):
        for platform in PLATFORMS:
            with self.subTest(platform=platform):
                desc = _make_halo_description(platform=platform)
                desc["types"][0]["fields"][1]["finite"] = False
                path, digest = self.write_description(desc, f"finite_false_{platform}.json")
                self.assert_direct_fails(
                    "unsupported field semantics",
                    description=path,
                    digest=digest,
                    platform=platform,
                    out=self.work / f"out_finite_false_{platform}",
                )

    def test_rejects_non_finite_json_constants(self):
        base = json.dumps(_make_halo_description("ios"), indent=2)
        for constant in ("NaN", "Infinity", "-Infinity"):
            with self.subTest(location="range", constant=constant):
                tampered, count = re.subn(
                    r'"range": \[\s*0\.0,\s*1\.0\s*\]',
                    f'"range": [0.0, {constant}]',
                    base,
                    count=1,
                )
                self.assertEqual(count, 1)
                path, digest = self.write_json_bytes(f"const_range_{constant}.json", tampered.encode("utf-8"))
                self.assert_cli_fails(
                    f"invalid number {constant}",
                    description=path,
                    digest=digest,
                    platform="ios",
                    out=self.work / f"out_const_range_{constant}",
                )
            with self.subTest(location="default", constant=constant):
                tampered = base.replace('"default": 1.0,', f'"default": {constant},', 1)
                self.assertNotEqual(tampered, base)
                path, digest = self.write_json_bytes(f"const_default_{constant}.json", tampered.encode("utf-8"))
                self.assert_direct_fails(
                    f"invalid number {constant}",
                    description=path,
                    digest=digest,
                    platform="ios",
                    out=self.work / f"out_const_default_{constant}",
                )

        # Also reject non-finite JSON constant in abi.json.
        desc_path, desc_digest = self.write_description(_make_halo_description("windows"), "const_abi_desc.json")
        abi_bad = self.abi_bytes.decode("utf-8").replace('"abiVersion": 1,', '"abiVersion": NaN,', 1)
        abi_path, _ = self.write_json_bytes("const_abi_nan.json", abi_bad.encode("utf-8"))
        self.assert_direct_fails(
            "invalid number NaN",
            abi=abi_path,
            description=desc_path,
            digest=desc_digest,
            platform="windows",
            out=self.work / "out_const_abi_nan",
        )

    def test_accepts_int_and_float_canonical_bounds(self):
        for label, bounds, default in (
            ("ints", [0, 1], 1),
            ("floats", [0.0, 1.0], 1.0),
            ("mixed", [0, 1.0], 1),
        ):
            with self.subTest(label=label):
                desc = _make_halo_description("android")
                desc["types"][0]["fields"][1]["range"] = bounds
                desc["types"][0]["fields"][1]["default"] = default
                path, digest = self.write_description(desc, f"valid_bounds_{label}.json")
                out = self.work / f"out_valid_bounds_{label}"
                self.run_direct(description=path, digest=digest, platform="android", out=out)
                self.read_outputs(out)


class TestPlatformMismatchRejection(GeneratorTestCase):
    """Verify strict platform matching across the full windows/web/android/ios matrix."""

    def test_rejects_all_cross_platform_mismatches(self):
        for desc_platform in PLATFORMS:
            desc = _make_halo_description(platform=desc_platform)
            desc_path, desc_digest = self.write_description(desc, f"mismatch/desc_{desc_platform}.json")
            for cli_platform in PLATFORMS:
                if cli_platform == desc_platform:
                    continue
                with self.subTest(desc_platform=desc_platform, cli_platform=cli_platform):
                    self.assert_cli_fails(
                        "target platform mismatch",
                        description=desc_path,
                        digest=desc_digest,
                        platform=cli_platform,
                        out=self.work / f"out_mismatch_{desc_platform}_vs_{cli_platform}",
                    )

    def test_rejects_case_mismatch_and_unknown_platform(self):
        cases = (
            ("windows", "Windows"),
            ("web", "WEB"),
            ("android", "Android"),
            ("ios", "iOS"),
            ("windows", "linux"),
            ("web", ""),
            ("android", "android "),
        )
        for desc_platform, cli_platform in cases:
            with self.subTest(desc_platform=desc_platform, cli_platform=cli_platform):
                desc = _make_halo_description(platform=desc_platform)
                path, digest = self.write_description(desc, f"case_{desc_platform}_{cli_platform.strip() or 'empty'}.json")
                self.assert_direct_fails(
                    "target platform mismatch",
                    description=path,
                    digest=digest,
                    platform=cli_platform,
                    out=self.work / f"out_case_{desc_platform}_{len(cli_platform)}",
                )


class TestManifestBuildIdPinning(GeneratorTestCase):
    """Verify buildId, digest, and signature pinning across manifest.json, language.h, and Nova.Language.g.cs."""

    def test_build_id_pinned_across_all_outputs_and_platforms(self):
        expected_build_words = _le_words_hex(ASYMMETRIC_BUILD_ID)
        # Verify little-endian word 0 explicitly: bytes 01 02 03 04 -> 0x04030201u.
        self.assertEqual(expected_build_words[0], "0x04030201u")
        self.assertEqual(expected_build_words[-1], "0x201f1e1du")

        for platform in PLATFORMS:
            with self.subTest(platform=platform):
                desc_path, desc_digest = self.write_description(_make_halo_description(platform), f"pin/{platform}.json")
                out = self.work / f"out_pin_{platform}"
                proc = self.run_cli(
                    description=desc_path,
                    digest=desc_digest,
                    platform=platform,
                    build_id=ASYMMETRIC_BUILD_ID,
                    out=out,
                )
                self.assertEqual(proc.returncode, 0, proc.stderr)
                files = self.read_outputs(out)

                manifest = json.loads(files["manifest.json"].decode("utf-8"))
                self.assertEqual(manifest["buildId"], ASYMMETRIC_BUILD_ID)
                self.assertEqual(manifest["abiDigest"], self.abi_digest)
                self.assertEqual(manifest["haloDigest"], desc_digest)

                c_text = files["include/nova/language.h"].decode("utf-8")
                cs_text = files["Nova.Language.g.cs"].decode("utf-8")
                self.assertIn(f'#define NOVA_LANG_BUILD_ID "{ASYMMETRIC_BUILD_ID}"', c_text)
                self.assertIn(f'    public const string BuildId = "{ASYMMETRIC_BUILD_ID}";', cs_text)

                c_words = _extract_c_layout_words(c_text)
                cs_words = _extract_cs_layout_words(cs_text)
                # buildId occupies layout word indices 25..32 (after 9 header + 8 haloDigest + 8 abiDigest).
                self.assertEqual(c_words[25:33], expected_build_words)
                self.assertEqual(cs_words[25:33], expected_build_words)

    def test_distinct_build_ids_only_change_build_id_pinning(self):
        desc_path, desc_digest = self.write_description(_make_halo_description("android"), "pin/diff_desc.json")
        out_a = self.work / "out_bid_a"
        out_b = self.work / "out_bid_b"
        self.run_direct(description=desc_path, digest=desc_digest, platform="android", build_id=VALID_BUILD_ID, out=out_a)
        self.run_direct(description=desc_path, digest=desc_digest, platform="android", build_id=ALT_BUILD_ID, out=out_b)
        files_a = self.read_outputs(out_a)
        files_b = self.read_outputs(out_b)

        man_a = json.loads(files_a["manifest.json"].decode("utf-8"))
        man_b = json.loads(files_b["manifest.json"].decode("utf-8"))
        self.assertNotEqual(man_a["buildId"], man_b["buildId"])
        man_a_copy, man_b_copy = dict(man_a), dict(man_b)
        man_a_copy.pop("buildId")
        man_b_copy.pop("buildId")
        self.assertEqual(man_a_copy, man_b_copy)

        c_words_a = _extract_c_layout_words(files_a["include/nova/language.h"].decode("utf-8"))
        c_words_b = _extract_c_layout_words(files_b["include/nova/language.h"].decode("utf-8"))
        cs_words_a = _extract_cs_layout_words(files_a["Nova.Language.g.cs"].decode("utf-8"))
        cs_words_b = _extract_cs_layout_words(files_b["Nova.Language.g.cs"].decode("utf-8"))

        self.assertEqual(c_words_a[:25], c_words_b[:25])
        self.assertEqual(c_words_a[33:], c_words_b[33:])
        self.assertNotEqual(c_words_a[25:33], c_words_b[25:33])
        self.assertEqual(cs_words_a[:25], cs_words_b[:25])
        self.assertEqual(cs_words_a[33:], cs_words_b[33:])
        self.assertNotEqual(cs_words_a[25:33], cs_words_b[25:33])

    def test_rejects_invalid_build_ids(self):
        desc_path, desc_digest = self.write_description(_make_halo_description("windows"), "pin/invalid_bid_desc.json")
        bad_build_ids = [
            "",
            "0" * 63,
            "0" * 65,
            "A" * 64,
            VALID_BUILD_ID[:-1] + "F",
            "g" * 64,
            "01234567-89ab-cdef-0123-456789abcdef0123456789abcdef0123456789ab"[:64],
            VALID_BUILD_ID + "\n",
            " " + VALID_BUILD_ID[:-1],
        ]
        for idx, bad_id in enumerate(bad_build_ids):
            with self.subTest(idx=idx, bad_id=bad_id):
                self.assert_cli_fails(
                    "invalid build ID",
                    description=desc_path,
                    digest=desc_digest,
                    platform="windows",
                    build_id=bad_id,
                    out=self.work / f"out_bad_bid_{idx}",
                )

    def test_digest_and_signature_pinning_rejection(self):
        desc = _make_halo_description("web")
        desc_path, desc_digest = self.write_description(desc, "pin/digest_base.json")

        # 1. Wrong digest (flipped last nibble) and uppercase digest.
        flipped = desc_digest[:-1] + format(int(desc_digest[-1], 16) ^ 1, "x")
        for label, bad_digest in (("flipped", flipped), ("uppercase", desc_digest.upper()), ("empty", "")):
            with self.subTest(digest_case=label):
                self.assert_cli_fails(
                    "Halo digest mismatch",
                    description=desc_path,
                    digest=bad_digest,
                    platform="web",
                    out=self.work / f"out_bad_digest_{label}",
                )

        # 2. Mutated record layout with stale signature fails signature check even with matching file digest.
        tampered = deepcopy(desc)
        tampered["types"][0]["records"]["Definition"]["size"] = 40
        tampered_path, tampered_digest = self.write_description(tampered, "pin/tampered_layout.json")
        self.assert_cli_fails(
            "Halo layout or signature mismatch",
            description=tampered_path,
            digest=tampered_digest,
            platform="web",
            out=self.work / "out_tampered_layout",
        )

        # 3. Malformed signature format (uppercase / wrong length).
        for label, bad_sig in (("uppercase", desc["signature"].upper()), ("short", desc["signature"][:-1])):
            with self.subTest(sig_case=label):
                bad_desc = deepcopy(desc)
                bad_desc["signature"] = bad_sig
                bad_path, bad_digest = self.write_description(bad_desc, f"pin/bad_sig_{label}.json")
                self.assert_direct_fails(
                    "invalid Halo signature",
                    description=bad_path,
                    digest=bad_digest,
                    platform="web",
                    out=self.work / f"out_bad_sig_{label}",
                )


class TestContractAndAbiValidation(GeneratorTestCase):
    """Verify additional schema, Halo API, and ABI structural guards."""

    def test_rejects_unsupported_halo_versions_and_booleans(self):
        for field in ("schema", "generator", "version"):
            for bad_value in (0, 2, True, "1"):
                with self.subTest(field=field, bad_value=bad_value):
                    desc = _make_halo_description("windows")
                    desc[field] = bad_value
                    path, digest = self.write_description(desc, f"ver_{field}_{bad_value}.json")
                    self.assert_direct_fails(
                        f"unsupported Halo {field}",
                        description=path,
                        digest=digest,
                        platform="windows",
                        out=self.work / f"out_ver_{field}_{bad_value}",
                    )

    def test_rejects_invalid_halo_identity_and_methods(self):
        # Missing game provider.
        desc = _make_halo_description("ios")
        desc["targets"]["game"] = ["RuntimeCore"]
        path, digest = self.write_description(desc, "no_glow.json")
        self.assert_direct_fails(
            "missing game provider",
            description=path,
            digest=digest,
            platform="ios",
            out=self.work / "out_no_glow",
        )

        # Wrong public type GUID.
        desc = _make_halo_description("ios")
        desc["types"][0]["guid"] = "b001002003004005"
        desc["signature"] = _canonical_signature(desc)
        path, digest = self.write_description(desc, "wrong_guid.json")
        self.assert_direct_fails(
            "wrong public type",
            description=path,
            digest=digest,
            platform="ios",
            out=self.work / "out_wrong_guid",
        )

        # Method missing noexcept=True.
        desc = _make_halo_description("android")
        desc["types"][0]["methods"][0]["noexcept"] = False
        desc["signature"] = _canonical_signature(desc)
        path, digest = self.write_description(desc, "bad_noexcept.json")
        self.assert_direct_fails(
            "unsupported signature for open",
            description=path,
            digest=digest,
            platform="android",
            out=self.work / "out_bad_noexcept",
        )

    def test_rejects_invalid_abi_definitions(self):
        desc_path, desc_digest = self.write_description(_make_halo_description("windows"), "abi_val_desc.json")

        def make_case(mutator):
            obj = deepcopy(self.abi_data)
            mutator(obj)
            return obj

        cases = (
            ("bad_call_conv", make_case(lambda a: a.update(callConvention="stdcall")), "unsupported transport version or calling convention"),
            ("bad_abi_ver", make_case(lambda a: a.update(abiVersion=2)), "unsupported transport version or calling convention"),
            ("stale_runtime", make_case(lambda a: a.update(runtimeVersion=1)), "unsupported transport version or calling convention"),
            ("bad_status_bool", make_case(lambda a: a["statusCodes"].update(Incompatible=True)), "invalid status values"),
            ("bad_status_gap", make_case(lambda a: a["statusCodes"].update(InvalidUtf8=99)), "invalid status values"),
            ("bad_status_name", make_case(lambda a: a.update(statusCodes={"ok": 0, **{k: v for k, v in a["statusCodes"].items() if k != "Ok"}})), "invalid status name"),
            ("missing_game_table", make_case(lambda a: a["functions"].pop("Game")), "missing function table"),
            ("dup_record_fn", make_case(lambda a: a["records"]["Api"].update(batch="u32")), "duplicate Api field"),
            ("invalid_type_spec", make_case(lambda a: a["records"]["Scope"].update(id="const u32")), "invalid type const u32"),
            ("unknown_type_spec", make_case(lambda a: a["records"]["Scope"].update(id="i64")), "unknown type i64"),
        )
        for label, abi_obj, expected in cases:
            with self.subTest(label=label):
                abi_path, _ = self.write_abi(abi_obj, f"bad_abi_{label}.json")
                self.assert_cli_fails(
                    expected,
                    abi=abi_path,
                    description=desc_path,
                    digest=desc_digest,
                    platform="windows",
                    out=self.work / f"out_bad_abi_{label}",
                )


if __name__ == "__main__":
    unittest.main()
