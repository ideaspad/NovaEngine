"""Runtime provenance tests. All archives are local synthetic fixtures."""
from __future__ import annotations

import contextlib
import hashlib
import io
import json
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch
import zipfile

if __package__:
    from . import verify as check
else:
    import verify as check
import test_assembly_store as fixture


def sha(data):
    return hashlib.sha256(data).hexdigest()


def dump(path, data):
    path.parent.mkdir(parents=True, exist_ok=True)
    raw = json.dumps(data, sort_keys=True, separators=(",", ":")).encode()
    path.write_bytes(raw)
    return sha(raw)


def archive(path, files):
    path.parent.mkdir(parents=True, exist_ok=True)
    with zipfile.ZipFile(path, "w") as z:
        for name, value in files.items():
            z.writestr(name, value)
    return sha(path.read_bytes())


def edit(path, name, value):
    with zipfile.ZipFile(path) as z:
        items = {n: z.read(n) for n in z.namelist()}
    if value is None:
        del items[name]
    else:
        items[name] = value
    return archive(path, items)


class RuntimeProofTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        root = Path(temp.name)
        self.dn, self.cache = root / "dn", root / "pkg"
        self.app, self.sources = root / "app", root / "sources.json"
        self.app.mkdir()
        self.apk = self.app / "app/NovaGame.apk"
        self.receipt = self.app / "receipt.json"
        self.obj = self.app / "work/managed-app/obj"
        self.assets = self.obj / "project.assets.json"
        self.rid = self.obj / "Release/net10.0-android/android-arm64"
        self.output = fixture.pe(b"/Users/runner/work/Runtime.pdb")
        self.spec = dict(schema="nova.platform.android.runtime_sources.v1",
                         androidVersion="36.1.2", dotnetSdk="10.0.403", manifestBand="10.0.100",
                         runtimeVersion="10.0.14", androidCommit="a" * 40, dotnetCommit="b" * 40,
                         readyToRunSha256=sha(self.output), packages={})
        names = (check.HOST, check.MANAGED, "Microsoft.Android.Sdk.net10", "Microsoft.Android.Ref.36")
        self.manifest = self.dn / "sdk-manifests/10.0.100/microsoft.net.sdk.android/36.1.2/WorkloadManifest.json"
        self.workload = {"version": "36.1.2", "workloads": {"android": {"packs": names}},
                         "packs": {n: {"version": "36.1.2"} for n in names}}
        self.spec["manifestSha256"] = dump(self.manifest, self.workload)
        self.upstream = {check.HOST: fixture.elf(b"android"), check.CLR: fixture.elf(b"core"),
                         check.MANAGED: b"original implementation"}
        self.archives = {}
        for name, payload in self.upstream.items():
            self.pack(name, payload)
        self.sources_pin = dump(self.sources, self.spec)
        frame = {"framework": "net10.0-android36.0",
                 "frameworkReferences": {f: {} for _, f in check.MEMBERS.values()},
                 "downloadDependencies": [{"name": n, "version": "[10.0.14, 10.0.14]"}
                                          for n in (check.CLR, "Microsoft.NETCore.App.Crossgen2.win-x64")]}
        self.restore = {"project": {"runtimes": {"android-arm64": {}},
                                    "frameworks": {"net10.0-android": frame},
                                    "restore": {"packagesPath": "/unused/path/in/restore"}}}
        dump(self.assets, self.restore)
        for stage in ("linked", "R2R", "R2R/shrunk"):
            path = self.rid / stage / check.DLL
            path.parent.mkdir(parents=True)
            path.write_bytes(self.upstream[check.MANAGED] if stage == "linked" else self.output)
        self.build("vulkan", "shipping")

    def pack(self, name, data):
        clr = name == check.CLR
        version = "10.0.14" if clr else "36.1.2"
        folder = self.cache / name.lower() / version if clr else self.dn / "packs" / name / version
        file = folder / (f"{name.lower()}.{version}.nupkg" if clr else name + ".nupkg")
        self.archives[name] = file
        repo = "dotnet" if clr else "android"
        commit = self.spec["dotnetCommit" if clr else "androidCommit"]
        metadata = (f'<package><metadata><id>{name}</id><version>{version}</version>'
                    f'<repository url="https://github.com/dotnet/{repo}" commit="{commit}"/>'
                    '</metadata></package>').encode()
        member, frame = check.MEMBERS[name]
        kind = ('Type="Managed" AssemblyName="Mono.Android.Runtime" PublicKeyToken="84e04ff9cfb79065" '
                'AssemblyVersion="0.0.0.0"' if name == check.MANAGED else 'Type="Native"')
        listing = (f'<FileList FrameworkName="{frame}"><File {kind} Path="{member}"/></FileList>').encode()
        entries = {"data/RuntimeList.xml": listing, member: data}
        for rel, raw in entries.items():
            (folder / rel).parent.mkdir(parents=True, exist_ok=True)
            (folder / rel).write_bytes(raw)
        self.spec["packages"][name] = archive(file, {**entries, name + ".nuspec": metadata})

    def build(self, backend, profile):
        names = ("Mono.Android.Runtime", "System.Private.CoreLib", "NovaAndroid", "NovaAndroid.r2r")
        fixture.package(self.app, fixture.store(first=self.output, names=names), profile=profile)
        self.r = json.loads(self.receipt.read_bytes())
        self.r["backend"] = backend
        inputs = {k: self.r[k] for k in ("profile", "language", "content", "target")}
        inputs["tools"] = {"backend": backend, "dotnetSdk": self.spec["dotnetSdk"]}
        inputs["languageBuildId"] = self.r["languageBuildId"] = self.r["sdkBuildId"] = "d" * 64
        self.r["inputs"] = inputs
        build_id = sha(json.dumps(inputs, sort_keys=True, separators=(",", ":")).encode())
        host = check.LIB + "libnova_android_host.so"
        with zipfile.ZipFile(self.apk) as z:
            content = z.read(host).replace(self.r["buildId"].encode(), build_id.encode())
        self.r["buildId"] = build_id
        edit(self.apk, host, content)
        self.change(check.LIB + "libmonodroid.so", self.upstream[check.HOST])

    def change(self, name, data):
        self.r["files"]["NovaGame.apk"] = edit(self.apk, name, data)
        self.pin = dump(self.receipt, self.r)

    def verify(self):
        return check.verify(self.app, self.pin, self.sources, self.sources_pin, self.dn, self.cache)

    def test_four_managed_variants_and_separate_findings(self):
        for backend in ("gles3", "vulkan"):
            for profile in ("development", "shipping"):
                with self.subTest(backend=backend, profile=profile):
                    self.build(backend, profile)
                    expected = self.apk.read_bytes()
                    result = self.verify()
                    self.assertEqual(result["status"], "MATCHED")
                    self.assertEqual(result["assemblyStore"]["scanStatus"], "FAILED")
                    self.assertEqual(result["assemblyStore"]["findingCount"], 1)
                    self.assertEqual(result["assemblyStore"]["expanded"]["sha256"], sha(self.output))
                    self.assertEqual(result["packages"][check.HOST]["apkMemberSha256"], sha(self.upstream[check.HOST]))
                    self.assertEqual(self.apk.read_bytes(), expected)

    def test_independent_pins_and_build_identity(self):
        self.sources_pin = "0" * 64
        with self.assertRaisesRegex(ValueError, "source inventory"):
            self.verify()
        self.sources_pin = sha(self.sources.read_bytes())
        self.pin = "1" * 64
        with self.assertRaisesRegex(ValueError, "receipt"):
            self.verify()
        self.r["backend"] = "gles3"
        self.pin = dump(self.receipt, self.r)
        with self.assertRaisesRegex(ValueError, "managed build"):
            self.verify()

    def test_native_and_different_sdk_rejected(self):
        for field, value in (("language", "native"), ("profile", "development"),
                             ("buildId", "c" * 64), ("sdkBuildId", "e" * 64)):
            with self.subTest(field=field):
                self.pin = dump(self.receipt, {**self.r, field: value})
                with self.assertRaisesRegex(ValueError, "managed build"):
                    self.verify()
        self.pin = dump(self.receipt, self.r)
        self.spec["dotnetSdk"] = "10.0.101"
        self.sources_pin = dump(self.sources, self.spec)
        with self.assertRaisesRegex(ValueError, "managed build"):
            self.verify()

    def test_wrong_or_ambiguous_apk_member(self):
        for member, raw in ((check.LIB + "libcoreclr.so", b"other"),
                            (check.LIB + "libmonodroid.so", None),
                            ("assets/LibMonoDroid.so", b"second"),
                            ("lib/arm64-v8a/" + check.DLL, b"loose"),
                            ("assets/" + Path(check.store.STORE).name, b"second")):
            with self.subTest(member=member):
                self.build("vulkan", "shipping")
                self.change(member, raw)
                with self.assertRaises(ValueError):
                    self.verify()

    def test_changed_or_missing_intermediate(self):
        for step in ("linked", "R2R", "R2R/shrunk"):
            with self.subTest(step=step):
                path = self.rid / step / check.DLL
                restore = path.read_bytes()
                path.write_bytes(b"different")
                with self.assertRaisesRegex(ValueError, "assembly stage mismatch"):
                    self.verify()
                path.write_bytes(restore)
        (self.rid / "R2R" / check.DLL).unlink()
        with self.assertRaises(ValueError):
            self.verify()

    def test_intermediates_cannot_certify_each_other(self):
        wrong = fixture.pe()
        for step in ("R2R", "R2R/shrunk"):
            (self.rid / step / check.DLL).write_bytes(wrong)
        self.change(check.store.STORE, fixture.elf(fixture.store()))
        with self.assertRaisesRegex(ValueError, "assembly stage mismatch"):
            self.verify()

    def test_store_must_match_transformed_copy(self):
        self.change(check.store.STORE, fixture.elf(fixture.store()))
        with self.assertRaisesRegex(ValueError, "expanded assembly mismatch"):
            self.verify()

    def test_restore_and_manifest_versions(self):
        dep = self.restore["project"]["frameworks"]["net10.0-android"]["downloadDependencies"]
        dep.append(dict(dep[0]))
        dump(self.assets, self.restore)
        with self.assertRaisesRegex(ValueError, "restore mismatch"):
            self.verify()
        dep.pop()
        dep[0]["version"] = "[10.0.12, 10.0.12]"
        dump(self.assets, self.restore)
        with self.assertRaisesRegex(ValueError, "restore mismatch"):
            self.verify()
        self.workload["packs"][check.HOST]["version"] = "36.1.135"
        self.spec["manifestSha256"] = dump(self.manifest, self.workload)
        self.sources_pin = dump(self.sources, self.spec)
        with self.assertRaisesRegex(ValueError, "workload pack mismatch"):
            self.verify()

    def test_installed_copy_and_archive_bound_separately(self):
        path = self.archives[check.MANAGED]
        member = path.parent / check.MEMBERS[check.MANAGED][0]
        member.write_bytes(b"ref")
        with self.assertRaisesRegex(ValueError, "installed member mismatch"):
            self.verify()
        member.write_bytes(self.upstream[check.MANAGED])
        path.write_bytes(self.archives[check.HOST].read_bytes())
        with self.assertRaisesRegex(ValueError, "NuGet digest"):
            self.verify()

    def test_pinned_package_still_needs_right_identity(self):
        name = check.HOST
        for part, content, error in ((name + ".nuspec", b"<package><metadata/></package>", "NuGet identity"),
                                     ("extra.nuspec", b"<package/>", "ambiguous NuGet specification"),
                                     ("data/RuntimeList.xml", b"<FileList/>", "RuntimeList"),
                                     ("extra/libnet-android.release.so", b"ambiguous", "ambiguous member")):
            with self.subTest(part=part):
                self.pack(name, self.upstream[name])
                self.spec["packages"][name] = edit(self.archives[name], part, content)
                self.sources_pin = dump(self.sources, self.spec)
                with self.assertRaisesRegex(ValueError, error):
                    self.verify()

    def test_unexpected_commit_and_unsafe_version(self):
        self.spec["dotnetCommit"] = "f" * 40
        self.sources_pin = dump(self.sources, self.spec)
        with self.assertRaisesRegex(ValueError, "repository or commit"):
            self.verify()
        self.spec["runtimeVersion"] = "../10.0.14"
        self.sources_pin = dump(self.sources, self.spec)
        with self.assertRaisesRegex(ValueError, "invalid runtimeVersion"):
            self.verify()

    def test_duplicate_manifest_key_rejected(self):
        self.sources.write_bytes(b'{"schema":"other",' + self.sources.read_bytes()[1:])
        self.sources_pin = sha(self.sources.read_bytes())
        with self.assertRaisesRegex(ValueError, "duplicate JSON"):
            self.verify()

    def test_wrong_restore_target_and_missing_framework(self):
        frame = self.restore["project"]["frameworks"]["net10.0-android"]
        frame["framework"] = "net10.0-android35.0"
        dump(self.assets, self.restore)
        with self.assertRaisesRegex(ValueError, "unexpected restore"):
            self.verify()
        frame["framework"] = "net10.0-android36.0"
        del frame["frameworkReferences"]["Microsoft.Android.Runtimes"]
        dump(self.assets, self.restore)
        with self.assertRaisesRegex(ValueError, "unexpected restore"):
            self.verify()

    def test_cli_reports_corrupt_inputs_without_rewriting_them(self):
        self.apk.write_bytes(b"broken")
        capture = io.StringIO()
        with contextlib.redirect_stdout(capture):
            code = check.main(["--package", str(self.app), "--pin", self.pin, "--sources", str(self.sources),
                               self.sources_pin, "--dotnet-root", str(self.dn), "--package-cache", str(self.cache)])
        self.assertEqual(code, 1)
        self.assertEqual(json.loads(capture.getvalue())["status"], "REJECTED")
        self.assertEqual(self.apk.read_bytes(), b"broken")

    def _run_cli(self, *extra_args):
        capture = io.StringIO()
        argv = ["--package", str(self.app), "--pin", self.pin, "--sources", str(self.sources),
                self.sources_pin, "--dotnet-root", str(self.dn), "--package-cache", str(self.cache),
                *extra_args]
        with contextlib.redirect_stdout(capture):
            code = check.main(argv)
        return code, json.loads(capture.getvalue())

    def _set_ready_to_run_output(self, pe_bytes):
        self.output = pe_bytes
        self.spec["readyToRunSha256"] = sha(self.output)
        self.sources_pin = dump(self.sources, self.spec)
        for stage in ("R2R", "R2R/shrunk"):
            (self.rid / stage / check.DLL).write_bytes(self.output)

    def _store_with_dlls(self, dlls):
        names = tuple(dlls.keys())
        names_blob = bytearray()
        for base in names:
            for suffix in (".dll", ".ni.dll"):
                raw = (base + suffix).encode()
                names_blob.extend(struct.pack("<I", len(raw)) + raw)
        count = len(names) * 2
        index = b"".join(struct.pack("<QIB", k, k % count, k % 2) for k in range(2 * count))
        header = struct.pack("<4s4I", b"XABA", check.store.VERSION, count, count * 2, len(index)) + index
        table = bytearray(count * 28)
        data = bytearray()
        for i, base in enumerate(names):
            dll = dlls[base]
            encoded = fixture.literal(dll)
            extent = struct.pack("<4sII", b"XALZ", len(names) - 1 - i, len(dll)) + encoded
            offset = len(header) + len(table) + len(names_blob) + len(data)
            struct.pack_into("<3I", table, i * 56, i, offset, len(extent))
            data.extend(extent)
        return bytes(header + table + names_blob + data)

    def test_emit_isolation_manifest_on_valid_shipping_managed_package(self):
        upstream_r2r = fixture.pe(b"/Users/runner/work/1/s/android/src/Mono.Android.Runtime/AndroidRuntime.pdb")
        self._set_ready_to_run_output(upstream_r2r)
        self.build("vulkan", "shipping")

        code_no_emit, report_no_emit = self._run_cli()
        self.assertEqual(code_no_emit, 0)
        self.assertEqual(report_no_emit["status"], "MATCHED")
        self.assertNotIn("isolationManifest", report_no_emit)

        out_path = self.sources.parent / "out" / "android_runtime_provenance.json"
        code, report = self._run_cli("--emit-isolation-manifest", str(out_path))
        self.assertEqual(code, 0)
        self.assertEqual(report["status"], "MATCHED")
        self.assertTrue(out_path.is_file())

        raw_bytes = out_path.read_bytes()
        expected_manifest = {
            "schema": "nova.library.runtime_provenance.v1",
            "target": "android",
            "runtimeName": "Microsoft.Android.Runtime.CoreCLR.36",
            "runtimeVersion": "36.1.2 / 10.0.14",
            "vendor": "Microsoft Corporation",
            "files": {
                "lib/arm64-v8a/libmonodroid.so": {
                    "sha256": sha(self.upstream[check.HOST]),
                    "allowedRuleIds": ["LOCAL_WORKSPACE_PATH"],
                    "allowedPrefixes": ["/Users/runner/work/1/s/android/src/native/"],
                },
                "lib/arm64-v8a/libassemblies.arm64-v8a.blob.so": {
                    "sha256": report["assemblyStore"]["sha256"],
                    "allowedRuleIds": ["LOCAL_WORKSPACE_PATH"],
                    "allowedPrefixes": ["/Users/runner/work/1/s/android/src/Mono.A"],
                },
                "lib/arm64-v8a/libassemblies.arm64-v8a.blob.so!Mono.Android.Runtime.dll": {
                    "sha256": sha(upstream_r2r),
                    "allowedRuleIds": ["LOCAL_WORKSPACE_PATH"],
                    "allowedPrefixes": ["/Users/runner/work/1/s/android/src/Mono.Android.Runtime/"],
                },
            },
        }
        expected_bytes = (json.dumps(expected_manifest, indent=2, sort_keys=True) + "\n").encode("utf-8")
        self.assertEqual(raw_bytes, expected_bytes)
        self.assertEqual(report["isolationManifest"], {
            "path": str(out_path),
            "sha256": sha(expected_bytes),
        })

    def test_emit_isolation_manifest_refuses_development_package(self):
        upstream_r2r = fixture.pe(b"/Users/runner/work/1/s/android/src/Mono.Android.Runtime/AndroidRuntime.pdb")
        self._set_ready_to_run_output(upstream_r2r)
        self.build("vulkan", "development")

        dev_report = self.verify()
        self.assertEqual(dev_report["status"], "MATCHED")
        self.assertEqual(dev_report["profile"], "development")
        with self.assertRaisesRegex(ValueError, "shipping profile"):
            check.build_isolation_provenance_manifest(dev_report)

        out_path = self.sources.parent / "dev_manifest.json"
        code, report = self._run_cli("--emit-isolation-manifest", str(out_path))
        self.assertEqual(code, 1)
        self.assertEqual(report["status"], "REJECTED")
        self.assertIn("shipping profile", report["error"])
        self.assertFalse(out_path.exists())

    def test_emit_isolation_manifest_refuses_non_upstream_assembly_finding(self):
        upstream_r2r = fixture.pe(b"/Users/runner/work/1/s/android/src/Mono.Android.Runtime/AndroidRuntime.pdb")
        self._set_ready_to_run_output(upstream_r2r)
        self.build("vulkan", "shipping")

        for label, nova_pe in (
            ("local_path_in_nova_android", fixture.pe(b"F:/NovaEngine/NovaAndroid.pdb")),
            ("spoofed_upstream_prefix_in_nova_android",
             fixture.pe(b"/Users/runner/work/1/s/android/src/Mono.Android.Runtime/Spoof.pdb")),
        ):
            with self.subTest(case=label):
                payload = self._store_with_dlls({
                    "Mono.Android.Runtime": upstream_r2r,
                    "System.Private.CoreLib": fixture.pe(),
                    "NovaAndroid": nova_pe,
                    "NovaAndroid.r2r": fixture.pe(),
                })
                self.change(check.store.STORE, fixture.elf(payload))
                out_path = self.sources.parent / f"{label}.json"
                code, report = self._run_cli("--emit-isolation-manifest", str(out_path))
                self.assertEqual(code, 1)
                self.assertEqual(report["status"], "REJECTED")
                self.assertIn("unexpected non-upstream assembly finding in store", report["error"])
                self.assertFalse(out_path.exists())

        # Non-matching prefix inside Mono.Android.Runtime.dll itself must also fail closed.
        self._set_ready_to_run_output(fixture.pe(b"/Users/runner/work/Runtime.pdb"))
        self.build("vulkan", "shipping")
        out_path = self.sources.parent / "bad_prefix.json"
        code, report = self._run_cli("--emit-isolation-manifest", str(out_path))
        self.assertEqual(code, 1)
        self.assertEqual(report["status"], "REJECTED")
        self.assertIn("unexpected non-upstream assembly finding in store", report["error"])
        self.assertFalse(out_path.exists())

        # Direct helper checks for tampered report status/language/findingCount/ruleId.
        self._set_ready_to_run_output(upstream_r2r)
        self.build("vulkan", "shipping")
        valid = self.verify()
        for mutate in (
            lambda r: {**r, "status": "REJECTED"},
            lambda r: {**r, "language": "native"},
            lambda r: {**r, "assemblyStore": {**r["assemblyStore"], "findingCount": 0}},
            lambda r: {**r, "assemblyStore": {**r["assemblyStore"], "findings": [{
                "location": f"{check.store.STORE}!{check.DLL}",
                "ruleId": "DEV_INSPECT_SYMBOL",
                "match": "/Users/runner/work/1/s/android/src/Mono.Android.Runtime/X.cs",
            }]}},
        ):
            with self.assertRaises(ValueError):
                check.build_isolation_provenance_manifest(mutate(valid))

    def test_emit_isolation_manifest_refuses_symlink_or_reparse_output(self):
        upstream_r2r = fixture.pe(b"/Users/runner/work/1/s/android/src/Mono.Android.Runtime/AndroidRuntime.pdb")
        self._set_ready_to_run_output(upstream_r2r)
        self.build("vulkan", "shipping")

        root = self.sources.parent
        real_dir = root / "real_out"
        real_dir.mkdir()
        link_dir = root / "link_out"
        created_dir_link = False
        if sys.platform == "win32":
            proc = subprocess.run(["cmd", "/c", "mklink", "/J", str(link_dir), str(real_dir)],
                                  capture_output=True, check=False)
            created_dir_link = proc.returncode == 0
            if created_dir_link:
                self.addCleanup(lambda: link_dir.rmdir() if link_dir.exists() else None)
        else:
            try:
                os.symlink(real_dir, link_dir, target_is_directory=True)
                created_dir_link = True
            except OSError:
                created_dir_link = False

        if created_dir_link:
            for candidate in (link_dir / "manifest.json", link_dir / "nested" / "manifest.json"):
                code, report = self._run_cli("--emit-isolation-manifest", str(candidate))
                self.assertEqual(code, 1)
                self.assertEqual(report["status"], "REJECTED")
                self.assertIn("symlink or reparse point rejected", report["error"])
            self.assertEqual(list(real_dir.iterdir()), [])

        # Target file reparse/symlink rejection (tested deterministically via _reject_symlink
        # and with a real symlink whenever OS privileges allow).
        target = root / "target_manifest.json"
        target.write_bytes(b"original")
        orig_reject = check.isolation._reject_symlink

        def fake_reject(path: Path) -> None:
            if path.resolve() == target.resolve():
                raise check.isolation.AuditInputError(f"symlink or reparse point rejected: {path}")
            orig_reject(path)

        with patch.object(check.isolation, "_reject_symlink", side_effect=fake_reject):
            code, report = self._run_cli("--emit-isolation-manifest", str(target))
        self.assertEqual(code, 1)
        self.assertEqual(report["status"], "REJECTED")
        self.assertIn("symlink or reparse point rejected", report["error"])
        self.assertEqual(target.read_bytes(), b"original")

        file_link = root / "linked_manifest.json"
        try:
            os.symlink(target, file_link)
        except OSError:
            pass
        else:
            code, report = self._run_cli("--emit-isolation-manifest", str(file_link))
            self.assertEqual(code, 1)
            self.assertEqual(report["status"], "REJECTED")
            self.assertIn("symlink or reparse point rejected", report["error"])
            self.assertEqual(target.read_bytes(), b"original")


if __name__ == "__main__":
    unittest.main()
