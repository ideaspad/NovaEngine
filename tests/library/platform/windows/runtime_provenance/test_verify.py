"""Unit tests for Windows CoreCLR runtime provenance generator and verifier."""
from __future__ import annotations

import contextlib
import hashlib
import io
import json
import os
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

if __package__:
    from . import verify as prov
else:
    import verify as prov


def _sha(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


class WindowsRuntimeProvenanceTests(unittest.TestCase):
    VERSION = "10.0.14"

    def setUp(self) -> None:
        tmp = tempfile.TemporaryDirectory(prefix="nova_win_prov_")
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name).resolve()
        self.dotnet = self.root / "dotnet-root"
        self.app = self.root / "app"
        self.manifest = self.root / "runtime-provenance.json"
        self._populate_runtime(include_compression=False)

    def _populate_runtime(self, *, include_compression: bool = False) -> None:
        rels = [
            f"host/fxr/{self.VERSION}/hostfxr.dll",
            f"shared/Microsoft.NETCore.App/{self.VERSION}/hostpolicy.dll",
            f"shared/Microsoft.NETCore.App/{self.VERSION}/coreclr.dll",
            f"shared/Microsoft.NETCore.App/{self.VERSION}/clrjit.dll",
            f"shared/Microsoft.NETCore.App/{self.VERSION}/clrgc.dll",
            f"shared/Microsoft.NETCore.App/{self.VERSION}/mscorrc.dll",
        ]
        if include_compression:
            rels.append(f"shared/Microsoft.NETCore.App/{self.VERSION}/System.IO.Compression.Native.dll")
        for rel in rels:
            payload = f"binary:{rel}".encode("utf-8")
            for base in (self.dotnet, self.app / "dotnet"):
                target = base / rel
                target.parent.mkdir(parents=True, exist_ok=True)
                target.write_bytes(payload)
        # Normal managed assemblies and notices should be ignored by provenance pinning.
        for extra in (
            f"shared/Microsoft.NETCore.App/{self.VERSION}/System.Private.CoreLib.dll",
            "LICENSE.txt",
            "ThirdPartyNotices.txt",
        ):
            for base in (self.dotnet, self.app / "dotnet"):
                target = base / extra
                target.parent.mkdir(parents=True, exist_ok=True)
                target.write_bytes(b"managed-or-notice")

    def test_generate_and_verify_roundtrip(self) -> None:
        gen = prov.generate(dotnet_root=self.dotnet, app_dir=self.app, out_path=self.manifest)
        self.assertEqual(gen["status"], "GENERATED")
        self.assertEqual(gen["fileCount"], 6)
        self.assertFalse(gen["authenticodeVerified"])
        pin = gen["manifestSha256"]
        self.assertEqual(_sha(self.manifest.read_bytes()), pin)

        doc = json.loads(self.manifest.read_text("utf-8"))
        self.assertEqual(doc["schema"], "nova.library.runtime_provenance.v1")
        self.assertEqual(doc["target"], "windows")
        self.assertEqual(doc["runtimeName"], "Microsoft.NETCore.App")
        self.assertEqual(doc["runtimeVersion"], self.VERSION)
        self.assertEqual(doc["vendor"], "Microsoft Corporation")
        self.assertEqual(len(doc["files"]), 6)

        res = prov.verify(
            manifest_path=self.manifest,
            pin=pin,
            app_dir=self.app,
            dotnet_root=self.dotnet,
        )
        self.assertEqual(res["status"], "MATCHED")
        self.assertEqual(res["fileCount"], 6)
        self.assertEqual(res["notVerified"], ["authenticode"])

    def test_upstream_drive_requires_exact_version_file_and_digest(self) -> None:
        digest = prov._WIN_X64_16["coreclr.dll"]
        select = prov._build_prefixes
        self.assertEqual(select("10.0.16", "coreclr.dll", digest), ["C:/a/_work/1/s/src/runtime/"])
        for version, name, pin in (
            (self.VERSION, "coreclr.dll", digest),
            ("10.0.16", "clrjit.dll", digest),
            ("10.0.16", "coreclr.dll", "0" * 64),
        ):
            self.assertEqual(select(version, name, pin), ["D:/a/_work/1/s/src/runtime/"])

    def test_reject_additional_drive_even_with_new_manifest_pin(self) -> None:
        prov.generate(dotnet_root=self.dotnet, app_dir=self.app, out_path=self.manifest)
        doc = json.loads(self.manifest.read_bytes())
        next(iter(doc["files"].values()))["allowedPrefixes"].append("C:/a/_work/1/s/src/runtime/")
        self.manifest.write_bytes(prov._canonical_json(doc))
        with self.assertRaisesRegex(ValueError, "invalid allowedPrefixes"):
            prov.verify(manifest_path=self.manifest, pin=_sha(self.manifest.read_bytes()),
                        app_dir=self.app, dotnet_root=self.dotnet)

    def test_optional_compression_native_supported_when_present(self) -> None:
        self._populate_runtime(include_compression=True)
        gen = prov.generate(dotnet_root=self.dotnet, app_dir=self.app, out_path=self.manifest)
        self.assertEqual(gen["fileCount"], 7)
        res = prov.verify(
            manifest_path=self.manifest,
            pin=gen["manifestSha256"],
            app_dir=self.app,
            dotnet_root=self.dotnet,
        )
        self.assertEqual(res["status"], "MATCHED")
        self.assertEqual(res["fileCount"], 7)

    def test_unpinned_compression_native_injected_after_generate_is_rejected(self) -> None:
        gen = prov.generate(dotnet_root=self.dotnet, app_dir=self.app, out_path=self.manifest)
        extra = self.app / f"dotnet/shared/Microsoft.NETCore.App/{self.VERSION}/System.IO.Compression.Native.dll"
        extra.write_bytes(b"unexpected-native")
        with self.assertRaisesRegex(ValueError, "unpinned optional runtime binary"):
            prov.verify(
                manifest_path=self.manifest,
                pin=gen["manifestSha256"],
                app_dir=self.app,
                dotnet_root=self.dotnet,
            )

    def test_tampered_dll_in_app_or_dotnet_root_rejected(self) -> None:
        gen = prov.generate(dotnet_root=self.dotnet, app_dir=self.app, out_path=self.manifest)
        app_clr = self.app / f"dotnet/shared/Microsoft.NETCore.App/{self.VERSION}/coreclr.dll"
        orig = app_clr.read_bytes()
        app_clr.write_bytes(b"tampered-app")
        with self.assertRaisesRegex(ValueError, "app binary digest mismatch"):
            prov.verify(
                manifest_path=self.manifest,
                pin=gen["manifestSha256"],
                app_dir=self.app,
                dotnet_root=self.dotnet,
            )
        app_clr.write_bytes(orig)

        root_clr = self.dotnet / f"shared/Microsoft.NETCore.App/{self.VERSION}/coreclr.dll"
        root_clr.write_bytes(b"tampered-root")
        with self.assertRaisesRegex(ValueError, "dotnet-root binary digest mismatch"):
            prov.verify(
                manifest_path=self.manifest,
                pin=gen["manifestSha256"],
                app_dir=self.app,
                dotnet_root=self.dotnet,
            )

    def test_forbidden_debug_binaries_rejected_on_generate_and_verify(self) -> None:
        gen = prov.generate(dotnet_root=self.dotnet, app_dir=self.app, out_path=self.manifest)
        fw = self.app / f"dotnet/shared/Microsoft.NETCore.App/{self.VERSION}"
        for bad in (
            "createdump.exe",
            "mscordbi.dll",
            "mscordaccore.dll",
            "mscordaccore_amd64_amd64_10.0.1426.52326.dll",
            "Microsoft.DiaSymReader.Native.amd64.dll",
            "clretwrc.dll",
            "clrgcexp.dll",
            "msquic.dll",
        ):
            with self.subTest(bad=bad):
                bad_file = fw / bad
                bad_file.write_bytes(b"debug-tool")
                try:
                    with self.assertRaisesRegex(ValueError, "forbidden debug/diagnostic"):
                        prov.generate(dotnet_root=self.dotnet, app_dir=self.app, out_path=self.root / "bad.json")
                    with self.assertRaisesRegex(ValueError, "forbidden debug/diagnostic"):
                        prov.verify(
                            manifest_path=self.manifest,
                            pin=gen["manifestSha256"],
                            app_dir=self.app,
                            dotnet_root=self.dotnet,
                        )
                finally:
                    bad_file.unlink()

    def test_wrong_pin_rejected(self) -> None:
        prov.generate(dotnet_root=self.dotnet, app_dir=self.app, out_path=self.manifest)
        with self.assertRaisesRegex(ValueError, "pin mismatch"):
            prov.verify(
                manifest_path=self.manifest,
                pin="0" * 64,
                app_dir=self.app,
                dotnet_root=self.dotnet,
            )
        with self.assertRaisesRegex(ValueError, "invalid manifest SHA-256 pin"):
            prov.verify(
                manifest_path=self.manifest,
                pin="NOT_HEX",
                app_dir=self.app,
                dotnet_root=self.dotnet,
            )

    def test_duplicate_json_keys_rejected(self) -> None:
        prov.generate(dotnet_root=self.dotnet, app_dir=self.app, out_path=self.manifest)
        raw = self.manifest.read_bytes()
        dup = b'{"schema":"other",' + raw.lstrip()[1:]
        self.manifest.write_bytes(dup)
        with self.assertRaisesRegex(ValueError, "duplicate JSON key"):
            prov.verify(
                manifest_path=self.manifest,
                pin=_sha(dup),
                app_dir=self.app,
                dotnet_root=self.dotnet,
            )

    def test_symlink_or_reparse_point_rejected(self) -> None:
        gen = prov.generate(dotnet_root=self.dotnet, app_dir=self.app, out_path=self.manifest)
        target = self.app / f"dotnet/shared/Microsoft.NETCore.App/{self.VERSION}/coreclr.dll"

        def fake_reject(path: Path) -> None:
            if path.resolve() == target.resolve():
                raise ValueError(f"symlink or reparse point rejected: {path}")

        with patch.object(prov, "_reject_symlink", side_effect=fake_reject):
            with self.assertRaisesRegex(ValueError, "symlink or reparse point rejected"):
                prov.verify(
                    manifest_path=self.manifest,
                    pin=gen["manifestSha256"],
                    app_dir=self.app,
                    dotnet_root=self.dotnet,
                )

        # Also exercise real symlink rejection when the OS allows creating symlinks.
        link_path = self.root / "linked_manifest.json"
        try:
            os.symlink(self.manifest, link_path)
        except OSError:
            pass
        else:
            with self.assertRaisesRegex(ValueError, "symlink or reparse point rejected"):
                prov.verify(
                    manifest_path=link_path,
                    pin=gen["manifestSha256"],
                    app_dir=self.app,
                    dotnet_root=self.dotnet,
                )

    def test_authenticode_paths_survive_non_utf8_console_and_bind_to_result(self) -> None:
        paths = [self.root / "重定位 SDK" / file for file in ("hostfxr.dll", "coreclr.dll")]
        rows = [{"path": str(p), "status": "Valid", "subject": f"O={prov.VENDOR}"} for p in paths]
        with patch.object(prov.sys, "platform", "win32"), patch.object(prov.subprocess, "run") as call:
            result = call.return_value
            result.returncode, result.stderr = 0, b""
            result.stdout = json.dumps(rows, ensure_ascii=False).encode("utf-8")
            self.assertEqual(list(prov._check_authenticode_batch(paths)), paths)
            request = call.call_args.kwargs["input"]
            script = call.call_args.args[0][-1]
            self.assertLess(script.index("$env:PSModulePath = [IO.Path]::Combine($PSHOME, 'Modules')"),
                            script.index("ConvertFrom-Json"))
            self.assertEqual(json.loads(request.decode("ascii")), list(map(str, paths)))
            result.stdout = json.dumps(rows[::-1]).encode("ascii")
            with self.assertRaisesRegex(ValueError, "response path mismatch"):
                prov._check_authenticode_batch(paths)

    def test_authenticode_mocked_generate_and_verify(self) -> None:
        subject = "CN=.NET, O=Microsoft Corporation, L=Redmond, S=Washington, C=US"

        def fake_auth(paths: list[Path]) -> dict[Path, tuple[str, str]]:
            return {p: ("Valid", subject) for p in paths}

        with patch.object(prov, "_check_authenticode_batch", side_effect=fake_auth):
            gen = prov.generate(
                dotnet_root=self.dotnet,
                app_dir=self.app,
                out_path=self.manifest,
                verify_authenticode=True,
            )
            self.assertTrue(gen["authenticodeVerified"])
            res = prov.verify(
                manifest_path=self.manifest,
                pin=gen["manifestSha256"],
                app_dir=self.app,
                dotnet_root=self.dotnet,
                verify_authenticode=True,
            )
            self.assertEqual(res["status"], "MATCHED")
            self.assertTrue(res["authenticodeVerified"])
            self.assertEqual(res["notVerified"], [])

        def wrong_subject(paths: list[Path]) -> dict[Path, tuple[str, str]]:
            return {p: ("Valid", "CN=Other, O=Microsoft Corporation") for p in paths}

        with patch.object(prov, "_check_authenticode_batch", side_effect=wrong_subject):
            with self.assertRaisesRegex(ValueError, "Authenticode subject mismatch"):
                prov.verify(
                    manifest_path=self.manifest,
                    pin=gen["manifestSha256"],
                    app_dir=self.app,
                    dotnet_root=self.dotnet,
                    verify_authenticode=True,
                )

    def test_cli_roundtrip_and_failure_exit_code(self) -> None:
        out_buf = io.StringIO()
        with contextlib.redirect_stdout(out_buf):
            code = prov.main([
                "generate",
                "--dotnet-root", str(self.dotnet),
                "--app", str(self.app),
                "--out", str(self.manifest),
            ])
        self.assertEqual(code, 0)
        gen = json.loads(out_buf.getvalue())

        verify_buf = io.StringIO()
        with contextlib.redirect_stdout(verify_buf):
            code = prov.main([
                "verify",
                "--manifest", str(self.manifest),
                "--pin", gen["manifestSha256"],
                "--app", str(self.app),
                "--dotnet-root", str(self.dotnet),
            ])
        self.assertEqual(code, 0)
        self.assertEqual(json.loads(verify_buf.getvalue())["status"], "MATCHED")

        fail_buf = io.StringIO()
        with contextlib.redirect_stdout(fail_buf):
            code = prov.main([
                "verify",
                "--manifest", str(self.manifest),
                "--pin", "0" * 64,
                "--app", str(self.app),
                "--dotnet-root", str(self.dotnet),
            ])
        self.assertEqual(code, 1)
        self.assertEqual(json.loads(fail_buf.getvalue())["status"], "REJECTED")


if __name__ == "__main__":
    unittest.main()
