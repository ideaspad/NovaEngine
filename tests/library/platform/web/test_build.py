"""Offline checks for the Web builder's SDK selection, trimming and link evidence."""
import json
from pathlib import Path
import sys
import tempfile
import unittest

BUILDER = Path(__file__).resolve().parents[4] / "tools/project_builder"
sys.path.insert(0, str(BUILDER))
try:
    from nova_builder import platform_web as web
finally:
    sys.path.remove(str(BUILDER))


class WebBuild(unittest.TestCase):
    def setUp(self):
        scratch = tempfile.TemporaryDirectory()
        self.addCleanup(scratch.cleanup)
        self.work = Path(scratch.name).resolve()

    def test_reject_before_compilation(self):
        work, sdk, out = (self.work / name for name in ("work", "sdk", "output"))
        for path in (work, sdk, out):
            path.mkdir()
        spec = sdk / "language/share/NovaLanguage/manifest.json"
        spec.parent.mkdir(parents=True)
        valid = dict(platform="web", callConvention="cdecl", abiVersion=1, buildId="a" * 64)
        inputs = dict(source=self.work, sdk=sdk, work=work, output=out, managed=True,
                      development=True, build_id="a" * 64, options={"jobs": 1})
        for key, value in (("abiVersion", True), ("abiVersion", 1.0), ("platform", "windows"),
                           ("callConvention", "stdcall"), ("buildId", "A" * 64)):
            spec.write_text(json.dumps({**valid, key: value}), encoding="utf-8")
            with self.subTest(field=key, bad=value), self.assertRaisesRegex(ValueError, "language SDK"):
                web.build(**inputs)
        spec.write_text(json.dumps(valid), encoding="utf-8")
        marker = out / "existing"
        marker.write_bytes(b"preserve")
        with self.assertRaisesRegex(ValueError, "fresh work"):
            web.build(**inputs)
        self.assertEqual(marker.read_bytes(), b"preserve")
        self.assertFalse(list(work.iterdir()))

    def test_local_paths_rejected_after_publication_staging(self):
        roots = [Path("/build kit/SDK 10"), self.work]
        clean = b"/__w/1/s/src/mono.c\0/_sdk/packs/runtime.c\0/_1/obj/Game.pdb\0https://host/app/"
        bad = (rb"C:\Program Files\dotnet\packs\driver.c", rb"d:/Build Kit/sdk/driver.c",
               rb'E:\\Moved Kit\\Release\\Game.pdb', rb"e:\/sdk\/source", b"/BUILD KIT/sdk 10/path",
               self.work.joinpath("local.cpp").as_posix().swapcase().encode())
        for name in ("game.wasm", "dotnet.native.js", "delivery.json", "index.html"):
            file = self.work / name
            for value in bad:
                file.write_bytes(clean + b"\0" + value)
                with self.subTest(name=name, value=value), self.assertRaisesRegex(ValueError, "local build path"):
                    web._check_paths(self.work, roots)
                file.write_bytes(clean)
                web._check_paths(self.work, roots)

    def test_retained_interpreter_shapes(self):
        manifest = {"functions": {"Api": {
            "haloSetOpacity": ["u32", "const Scope*", "const Token*", "f32", "Result*"],
            "postCompletion": ["u32", "const Request*", "u64"],
        }}}
        header = self.work / "obj/Release/net10.0/wasm/for-publish/wasm_m2n_invoke.g.h"
        header.parent.mkdir(parents=True)

        def table(*shapes):
            header.write_text("".join('{"' + key + '", wasm_invoke_' + key.lower() + '},\n'
                                      for key in shapes), encoding="utf-8")
            return web._dispatch(self.work, manifest)

        for broken in ((), ("IIIII", "IIL"), ("IIIFI", "IIIII"), ("IIIFI", "IIL"),
                       ("IIIII", "IIIFI", "IIL"), ("IIIFI", "IIIII", "IIL", "IIL")):
            with self.subTest(shapes=broken), self.assertRaises(ValueError):
                table(*broken)
            restored = table("IIIFI", "IIIII", "IIL")
            self.assertEqual(restored["required"], {
                "bind": "IIIII", "haloSetOpacity": "IIIFI", "postCompletion": "IIL"})

    def test_linked_archives_vm_and_host_entries(self):
        linkmap = self.work / "nova.map"
        native = "".join(f" - a 10 libnova_{name}.a(file.o):(func)\n" for name in
                         ("runtime", "language", "halo", "world", "resources", "world_resources", "graphics"))
        native += "".join(f" - a 10 {symbol}\n" for symbol in
                          ("NovaWebStart", "NovaWebState", "NovaWebInput", "NovaWebTick", "NovaWebStop", "NovaLangBind"))
        vm = " - b 11 mono_wasm_invoke\n"
        bridge = " - c 12 nova_web_bridge.a(host.o):(func)\n"
        for managed in (False, True):
            good = native + (vm + bridge if managed else "")
            bad = [good.replace("NovaWebStop", "NovaWebStopping"), good.replace("NovaLangBind", "OldNovaLangBind"),
                   good.replace("libnova_graphics", "libother_graphics"), good + " - d 1 libnova_trace.a(dev.o)\n",
                   native + vm, native + bridge]
            for index, text in enumerate(bad):
                linkmap.write_text(text, encoding="utf-8")
                with self.subTest(managed=managed, case=index), self.assertRaises(ValueError):
                    web._link(linkmap, managed)
                linkmap.write_text(good, encoding="utf-8")
                web._link(linkmap, managed)

    def test_declared_sdk_matches_resolved_archives(self):
        sdk = self.work / "sdk moved"
        manifest = {"buildId": "a" * 64}
        archives = [sdk / name for name in (
            "graphics/dev/lib/libnova_graphics.a", "language/lib/libnova_language.a", "ship/lib/libnova_halo.a",
            "resources/lib/libnova_world_resources.a", "world/lib/libnova_world.a", "resources/lib/libnova_resources.a",
            "runtime/lib/libnova_runtime.a")]
        alternate = sdk / "graphics/ship/lib/libnova_graphics.a"
        for path in [*archives, alternate]:
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(b"same bytes")
        selected = self.work / "packages.txt"

        def choose(identity, paths):
            selected.write_text("\n".join([identity, *map(str, paths)]), encoding="utf-8")
            return web._packages(sdk, self.work, manifest, True)

        for identity, paths in (("b" * 64, archives), (manifest["buildId"], [alternate, *archives[1:]]),
                                (manifest["buildId"], archives[:-1])):
            with self.subTest(identity=identity, paths=paths), self.assertRaises(ValueError):
                choose(identity, paths)
            restored = choose(manifest["buildId"], archives)
            self.assertEqual(set(restored), {p.relative_to(sdk).as_posix() for p in archives})


if __name__ == "__main__":
    unittest.main()
