"""C25 Formal SDK Packaging, Digest Verification, Tamper Detection & Upgrade-Check Tests."""
from __future__ import annotations

import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

sys.dont_write_bytecode = True

HERE = Path(__file__).resolve().parent
REPO_ROOT = HERE.parents[1]
if str(HERE) not in sys.path:
    sys.path.insert(0, str(HERE))

from nova_builder.crypto import ed25519_public_key  # noqa: E402
from nova_builder.sdk_pack import (  # noqa: E402
    DETERMINISTIC_FILE_MODE,
    DETERMINISTIC_MTIME_EPOCH,
    DETERMINISTIC_ZIP_DATE_TIME,
    SdkPackError,
    check_project_upgrade,
    create_deterministic_sdk_archive,
    negotiate_sdk_compatibility,
    pack_sdk,
    parse_semver,
    verify_sdk_archive,
    verify_sdk_package,
)

TEST_SEED_HEX = "9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60"
ALT_SEED_HEX = "4ccd089b28ff96da9db6c346ec114e0f5b8a319f35aba624da8cf6ed4fb8a6fb"


def _write_project(project_dir: Path, overrides: dict | None = None) -> Path:
    project_dir.mkdir(parents=True, exist_ok=True)
    cfg: dict = {
        "projectName": "ExternalConsumerDemo",
        "gameId": "com.external.demo",
        "sdkVersion": "0.1.0",
        "sdkChannel": "stable",
        "engineABI": 1,
        "schemaVersion": 1,
        "target": "web",
        "profile": "release-2d-web-static",
        "runtimeMode": "runtime-2d",
        "simulationMode": "script-driven",
        "entryScript": "scripts/main.das",
        "requiredProjectFiles": [
            "scripts/main.das",
            "ui/hud.rml",
            "ui/hud.rcss",
        ],
        "thirdPartyLicenses": [
            {"name": "nova_foundation", "license": "MIT (Godot Engine)", "origin": "in-repo"},
        ],
    }
    if overrides:
        for k, v in overrides.items():
            if v is None:
                cfg.pop(k, None)
            else:
                cfg[k] = v
    (project_dir / "nova.project.json").write_text(
        json.dumps(cfg, indent=2, sort_keys=True) + "\n", encoding="utf-8"
    )
    return project_dir


