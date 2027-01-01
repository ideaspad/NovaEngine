"""Isolation controls, independent of a game build and a graphics desktop."""
import json
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch
import zlib

sys.path.insert(0, str(Path(__file__).resolve().parent))
import audit


def symbol_block(payload, *, prefix=b"prefix", suffix=b"suffix", stream=None, declared=None):
    if stream is None:
        stream = zlib.compress(payload, wbits=-zlib.MAX_WBITS)
    if declared is None:
        declared = len(payload)
    block = b"MPDB" + declared.to_bytes(4, "little") + stream
    return prefix + block + suffix, dict(offset=len(prefix), size=len(block), decoded=declared)


class AuditTests(unittest.TestCase):
    def test_player_library_entry_point_and_recovery(self):
        def assembly(token=0, method=None, types=(), native=False):
            return dict(entryPoint=dict(token=token, native=native, method=method), types=types)

        host = assembly(0x06000001, "Nova.Application.Launcher::Main")
        library = assembly(types=["Nova.Authoring.ProjectScene", "Nova.Assets.PreviewLoader"])
        legacy = assembly(0x06000234, "Nova.Authoring.Program::Main", ["Nova.Authoring.Program"])
        scene = {"Nova.Desktop": host, "SceneClient": library}
        self.assertEqual(audit.control_entries(scene), {})
        for bad in (legacy, assembly(types=["Nova.Authoring.Program"]),
                    assembly(0x06000123, "Renamed.Tool::Start"), assembly(123, native=True), assembly(native=True),
                    assembly(types=["Nova.Application.CaptureOptions"]),
                    assembly(types=["Nova.Development.LocalSession"])):
            with self.subTest(image=bad):
                self.assertIn("SceneClient", audit.control_entries(scene | {"SceneClient": bad}))
                self.assertEqual(audit.control_entries(scene), {})
        self.assertIn("Game.Business", audit.control_entries(scene | {"Game.Business": legacy}))

    def test_legacy_diagnostics_player_only_and_strict_selection(self):
        cli = {"SceneClient": {"entryPoint": {"token": 0x06000007},
                               "controlTypes": ["Nova.Authoring.Program"]}}
        cases = {"Starfall-preview": dict(profile="preview", controls=cli)}
        with self.assertRaisesRegex(ValueError, "pack case"):
            audit.player_policy(cases, True)
        for game in ("Starfall", "Starport"):
            cases[game + "-pack"] = dict(profile="pack", controls=cli)
        for required in (False, True):
            result = audit.player_policy(cases, required)
            self.assertEqual(result["required"], required)
            self.assertEqual(result["players"], 2)
            self.assertEqual(result["findings"], {"Starfall-pack": cli, "Starport-pack": cli})
        for game in ("Starfall", "Starport"):
            cases[game + "-pack"]["controls"] = {}
        self.assertEqual(audit.player_policy(cases, True)["findings"], {})

    def test_candidate_identity_checked_before_pe(self):
        with tempfile.TemporaryDirectory() as temp:
            folder = Path(temp)
            (folder / "manifest.json").write_bytes(b"{}")
            (folder / audit.BUSINESS).write_bytes(b"module A")
            files = audit.inventory(folder)
            build = dict(modulePin=files[audit.BUSINESS])
            for pin, reason in (("0" * 64, "wrong B manifest"), (files["manifest.json"], "unchanged A")):
                with self.subTest(reason=reason), self.assertRaisesRegex(ValueError, reason):
                    audit.check_candidate(folder, pin, folder, build, None, None, None, None)

    def test_candidate_symbols_may_add_only_declared_business_sources(self):
        source = ["game/Application/Game/Main.cs", "game/Scripts/Actors.cs"]
        extra = "game/Application/Badge/Hud.cs"
        audit.check_sources(audit.BUSINESS, source + ["obj/meta.cs"], source)
        audit.check_sources(audit.BUSINESS, source + [extra], source, ["Badge"])
        for bad in (source[1:], source + [extra, extra.upper()], source + ["game/Scripts/New.cs"],
                    source + ["game/Application/Badge/../Tool.cs"], source + ["game/Application/Badge/Bad.csx"],
                    source + ["game/Application/Other/Bad.cs"]):
            with self.subTest(documents=bad), self.assertRaises(ValueError):
                audit.check_sources(audit.BUSINESS, bad, source, ["Badge"])
        with self.assertRaises(ValueError):
            audit.check_sources(audit.BUSINESS, source + [extra], source)
        with self.assertRaises(ValueError):
            audit.check_sources(audit.HOST, source + [extra], source, ["Badge"])

    def test_source_paths_and_vendor_notices(self):
        audit.no_work_paths(b"https://example.org/docs", "notices.md")
        vendor = b"C:\\public\\reference\\apphost.pdb\0"
        audit.no_work_paths(vendor, "apphost", vendor)
        for encoding in ("utf-8", "utf-16le"):
            for value in ("E:/game/Scripts/Game.cs", "C:\\dev\\tools\\host.pdb", "-----BEGIN PRIVATE KEY-----"):
                with self.subTest(encoding=encoding, value=value), self.assertRaises(ValueError):
                    audit.no_work_paths(value.encode(encoding), "unexpected.dll", vendor)

    def test_compressed_bytes_resembling_final02_host_path(self):
        # A tiny raw DEFLATE stream reproduces the Starfall-preview marker
        # 73 3a 5c 8e 06. Only the PE inspector validates the full PDB schema.
        stream = bytes.fromhex("000500faff42534a4200733a5c8e0600")
        payload = zlib.decompress(stream, wbits=-zlib.MAX_WBITS)
        raw, block = symbol_block(payload, stream=stream)
        with self.assertRaisesRegex(ValueError, "absolute path"):
            audit.no_work_paths(raw, audit.HOST)
        audit.check_embedded_paths(raw, audit.HOST, block)

    def test_real_paths_and_key_markers_inside_and_outside_symbols(self):
        for encoding in ("utf-8", "utf-16le"):
            for value, reason in (("C:\\project\\Scripts\\Entry.cs", "absolute path"),
                                  ("-----BEGIN PRIVATE KEY-----", "private key marker")):
                marker = ("\0" + value).encode(encoding)
                for position in ("prefix", "payload", "suffix"):
                    parts = dict(payload=b"BSJB", prefix=b"MPDB", suffix=b"tail")
                    parts[position] += marker
                    raw, block = symbol_block(**parts)
                    with self.subTest(encoding=encoding, position=position, marker=value), \
                         self.assertRaisesRegex(ValueError, reason):
                        audit.check_embedded_paths(raw, audit.HOST, block)

    def test_invalid_or_unbounded_symbol_data(self):
        payload = b"BSJB" + b"\0" * 8192
        stream = zlib.compress(payload, wbits=-zlib.MAX_WBITS)
        raw, block = symbol_block(payload)
        for blob, info in ((raw, dict(block, offset=-1)), (raw, dict(block, offset=0)),
                           (raw, dict(block, size=8)), (raw, dict(block, size=len(raw))),
                           (raw, dict(block, decoded=len(payload)+1)),
                           symbol_block(payload, declared=4), symbol_block(payload, declared=len(payload)+1),
                           symbol_block(payload, declared=16 * 1024 * 1024 + 1),
                           symbol_block(payload, stream=b"\xff"), symbol_block(payload, stream=stream[:-1]),
                           symbol_block(payload, stream=stream+b"x"), symbol_block(b"junk")):
            with self.subTest(block=info), self.assertRaisesRegex(ValueError, "invalid embedded PDB"):
                audit.check_embedded_paths(blob, audit.MODULE, info)

    def test_unexpected_files_not_allowed_even_if_listed_in_the_build(self):
        names = {n + ".dll" for n in audit.LIBS}
        names.update({"Starfall.exe", "Nova.Desktop.dll", "Nova.Desktop.deps.json", "Nova.Desktop.runtimeconfig.json",
                      "NovaSurface.dll", "NovaEffects.dll", "application.json", "declarations/nova.project.json",
                      "declarations/application.json", "business/Game.Business.dll", "business/manifest.json",
                      "business/manifest.sig", "licenses/LICENSE-Godot.txt", "licenses/THIRD_PARTY_NOTICES.md",
                      "delivery/catalog.json", "delivery/startup.pack",
                      "art/delivery.json", "art/catalog.json", "art/startup.pack", "art/onDemand.pack"})
        report = dict(name="Starfall", profile="pack", files=dict.fromkeys(names, "pin"))
        audit.layout(report, set())
        for leaked in ("issuer.bin", "business/issuer.bin", "Nova.Desktop.pdb", "art/ship.png", "authoring.json",
                       "NovaDirectPreview.dll", "project/Types/Ship.cs", "qa/nova_agent.py", "client/scratch.dll"):
            with self.subTest(file=leaked), self.assertRaisesRegex(ValueError, "wrong pack file set"):
                audit.layout(dict(report, files={**report["files"], leaked: "pin"}), set())

    def test_incorrect_compile_symbols(self):
        valid = dict(properties=dict(NovaPackOnly="true", DefineConstants="RELEASE;NOVA_PACK_ONLY"), sources=[])
        host = dict(properties=dict(NovaPackOnly="true", DefineConstants="NOVA_SHIPPING;NOVA_PACK_ONLY"),
                    sources=["host/Entry.cs"])
        with patch.object(audit, "read", side_effect=[valid, host]), patch.object(audit, "digest", return_value="pin"):
            audit.check_compiler(Path(), dict(profile="pack", sources=[]))
        for defect in (dict(host, sources=host["sources"] + ["host/dev/CommandHistory.cs"]),
                       dict(host, properties=dict(NovaPackOnly="false", DefineConstants="NOVA_PACK_ONLY")),
                       dict(host, properties=dict(NovaPackOnly="true", DefineConstants="NOVA_PACK_ONLY;NOVA_DEV_SESSION"))):
            with self.assertRaises(ValueError), patch.object(audit, "read", side_effect=[valid, defect]), \
                 patch.object(audit, "digest", return_value="pin"):
                audit.check_compiler(Path(), dict(profile="pack", sources=[]))

    def test_export_import_and_unresolved_native_binding(self):
        surf = dict(assembly=None, imports=["D3D12.dll", "dxgi.dll", "MSVCP140.dll"], delayed=[],
                    exports=["LiveOpen", "ViewBlit", "ViewDraw", "ViewClose"])
        declared = {"Nova.Ui": dict(imports=[dict(dll="NovaUiBinding", name="nova_ui_create")])}
        result = audit.native_dependencies(False, {"NovaSurface.dll": surf}, declared)
        self.assertEqual(result["vcRuntime"], ["msvcp140.dll"])
        self.assertEqual(result["undeployedDeclarations"], ["novauibinding.dll"])
        for row in (dict(surf, exports=surf["exports"] + ["ViewImages"]),
                    dict(surf, imports=surf["imports"] + ["NovaDirectPreview.dll"]),
                    dict(surf, delayed=["LiveDirect.dll"])):
            with self.assertRaises(ValueError):
                audit.native_dependencies(False, {"NovaSurface.dll": row}, declared)
        with self.assertRaisesRegex(ValueError, "undeployed"):
            audit.native_dependencies(False, {"NovaSurface.dll": surf}, {"Game.Business": declared["Nova.Ui"]})

    def test_original_process_and_installation(self):
        app = Path("app").absolute()
        names = ["Starfall.exe", audit.FXR, audit.SHARED + "hostpolicy.dll", audit.SHARED + "coreclr.dll",
                 audit.SHARED + "clrjit.dll", "NovaSurface.dll", *sorted(audit.LOADED)]
        build = dict(profile="pack", project="starfall", files={p: str(i) for i, p in enumerate(names)})
        modules = {Path(x).name.lower(): str(app / x) for x in names}
        modules.update({name: str(app.parent / "Windows" / name) for name in ("d3d12.dll", "dxgi.dll")})
        pins = {Path(x).name.lower(): pin for x, pin in build["files"].items()}
        ports = dict.fromkeys(("tcp4", "tcp6", "udp4", "udp6"), 0)
        sample = dict(profile="pack", pid=101, modules=modules, modulePins=pins, ports=ports, utc="test")
        self.assertEqual(audit.check_sample(app, build, sample, 101)["local"], sorted(names))
        for defect in (dict(pid=102), dict(profile="preview"), dict(modulePins={"coreclr.dll": "x"}),
                       dict(modules={**modules, "coreclr.dll": str(app.parent / "runtime/coreclr.dll")}),
                       dict(modules={**modules, "novadirectpreview.dll": str(app / "NovaDirectPreview.dll")}),
                       dict(ports=dict(ports, udp6=1)), dict(ports={"tcp4": 0})):
            with self.assertRaises(ValueError):
                audit.check_sample(app, build, dict(sample, **defect), 101)

    def test_digest_and_duplicate_receipt_field(self):
        with tempfile.TemporaryDirectory() as target:
            path = Path(target) / "receipt.json"
            path.write_text('{"pin":"a","pin":"b"}', encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "duplicate JSON"):
                audit.read(path, audit.digest(path))
            with self.assertRaisesRegex(ValueError, "wrong SHA-256"):
                audit.read(path, "0" * 64)
            path.write_text(json.dumps({"pin": "b"}), encoding="utf-8")
            self.assertEqual(audit.read(path, audit.digest(path)), {"pin": "b"})


if __name__ == "__main__":
    unittest.main()
