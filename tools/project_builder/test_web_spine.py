"""Regression coverage for signed Web package admission. No vendor installation needed."""
from __future__ import annotations

import copy
import hashlib
import json
from pathlib import Path
import shutil
import tempfile
import unittest
from unittest.mock import patch

from nova_builder import spine_admission as admission
from nova_builder import toolchain_lock as locks
from nova_builder.pipeline import PipelineError, run_export_pipeline
from nova_builder.web_runtime import audit_web_runtime2d_linker_map, compile_runtime2d_game
from test_runtime2d_builder import REPO_ROOT, _make_runtime2d_project, _snapshot_tree


class WebSpineTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name).resolve()
        self.vendor = self.root / "sdk"
        self.cpp = self.vendor / "spine-cpp/spine-cpp"
        self.cpp.mkdir(parents=True)
        (self.cpp / "fixture.cpp").write_bytes(b"// fixture\n")
        (self.vendor / "LICENSE").write_bytes(b"fixture")
        self.libs = ("libnova_spine_2d_bridge.a", "libnova_spine_bridge.a", "libnova_spine_vendor_42.a")
        self.base_map = " ".join((
            "libnova_runtime_2d.a", "libnova_rhi_webgl2.a", "libnova_ui.a",
            "libnova_kernel.a", "libnova_input.a", "libnova_localization.a",
        ))

    def fake_pins(self):
        return patch.multiple(locks, SPINE_CPP_SHA256=locks.source_tree_sha256(self.cpp),
                              SPINE_LICENSE_SHA256=hashlib.sha256(b"fixture").hexdigest())

    def test_web_admission_fails_before_build_and_preserves_output(self):
        out = self.root / "dist"
        out.mkdir()
        (out / "old").write_bytes(b"previous package")
        before = _snapshot_tree(out)
        for i, (compile_native, required, official, vendor) in enumerate((
            (False, True, True, self.vendor),
            (True, False, False, self.vendor),
            (True, True, False, None),
            (True, True, True, self.vendor),  # no signing material
            (True, False, True, None),
        )):
            spine = dict(enabled=True, required=required, officialVendorAdmitted=official, runtimeVersion="4.2.43")
            game = _make_runtime2d_project(self.root / f"game{i}", overrides=dict(
                gameId="web_spine", presentationProfile={"spine": spine},
                thirdPartyLicenses=[dict(name="spine-cpp", license="fixture")],
            ))
            with self.subTest(case=i), patch("nova_builder.web_runtime.compile_runtime2d_game") as build:
                with self.assertRaises(PipelineError) as failure:
                    run_export_pipeline(project_dir=game, target="web", profile="release-2d-web-source",
                                        runtime_mode="runtime-2d", compile_native=compile_native,
                                        spine_vendor_dir=vendor, out_dir=out, templates_root=REPO_ROOT / "templates")
                self.assertEqual(failure.exception.code, "invalid_spine_vendor", str(failure.exception))
                build.assert_not_called()
                self.assertEqual(_snapshot_tree(out), before)

    def test_lock_binds_path_and_detects_drift(self):
        other = self.root / "other"
        shutil.copytree(self.vendor, other)
        inventory = self.root / "inventory.json"
        inventory.write_text(json.dumps({"dependencies": {"spine-cpp": {
            "version": locks.SPINE_COMMIT, "path": str(self.cpp),
        }}}), encoding="utf-8")
        with self.fake_pins():
            def select(path):
                return admission.admitted_checkout(path, required=True, inventory=inventory)
            self.assertEqual(select(self.vendor), self.vendor)
            with self.assertRaisesRegex(ValueError, "differs from verified inventory"):
                select(other)
            with self.assertRaisesRegex(ValueError, "--spine-vendor-dir"):
                select(None)
            (self.cpp / "fixture.cpp").write_bytes(b"changed")
            with self.assertRaisesRegex(ValueError, "source differs"):
                select(self.vendor)
            (self.vendor / "LICENSE").write_bytes(b"other")
            with self.assertRaisesRegex(ValueError, "LICENSE"):
                select(self.vendor)

    def test_linker_requires_members_in_both_profiles(self):
        mapfile = self.root / "game.map"
        members = [f"  -  75f77  64  _p/spn/{lib}(sample.cpp.o):(_Zsample)" for lib in self.libs]
        for profile, script in (("interpreter", "libnova_runtime_2d_script_das.a"),
                                ("nano-aot", "libnova_das_nano.a libnova_web_runtime2d_nano_aot.a")):
            def audit(lines, enabled):
                mapfile.write_text("\n".join((self.base_map, script, *lines)), encoding="utf-8")
                return audit_web_runtime2d_linker_map(mapfile, web_script_profile=profile, official_spine=enabled)
            audit([], False)
            audit(members, True)
            for i, lib in enumerate(self.libs):
                with self.subTest(profile=profile, library=lib):
                    with self.assertRaisesRegex(RuntimeError, "missing extracted member"):
                        audit([*members[:i], lib, *members[i + 1:]], True)
                    with self.assertRaisesRegex(RuntimeError, "while disabled"):
                        audit([members[i]], False)

    def test_cache_reconfiguration_requires_explicit_off_and_empty_path(self):
        cache = self.root / "CMakeCache.txt"
        on = "NOVA_ENABLE_SPINE:BOOL=ON\nNOVA_SPINE_VENDOR_DIR:PATH=" + self.vendor.as_posix() + "\n"
        off = "NOVA_ENABLE_SPINE:BOOL=OFF\nNOVA_SPINE_VENDOR_DIR:PATH=\n"
        for text, root in ((on, self.vendor), (off, None)):
            cache.write_text(text, encoding="utf-8")
            admission.check_web_spine_cache(self.root, root)
        for text, root in ((on, None), (off, self.vendor), (off + off, None), (on + on, self.vendor),
                           (on.replace("=ON", "=OFF"), None), (on.replace("=ON", "=OFF"), self.vendor),
                           (on.replace(self.vendor.as_posix(), self.root.as_posix()), self.vendor)):
            with self.subTest(cache=text, vendor=root), self.assertRaises(ValueError):
                cache.write_text(text, encoding="utf-8")
                admission.check_web_spine_cache(self.root, root)

    def test_compile_does_not_fall_back_to_mock(self):
        for required, enabled, official, vendor in (("1", "1", "0", None), ("1", "1", "1", None),
                                                   ("0", "0", "1", self.vendor), ("0", "0", "0", self.vendor)):
            switches = dict(PRESENTATION_SPINE_REQUIRED=required, PRESENTATION_SPINE_ENABLED=enabled,
                            PRESENTATION_SPINE_OFFICIAL=official)
            with self.subTest(switches=switches), self.assertRaises(ValueError):
                compile_runtime2d_game(self.root, "test.wasm", {}, self.fail, [], {}, switches,
                                       templates_root=REPO_ROOT / "templates", spine_vendor_dir=vendor)

    def test_receipt_must_match_wasm_and_real_capabilities(self):
        digest = hashlib.sha256(b"sample").hexdigest()
        artifacts = {"game.wasm": {"sha256": digest}}
        mode = "OfficialSpineCpp42"
        manifest = dict(
            target="web", signing={"signed": True},
            presentationProfile={"spine": dict(enabled=True, officialVendorAdmitted=True, required=False,
                                                runtimeVersion="4.2.43", runtimeMode=mode)},
            presentationFeatures=dict(spineEnabled=True, officialSpineVendorAdmitted=True, spineRuntimeMode=mode),
            thirdPartyLicenses=[dict(name="spine-cpp", license="fixture")],
            delivery=dict(compiled=True, entryPoint="game.wasm", kind="web_wasm"),
            presentationCatalog=dict(explicitEmpty=False, spineEnabled=True),
            webSpineVendor=admission.web_spine_receipt(digest),
        )
        admission.check_web_spine_receipt(manifest, artifacts)
        for catalog in (None, {}, {"explicitEmpty": True, "spineEnabled": True},
                        {"explicitEmpty": False, "spineEnabled": False}):
            bad = dict(manifest, presentationCatalog=catalog)
            if catalog is None:
                del bad["presentationCatalog"]
            with self.subTest(catalog=catalog), self.assertRaisesRegex(ValueError, "nonempty catalog"):
                admission.check_web_spine_receipt(bad, artifacts)
        for key in manifest["webSpineVendor"]:
            bad = copy.deepcopy(manifest)
            del bad["webSpineVendor"][key]
            with self.subTest(key=key), self.assertRaises(ValueError):
                admission.check_web_spine_receipt(bad, artifacts)
        for row, field, value in (
            (manifest, "webSpineVendor", None), (manifest, "target", "android"),
            (manifest["signing"], "signed", False), (manifest, "thirdPartyLicenses", []),
            (manifest["presentationProfile"]["spine"], "officialVendorAdmitted", False),
            (manifest["presentationProfile"]["spine"], "required", "true"),
            (manifest["presentationFeatures"], "spineRuntimeMode", "MockPrivateBridge"),
            (manifest["delivery"], "compiled", False), (manifest["delivery"], "entryPoint", "unknown.wasm"),
            (artifacts["game.wasm"], "sha256", "0" * 64),
        ):
            with self.subTest(field=field), patch.dict(row, {field: value}), self.assertRaises(ValueError):
                admission.check_web_spine_receipt(manifest, artifacts)
        template = dict(manifest, delivery={"compiled": False, "kind": "template"})
        del template["webSpineVendor"], template["presentationCatalog"]
        admission.check_web_spine_receipt(template, {})
        with self.assertRaises(ValueError):
            admission.check_web_spine_receipt(template, artifacts)


if __name__ == "__main__":
    unittest.main()