class SdkPackTests(unittest.TestCase):
    def setUp(self) -> None:
        self._tmp = tempfile.TemporaryDirectory(prefix="nova-sdk-pack-test-")
        self.addCleanup(self._tmp.cleanup)
        self.root = Path(self._tmp.name)

    def _run_cli(self, *args: str) -> subprocess.CompletedProcess[str]:
        env = dict(os.environ, PYTHONDONTWRITEBYTECODE="1", PYTHONPATH=str(HERE))
        return subprocess.run(
            [sys.executable, "-B", "-m", "nova_builder.sdk_pack", *args],
            cwd=str(REPO_ROOT),
            env=env,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            check=False,
        )

    def test_semver_parser_strict_edges(self) -> None:
        self.assertEqual(parse_semver("0.1.0"), (0, 1, 0))
        self.assertEqual(parse_semver("2.14.99"), (2, 14, 99))
        for bad in ("", "0.0.0", "01.2.3", "1.2", "1.2.3.4", "1.2.3-rc1", "v1.2.3", None, 123):
            self.assertIsNone(parse_semver(bad), f"expected invalid semver for {bad!r}")

    def test_out_of_tree_destination_enforced(self) -> None:
        in_tree = REPO_ROOT / "dist_forbidden_sdk"
        with self.assertRaises(SdkPackError) as ctx:
            pack_sdk(out_dir=in_tree, repo_root=REPO_ROOT)
        self.assertEqual(ctx.exception.code, "in_tree_destination_forbidden")
        self.assertFalse(in_tree.exists())

    def test_reproducible_sdk_staging_and_manifest_schema(self) -> None:
        sdk_a = self.root / "sdk_a"
        sdk_b = self.root / "sdk_b"
        res_a = pack_sdk(out_dir=sdk_a, repo_root=REPO_ROOT, sdk_version="0.1.0", channel="stable")
        res_b = pack_sdk(out_dir=sdk_b, repo_root=REPO_ROOT, sdk_version="0.1.0", channel="stable")

        self.assertTrue(res_a["ok"] and res_b["ok"])
        self.assertEqual(res_a["manifestSha256"], res_b["manifestSha256"])
        self.assertEqual(res_a["contentDigestSha256"], res_b["contentDigestSha256"])
        self.assertEqual(
            (sdk_a / "sdk_manifest.json").read_bytes(),
            (sdk_b / "sdk_manifest.json").read_bytes(),
        )

        manifest = json.loads((sdk_a / "sdk_manifest.json").read_text(encoding="utf-8"))
        self.assertEqual(manifest["sdkManifestSchemaVersion"], 1)
        self.assertEqual(manifest["product"], "NovaEngine-SDK")
        self.assertEqual(manifest["sdkVersion"], "0.1.0")
        self.assertEqual(manifest["channel"], "stable")
        self.assertRegex(manifest["engineGitCommit"], r"^([0-9a-f]{40}|unknown)$")
        self.assertEqual(manifest["cAbi"]["extensionAbiMajor"], 1)
        self.assertEqual(manifest["cAbi"]["engineAbiVersion"], 1)
        self.assertEqual(manifest["schemaVersions"]["psoPrewarmSchema"]["current"], 2)
        self.assertIn("upgrade-check", manifest["upgradeCheckCommand"])

        # Formal four platforms + retired OHOS wireId=5 preserved
        matrix = manifest["platformSupportMatrix"]
        for formal in ("web", "windows", "android", "ios"):
            self.assertEqual(matrix[formal]["tier"], "formal")
            self.assertEqual(matrix[formal]["status"], "supported")
        self.assertEqual(matrix["ohos"]["tier"], "retired")
        self.assertEqual(matrix["ohos"]["wireIdReserved"], 5)

        # Public headers, templates, builderTools present and verified
        for cat in ("publicHeaders", "templates", "builderTools"):
            self.assertGreater(manifest["checksums"][cat]["count"], 0)
        self.assertTrue((sdk_a / "include/packaging/packaging.hpp").is_file())
        self.assertTrue((sdk_a / "include/extension/nova_extension_api.h").is_file())
        self.assertTrue((sdk_a / "tools/project_builder/nova_builder/sdk_pack.py").is_file())
        self.assertEqual(list(sdk_a.rglob("__pycache__")), [])

        ver = verify_sdk_package(sdk_a / "sdk_manifest.json")
        self.assertTrue(ver["ok"], ver)
        self.assertEqual(ver["errors"], [])

    def test_signed_sdk_manifest_and_trusted_key_enforcement(self) -> None:
        key_file = self.root / "sdk_key.json"
        key_file.write_text(json.dumps({"keyId": 1, "seedHex": TEST_SEED_HEX}), encoding="utf-8")
        pub_hex = ed25519_public_key(bytes.fromhex(TEST_SEED_HEX)).hex()
        other_pub_hex = ed25519_public_key(bytes.fromhex(ALT_SEED_HEX)).hex()

        sdk_dir = self.root / "sdk_signed"
        res = pack_sdk(out_dir=sdk_dir, repo_root=REPO_ROOT, signing_key_path=key_file)
        self.assertTrue(res["signed"])

        ok_ver = verify_sdk_package(sdk_dir / "sdk_manifest.json", trusted_public_keys_hex=[pub_hex])
        self.assertTrue(ok_ver["ok"] and ok_ver["signatureVerified"] and ok_ver["signingKeyTrusted"])

        wrong_key = verify_sdk_package(sdk_dir / "sdk_manifest.json", trusted_public_keys_hex=[other_pub_hex])
        self.assertFalse(wrong_key["ok"])
        self.assertTrue(any("UNTRUSTED_SIGNING_KEY" in e for e in wrong_key["errors"]))

        # Tamper manifest field post-signing -> signature fails
        mpath = sdk_dir / "sdk_manifest.json"
        m = json.loads(mpath.read_text(encoding="utf-8"))
        m["sdkVersion"] = "0.1.9"
        mpath.write_text(json.dumps(m, indent=2, sort_keys=True) + "\n", encoding="utf-8")
        tampered_sig = verify_sdk_package(mpath, trusted_public_keys_hex=[pub_hex])
        self.assertFalse(tampered_sig["ok"])
        self.assertTrue(any("SIGNATURE_ERROR" in e for e in tampered_sig["errors"]))

    def test_tamper_detection_across_categories_and_injection(self) -> None:
        base_sdk = self.root / "sdk_base"
        pack_sdk(out_dir=base_sdk, repo_root=REPO_ROOT)

        def clone_sdk(name: str) -> Path:
            dst = self.root / name
            shutil.copytree(base_sdk, dst)
            return dst

        # 1. Tamper public header byte
        s1 = clone_sdk("tamper_header")
        hdr = s1 / "include/packaging/packaging.hpp"
        hdr.write_bytes(hdr.read_bytes() + b"\n// tampered\n")
        v1 = verify_sdk_package(s1 / "sdk_manifest.json")
        self.assertFalse(v1["ok"])
        self.assertTrue(any("DIGEST_MISMATCH" in e and "packaging.hpp" in e for e in v1["errors"]))

        # 2. Tamper template byte (same length -> pure SHA-256 mismatch)
        s2 = clone_sdk("tamper_template")
        tmpl = s2 / "templates/web/template.json"
        raw = bytearray(tmpl.read_bytes())
        raw[0] ^= 0x01
        tmpl.write_bytes(bytes(raw))
        v2 = verify_sdk_package(s2 / "sdk_manifest.json")
        self.assertFalse(v2["ok"])
        self.assertTrue(any("DIGEST_MISMATCH" in e and "templates/web/template.json" in e for e in v2["errors"]))

        # 3. Delete staged builder tool
        s3 = clone_sdk("delete_tool")
        (s3 / "tools/project_builder/nova_builder/sdk_pack.py").unlink()
        v3 = verify_sdk_package(s3 / "sdk_manifest.json")
        self.assertFalse(v3["ok"])
        self.assertTrue(any("MISSING_STAGED_FILE" in e for e in v3["errors"]))

        # 4. Inject undeclared extra file into staged include/
        s4 = clone_sdk("inject_file")
        (s4 / "include/packaging/injected_evil.hpp").write_text("// evil\n", encoding="utf-8")
        v4 = verify_sdk_package(s4 / "sdk_manifest.json")
        self.assertFalse(v4["ok"])
        self.assertTrue(any("UNDECLARED_STAGED_FILE" in e for e in v4["errors"]))

        # 5. Tamper contentDigestSha256
        s5 = clone_sdk("tamper_content_digest")
        mp = s5 / "sdk_manifest.json"
        m = json.loads(mp.read_text(encoding="utf-8"))
        m["contentDigestSha256"] = "00" * 32
        mp.write_text(json.dumps(m, indent=2, sort_keys=True) + "\n", encoding="utf-8")
        v5 = verify_sdk_package(mp)
        self.assertFalse(v5["ok"])
        self.assertTrue(any("CONTENT_DIGEST_MISMATCH" in e for e in v5["errors"]))

        # 6. Path traversal inside manifest entry
        s6 = clone_sdk("path_traversal")
        mp6 = s6 / "sdk_manifest.json"
        m6 = json.loads(mp6.read_text(encoding="utf-8"))
        m6["checksums"]["publicHeaders"]["files"][0]["path"] = "../escape.hpp"
        mp6.write_text(json.dumps(m6, indent=2, sort_keys=True) + "\n", encoding="utf-8")
        v6 = verify_sdk_package(mp6)
        self.assertFalse(v6["ok"])
        self.assertTrue(any("PATH_TRAVERSAL" in e for e in v6["errors"]))

    def test_upgrade_check_compatible_migration_breaking_and_channel(self) -> None:
        sdk_dir = self.root / "sdk_v12"
        pack_sdk(
            out_dir=sdk_dir,
            repo_root=REPO_ROOT,
            sdk_version="1.2.5",
            min_supported_engine_version="1.1.0",
            channel="stable",
        )
        mpath = sdk_dir / "sdk_manifest.json"

        # 1. Compatible (same major/minor, older patch)
        p_ok = _write_project(self.root / "proj_ok", {"sdkVersion": "1.2.1", "engineVersion": "1.2.0"})
        r_ok = check_project_upgrade(mpath, p_ok)
        self.assertTrue(r_ok["ok"], r_ok)
        self.assertEqual(r_ok["classification"], "Compatible")
        self.assertEqual(r_ok["breakingChanges"], [])
        self.assertEqual(r_ok["migrationSteps"], [])

        # 2. MigrationRequired: older minor SDK version + Android missing explicit backend + mislabeled license
        p_mig = _write_project(
            self.root / "proj_mig",
            {
                "sdkVersion": "1.1.0",
                "engineVersion": "1.1.0",
                "target": "android",
                "profile": "release-2d-mobile",
                "thirdPartyLicenses": [{"name": "nova_foundation", "license": "Apache-2.0"}],
            },
        )
        r_mig = check_project_upgrade(mpath, p_mig)
        self.assertFalse(r_mig["ok"])
        self.assertEqual(r_mig["classification"], "MigrationRequired")
        mig_codes = {step["code"] for step in r_mig["migrationSteps"]}
        self.assertIn("sdk_minor_upgrade_migration", mig_codes)
        self.assertIn("android_explicit_backend_required", mig_codes)
        self.assertIn("mislabeled_foundation_license", mig_codes)

        # 2b. MigrationRequired: missing simulationMode & unpinned sdkVersion under strict_pin
        p_unpinned = _write_project(
            self.root / "proj_unpinned",
            {"sdkVersion": None, "simulationMode": None},
        )
        r_unpinned = check_project_upgrade(mpath, p_unpinned, strict_pin=True)
        self.assertEqual(r_unpinned["classification"], "MigrationRequired")
        unpinned_codes = {step["code"] for step in r_unpinned["migrationSteps"]}
        self.assertIn("unpinned_sdk_version", unpinned_codes)
        self.assertIn("missing_simulation_mode", unpinned_codes)

        # 3. BreakingUpgrade: major mismatch + retired OHOS target + retired profile + animJson + shaderVariants + ABI mismatch
        p_break = _write_project(
            self.root / "proj_break",
            {
                "sdkVersion": "2.0.0",
                "engineABI": 2,
                "target": "ohos",
                "profile": "release-2d-minigame-static",
                "runtimeMode": "static",
                "simulationMode": "default-sandbox",
                "animJson": "anim/hero.json",
                "shaderVariants": [{"variantKey": "sprite_default"}],
                "hardwareCaptureSha256": "aa" * 32,
                "extraModules": ["animation_fixed"],
            },
        )
        r_break = check_project_upgrade(mpath, p_break)
        self.assertFalse(r_break["ok"])
        self.assertEqual(r_break["classification"], "BreakingUpgrade")
        brk_codes = {chg["code"] for chg in r_break["breakingChanges"]}
        for expected in (
            "sdk_major_version_mismatch",
            "abi_epoch_mismatch",
            "retired_target",
            "retired_profile",
            "retired_runtime_mode",
            "retired_simulation_mode",
            "retired_animation_field",
            "retired_module",
            "legacy_shader_variants",
            "deprecated_hardware_claim",
        ):
            self.assertIn(expected, brk_codes, f"missing breaking code {expected} in {brk_codes}")

        # 3b. BreakingUpgrade: consumer targets newer SDK than installed & unsupported Windows/Vulkan backend
        p_newer = _write_project(
            self.root / "proj_newer",
            {"sdkVersion": "1.3.0", "target": "windows", "profile": "release-2d-windows-static", "backend": "Vulkan"},
        )
        r_newer = check_project_upgrade(mpath, p_newer)
        self.assertEqual(r_newer["classification"], "BreakingUpgrade")
        newer_codes = {chg["code"] for chg in r_newer["breakingChanges"]}
        self.assertIn("consumer_newer_than_sdk", newer_codes)
        self.assertIn("unsupported_backend", newer_codes)

        # 4. UnsupportedChannel: preview or deprecated channel disallowed by stable policy
        for bad_ch in ("preview", "deprecated", "nightly-unknown"):
            p_ch = _write_project(
                self.root / f"proj_ch_{bad_ch}",
                {"sdkVersion": "1.2.5", "sdkChannel": bad_ch},
            )
            r_ch = check_project_upgrade(mpath, p_ch)
            self.assertFalse(r_ch["ok"])
            self.assertEqual(r_ch["classification"], "UnsupportedChannel")

    def test_negotiate_sdk_compatibility_helper_parity(self) -> None:
        base = dict(
            sdk_version="1.2.5",
            sdk_channel="stable",
            allowed_channels=("stable", "lts"),
            min_supported_engine_version="1.1.0",
            abi_epoch=2,
            schema_version=3,
            min_supported_schema_version=2,
            min_supported_runtime_version=4,
            consumer_sdk_version="1.2.1",
            consumer_channel="stable",
            consumer_engine_version="1.2.0",
            consumer_abi_epoch=2,
            consumer_schema_version=3,
            consumer_runtime_version=4,
        )
        self.assertEqual(negotiate_sdk_compatibility(**base)["classification"], "Compatible")
        self.assertEqual(
            negotiate_sdk_compatibility(**{**base, "consumer_sdk_version": "1.1.0"})["classification"],
            "MigrationRequired",
        )
        self.assertEqual(
            negotiate_sdk_compatibility(**{**base, "consumer_schema_version": 2})["classification"],
            "MigrationRequired",
        )
        self.assertEqual(
            negotiate_sdk_compatibility(**{**base, "consumer_abi_epoch": 1})["classification"],
            "BreakingUpgrade",
        )
        self.assertEqual(
            negotiate_sdk_compatibility(**{**base, "consumer_channel": "preview"})["classification"],
            "UnsupportedChannel",
        )

    def test_module_cli_end_to_end_and_zero_pycache(self) -> None:
        sdk_out = self.root / "cli_sdk"
        p_pack = self._run_cli("pack", "--out", str(sdk_out), "--sdk-version", "0.1.0", "--channel", "stable")
        self.assertEqual(p_pack.returncode, 0, p_pack.stderr)
        pack_json = json.loads(p_pack.stdout)
        self.assertTrue(pack_json["ok"])

        mpath = sdk_out / "sdk_manifest.json"
        p_verify = self._run_cli("verify", "--sdk-manifest", str(mpath))
        self.assertEqual(p_verify.returncode, 0, p_verify.stderr)
        self.assertTrue(json.loads(p_verify.stdout)["ok"])

        # Compatible project -> rc=0
        proj_ok = _write_project(self.root / "cli_proj_ok")
        p_up_ok = self._run_cli("upgrade-check", "--sdk-manifest", str(mpath), "--project", str(proj_ok))
        self.assertEqual(p_up_ok.returncode, 0, p_up_ok.stderr)
        self.assertEqual(json.loads(p_up_ok.stdout)["classification"], "Compatible")

        # MigrationRequired -> rc=3
        proj_mig = _write_project(self.root / "cli_proj_mig", {"simulationMode": None})
        p_up_mig = self._run_cli("upgrade-check", "--sdk-manifest", str(mpath), "--project", str(proj_mig))
        self.assertEqual(p_up_mig.returncode, 3, p_up_mig.stdout)
        self.assertEqual(json.loads(p_up_mig.stdout)["classification"], "MigrationRequired")

        # BreakingUpgrade -> rc=2
        proj_brk = _write_project(self.root / "cli_proj_brk", {"target": "ohos"})
        p_up_brk = self._run_cli("upgrade-check", "--sdk-manifest", str(mpath), "--project", str(proj_brk))
        self.assertEqual(p_up_brk.returncode, 2, p_up_brk.stdout)
        self.assertEqual(json.loads(p_up_brk.stdout)["classification"], "BreakingUpgrade")

        # In-tree destination -> rc=2
        p_bad_out = self._run_cli("pack", "--out", str(REPO_ROOT / "bad_intree_out"))
        self.assertEqual(p_bad_out.returncode, 2)
        self.assertEqual(json.loads(p_bad_out.stderr)["code"], "in_tree_destination_forbidden")

        # Ensure zero __pycache__ inside tools/project_builder
        self.assertEqual(list(HERE.rglob("__pycache__")), [])

    def test_deterministic_zip_and_targz_archives_fixed_metadata_and_no_host_paths(self) -> None:
        import tarfile
        import zipfile

        sdk_a = self.root / "host_alpha_dir" / "sdk"
        sdk_b = self.root / "host_beta_dir_longer" / "sdk"
        zip_a = self.root / "out_a" / "nova-sdk.zip"
        zip_b = self.root / "out_b" / "nova-sdk.zip"
        tgz_a = self.root / "out_a" / "nova-sdk.tar.gz"
        tgz_b = self.root / "out_b" / "nova-sdk.tar.gz"

        res_a = pack_sdk(out_dir=sdk_a, repo_root=REPO_ROOT, sdk_version="0.1.0", archive_path=zip_a)
        res_b = pack_sdk(out_dir=sdk_b, repo_root=REPO_ROOT, sdk_version="0.1.0", archive_path=zip_b)
        self.assertEqual(res_a["archiveSha256"], res_b["archiveSha256"])
        self.assertEqual(zip_a.read_bytes(), zip_b.read_bytes())

        arch_tgz_a = create_deterministic_sdk_archive(sdk_a, tgz_a)
        arch_tgz_b = create_deterministic_sdk_archive(sdk_b, tgz_b)
        self.assertEqual(arch_tgz_a["archiveSha256"], arch_tgz_b["archiveSha256"])
        self.assertEqual(tgz_a.read_bytes(), tgz_b.read_bytes())

        # Inspect ZIP entries: sorted, fixed mtime/mode, zero host path leaks.
        with zipfile.ZipFile(zip_a, "r") as zf:
            infos = zf.infolist()
            names = [i.filename for i in infos]
            self.assertEqual(names, sorted(names))
            for info in infos:
                self.assertEqual(info.date_time, DETERMINISTIC_ZIP_DATE_TIME)
                self.assertEqual((info.external_attr >> 16) & 0o777, DETERMINISTIC_FILE_MODE)
                self.assertNotIn("host_alpha_dir", info.filename)
                self.assertNotIn("\\", info.filename)
                self.assertFalse(info.filename.startswith("/"))

        # Inspect TAR.GZ entries: sorted, fixed mtime/mode, uid/gid=0, zero host path leaks.
        with tarfile.open(tgz_a, "r:gz") as tf:
            members = tf.getmembers()
            names = [m.name for m in members]
            self.assertEqual(names, sorted(names))
            for m in members:
                self.assertEqual(m.mtime, DETERMINISTIC_MTIME_EPOCH)
                self.assertEqual(m.mode, DETERMINISTIC_FILE_MODE)
                self.assertEqual((m.uid, m.gid, m.uname, m.gname), (0, 0, "", ""))
                self.assertNotIn("host_alpha_dir", m.name)

        self.assertTrue(verify_sdk_archive(zip_a)["ok"])
        self.assertTrue(verify_sdk_archive(tgz_a)["ok"])

    def test_size_caps_and_malicious_archive_rejection(self) -> None:
        import zipfile

        # 1. Size caps enforced in pack_sdk.
        with self.assertRaises(SdkPackError) as ctx_file_cap:
            pack_sdk(out_dir=self.root / "cap_file", repo_root=REPO_ROOT, max_file_bytes=64)
        self.assertEqual(ctx_file_cap.exception.code, "size_cap_exceeded")

        with self.assertRaises(SdkPackError) as ctx_total_cap:
            pack_sdk(out_dir=self.root / "cap_total", repo_root=REPO_ROOT, max_total_bytes=1024)
        self.assertEqual(ctx_total_cap.exception.code, "size_cap_exceeded")

        # 2. Existing regular file as pack destination rejected cleanly.
        not_a_dir = self.root / "plain_file"
        not_a_dir.write_text("file", encoding="utf-8")
        with self.assertRaises(SdkPackError) as ctx_file:
            pack_sdk(out_dir=not_a_dir, repo_root=REPO_ROOT)
        self.assertEqual(ctx_file.exception.code, "target_not_directory")

        # 3. verify_sdk_archive rejects traversal, host paths, unsorted, case collision, and size cap.
        bad_zip = self.root / "evil.zip"
        with zipfile.ZipFile(bad_zip, "w") as zf:
            zf.writestr("z.txt", b"z")
            zf.writestr("a.txt", b"a")
            zf.writestr("A.txt", b"A")
            zf.writestr("../escape.txt", b"bad")
            zf.writestr("C:/Users/leak.txt", b"leak")
        res_bad = verify_sdk_archive(bad_zip)
        self.assertFalse(res_bad["ok"])
        joined = "\n".join(res_bad["errors"])
        self.assertIn("INVALID_ARCHIVE_PATH", joined)
        self.assertIn("UNSORTED_ARCHIVE_ENTRIES", joined)
        self.assertIn("CASE_COLLISION", joined)

        # Size cap rejection on archive verification (blocks zip bomb).
        bomb_zip = self.root / "bomb.zip"
        with zipfile.ZipFile(bomb_zip, "w", compression=zipfile.ZIP_DEFLATED) as zf:
            zf.writestr("sdk_manifest.json", b"{}")
            zf.writestr("big.bin", b"\x00" * 4096)
        res_cap = verify_sdk_archive(bomb_zip, max_file_bytes=1024)
        self.assertFalse(res_cap["ok"])
        self.assertTrue(any("SIZE_CAP_EXCEEDED" in e for e in res_cap["errors"]))

        # Fail-closed on empty/non-dict/NaN sdk_manifest.json in archive (must never return ok=True!).
        for label, manifest_payload, expected_err in (
            ("empty_obj", b"{}", "INVALID_CHECKSUMS"),
            ("list_root", b"[]", "MALFORMED_MANIFEST"),
            ("nan_checksums", b'{"checksums": NaN}', "MALFORMED_MANIFEST"),
            ("inf_extra", b'{"checksums": {}, "extra": Infinity}', "MALFORMED_MANIFEST"),
        ):
            with self.subTest(case=label):
                bad_manifest_zip = self.root / f"bad_manifest_{label}.zip"
                with zipfile.ZipFile(bad_manifest_zip, "w", compression=zipfile.ZIP_DEFLATED) as zf:
                    zf.writestr("evil.bin", b"undeclared")
                    zf.writestr("sdk_manifest.json", manifest_payload)
                res_m = verify_sdk_archive(bad_manifest_zip)
                self.assertFalse(res_m["ok"], f"{label} should fail closed: {res_m}")
                self.assertTrue(any(expected_err in e for e in res_m["errors"]), res_m["errors"])

    def test_verify_sdk_package_rejects_bad_signing_metadata_and_size_caps(self) -> None:
        key_file = self.root / "sdk_key.json"
        key_file.write_text(json.dumps({"keyId": 1, "seedHex": TEST_SEED_HEX}), encoding="utf-8")
        pub_hex = ed25519_public_key(bytes.fromhex(TEST_SEED_HEX)).hex()

        sdk_dir = self.root / "sdk_sig_check"
        pack_sdk(out_dir=sdk_dir, repo_root=REPO_ROOT, signing_key_path=key_file)
        mpath = sdk_dir / "sdk_manifest.json"

        # Size cap enforced in verify_sdk_package before loading oversized payloads.
        res_cap = verify_sdk_package(mpath, max_file_bytes=16)
        self.assertFalse(res_cap["ok"])
        self.assertTrue(any("SIZE_CAP_EXCEEDED" in e for e in res_cap["errors"]))

        # Tamper signing.algorithm -> rejected.
        m = json.loads(mpath.read_text(encoding="utf-8"))
        m["signing"]["algorithm"] = "none"
        mpath.write_text(json.dumps(m, indent=2, sort_keys=True) + "\n", encoding="utf-8")
        res_alg = verify_sdk_package(mpath, trusted_public_keys_hex=[pub_hex])
        self.assertFalse(res_alg["ok"])
        self.assertTrue(any("SIGNATURE_ERROR" in e for e in res_alg["errors"]))


if __name__ == "__main__":
    unittest.main()
