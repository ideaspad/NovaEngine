"""Offline checks for the Web builder's SDK selection, trimming and link evidence."""
import gzip
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

BUILDER = Path(__file__).resolve().parents[4] / "tools/project_builder"
sys.path.insert(0, str(BUILDER))
try:
    from nova_builder import platform_web as web
finally:
    sys.path.remove(str(BUILDER))


def _find_node() -> Path | None:
    found = shutil.which("node")
    return Path(found) if found else None


def _brotli_compress(node: Path, raw: bytes) -> bytes:
    proc = subprocess.run(
        [
            str(node),
            "-e",
            "const zlib=require('zlib');"
            "const chunks=[];"
            "process.stdin.on('data',c=>chunks.push(c));"
            "process.stdin.on('end',()=>process.stdout.write("
            "zlib.brotliCompressSync(Buffer.concat(chunks))));",
        ],
        input=raw,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        timeout=30,
    )
    if proc.returncode != 0:
        raise RuntimeError(proc.stderr.decode("utf-8", errors="replace"))
    return proc.stdout


def _brotli_decompress(node: Path, compressed: bytes) -> bytes:
    proc = subprocess.run(
        [
            str(node),
            "-e",
            "const zlib=require('zlib');"
            "const chunks=[];"
            "process.stdin.on('data',c=>chunks.push(c));"
            "process.stdin.on('end',()=>process.stdout.write("
            "zlib.brotliDecompressSync(Buffer.concat(chunks))));",
        ],
        input=compressed,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        timeout=30,
    )
    if proc.returncode != 0:
        raise RuntimeError(proc.stderr.decode("utf-8", errors="replace"))
    return proc.stdout


def _make_dotnet_js(*, runtime_hash: str | None = None, native_hash: str | None = None) -> bytes:
    runtime_entry = {"name": "dotnet.runtime.5nc8i5dl74.js"}
    if runtime_hash is not None:
        runtime_entry["hash"] = runtime_hash
    native_entry = {"name": "dotnet.native.3m1syc232s.js"}
    if native_hash is not None:
        native_entry["hash"] = native_hash
    boot = {
        "mainAssemblyName": "NovaBrowser",
        "resources": {
            "hash": "sha256-bundlehash",
            "jsModuleNative": [native_entry],
            "jsModuleRuntime": [runtime_entry],
            "wasmNative": [{"name": "dotnet.native.q9q5kdmuoi.wasm", "hash": "sha256-wasmhash"}],
        },
    }
    return f"export const cfg = /*json-start*/{json.dumps(boot)}/*json-end*/;\n".encode("utf-8")


class WebBuild(unittest.TestCase):
    def setUp(self):
        scratch = tempfile.TemporaryDirectory()
        self.addCleanup(scratch.cleanup)
        self.work = Path(scratch.name).resolve()

    def test_web_content_selection(self):
        for expected in ("0", "1", "00", "01", "10", "11"):
            with self.subTest(expected=expected):
                staging = self.work / expected
                for slot, demand in zip(("p", "q"), expected):
                    folder = staging / slot
                    folder.mkdir(parents=True)
                    for name in ("catalog.json", "delivery.json", "startup.pack"):
                        (folder / name).touch()
                    if demand == "1":
                        (folder / "onDemand.pack").touch()
                self.assertEqual(web._demand_by_slot(staging), expected)
                (folder / "startup.pack").unlink()
                with self.assertRaisesRegex(ValueError, "startup.pack"):
                    web._demand_by_slot(staging)
        with self.assertRaisesRegex(ValueError, "delivery.json"):
            web._demand_by_slot(self.work)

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

    def test_strip_shipping_source_map_directives_rewrites_js_gz_and_br(self):
        node = _find_node()
        if node is None:
            self.skipTest("node executable required for Brotli round-trip test")
        app = self.work / "app"
        fw = app / "_framework"
        fw.mkdir(parents=True)
        dotnet_js = _make_dotnet_js()
        native_js = b"export function initNative() { return 1; }\n"
        clean_runtime_js = b"export function runtimeReady() { return true; }\n"
        dirty_runtime_js = clean_runtime_js + b"//# sourceMappingURL=dotnet.runtime.js.map\n"

        (fw / "dotnet.js").write_bytes(dotnet_js)
        (fw / "dotnet.native.3m1syc232s.js").write_bytes(native_js)
        rt = fw / "dotnet.runtime.5nc8i5dl74.js"
        rt.write_bytes(dirty_runtime_js)
        (fw / "dotnet.runtime.5nc8i5dl74.js.gz").write_bytes(gzip.compress(dirty_runtime_js))
        (fw / "dotnet.runtime.5nc8i5dl74.js.br").write_bytes(_brotli_compress(node, dirty_runtime_js))

        stripped = web._strip_shipping_source_map_directives(fw, node)
        self.assertEqual(stripped, ["dotnet.runtime.5nc8i5dl74.js"])
        self.assertEqual(rt.read_bytes(), clean_runtime_js)
        self.assertNotIn(b"sourceMappingURL", rt.read_bytes())

        gz_bytes = (fw / "dotnet.runtime.5nc8i5dl74.js.gz").read_bytes()
        self.assertEqual(gz_bytes[4:8], b"\x00\x00\x00\x00", "gzip mtime must be deterministic zero")
        self.assertEqual(gzip.decompress(gz_bytes), clean_runtime_js)

        br_bytes = (fw / "dotnet.runtime.5nc8i5dl74.js.br").read_bytes()
        self.assertEqual(_brotli_decompress(node, br_bytes), clean_runtime_js)

        self.assertEqual((fw / "dotnet.js").read_bytes(), dotnet_js)
        self.assertEqual((fw / "dotnet.native.3m1syc232s.js").read_bytes(), native_js)
        web._check_paths(app, [self.work], development=False)

        # Also verify block-comment directive stripping
        block_dirty = b"export const x = 1;\n/*# sourceMappingURL=dotnet.runtime.js.map */\n"
        rt.write_bytes(block_dirty)
        (fw / "dotnet.runtime.5nc8i5dl74.js.gz").write_bytes(gzip.compress(block_dirty))
        (fw / "dotnet.runtime.5nc8i5dl74.js.br").write_bytes(_brotli_compress(node, block_dirty))
        self.assertEqual(web._strip_shipping_source_map_directives(fw, node), ["dotnet.runtime.5nc8i5dl74.js"])
        self.assertEqual(rt.read_bytes(), b"export const x = 1;\n")
        self.assertEqual(gzip.decompress((fw / "dotnet.runtime.5nc8i5dl74.js.gz").read_bytes()), b"export const x = 1;\n")
        self.assertEqual(
            _brotli_decompress(node, (fw / "dotnet.runtime.5nc8i5dl74.js.br").read_bytes()),
            b"export const x = 1;\n",
        )

    def test_strip_shipping_source_map_directives_fails_closed_on_map_files_and_shipping_check(self):
        node = _find_node() or Path("node")
        app = self.work / "app_maps"
        fw = app / "_framework"
        fw.mkdir(parents=True)
        (fw / "dotnet.js").write_bytes(_make_dotnet_js())
        clean = b"export const ok = true;\n"
        dirty = clean + b"//# sourceMappingURL=dotnet.runtime.js.map\n"
        (fw / "dotnet.runtime.5nc8i5dl74.js").write_bytes(dirty)
        (fw / "dotnet.runtime.5nc8i5dl74.js.gz").write_bytes(gzip.compress(dirty))

        for map_name in ("dotnet.runtime.js.map", "dotnet.runtime.js.map.gz", "dotnet.runtime.js.map.br"):
            map_file = fw / map_name
            map_file.write_bytes(b"{}")
            with self.subTest(map_file=map_name):
                with self.assertRaisesRegex(ValueError, "source map file"):
                    web._strip_shipping_source_map_directives(fw, node)
            map_file.unlink()

        # Shipping _check_paths rejects unstripped sourceMappingURL in plain .js and .js.gz;
        # development _check_paths permits them.
        web._check_paths(app, [], development=True)
        with self.assertRaisesRegex(ValueError, "sourceMappingURL"):
            web._check_paths(app, [], development=False)
        (fw / "dotnet.runtime.5nc8i5dl74.js").write_bytes(clean)
        with self.assertRaisesRegex(ValueError, "sourceMappingURL"):
            web._check_paths(app, [], development=False)
        (fw / "dotnet.runtime.5nc8i5dl74.js.gz").write_bytes(gzip.compress(clean))
        web._check_paths(app, [], development=False)

        # Shipping _check_paths rejects any .map / .map.gz / .map.br even when JS files are clean.
        for map_name in ("dotnet.runtime.js.map", "dotnet.runtime.js.map.gz", "dotnet.runtime.js.map.br"):
            map_file = fw / map_name
            map_file.write_bytes(b"{}")
            with self.subTest(shipping_check_map_file=map_name):
                with self.assertRaisesRegex(ValueError, "source map file"):
                    web._check_paths(app, [], development=False)
                web._check_paths(app, [], development=True)
            map_file.unlink()
        web._check_paths(app, [], development=False)

    def test_strip_shipping_source_map_directives_fails_closed_on_hashed_runtime(self):
        node = _find_node() or Path("node")
        fw = self.work / "_framework_hashed"
        fw.mkdir(parents=True)
        dirty_rt = b"export function r() {}\n//# sourceMappingURL=dotnet.runtime.js.map\n"
        rt_path = fw / "dotnet.runtime.5nc8i5dl74.js"
        rt_path.write_bytes(dirty_rt)

        # Case 1: jsModuleRuntime entry declares an integrity hash
        (fw / "dotnet.js").write_bytes(_make_dotnet_js(runtime_hash="sha256-abc123"))
        with self.assertRaisesRegex(ValueError, "integrity hash"):
            web._strip_shipping_source_map_directives(fw, node)
        self.assertEqual(rt_path.read_bytes(), dirty_rt, "file must remain untouched on fail-closed")

        # Case 2: jsModuleNative declares an integrity hash and would be stripped
        rt_path.write_bytes(b"export function r() {}\n")
        dirty_native = b"export function n() {}\n//# sourceMappingURL=dotnet.native.js.map\n"
        native_path = fw / "dotnet.native.3m1syc232s.js"
        native_path.write_bytes(dirty_native)
        (fw / "dotnet.js").write_bytes(_make_dotnet_js(native_hash="sha256-def456"))
        with self.assertRaisesRegex(ValueError, "integrity hash"):
            web._strip_shipping_source_map_directives(fw, node)
        self.assertEqual(native_path.read_bytes(), dirty_native)

        # Case 3: missing embedded boot config in dotnet.js
        (fw / "dotnet.js").write_bytes(b"export const cfg = {};\n")
        with self.assertRaisesRegex(ValueError, "boot config"):
            web._strip_shipping_source_map_directives(fw, node)

    def test_build_strips_only_shipping_managed_and_never_mutates_publish(self):
        node = _find_node()
        if node is None:
            self.skipTest("node executable required for full managed build staging test")
        em = self.work / "emscripten"
        cache = self.work / "cache"
        dotnet_dir = self.work / "dotnet"
        feed = self.work / "feed"
        source = self.work / "source"
        sdk = self.work / "sdk"
        for folder in (em, cache, dotnet_dir, feed, source / "web", sdk / "language/share/NovaLanguage"):
            folder.mkdir(parents=True)
        dotnet = dotnet_dir / "dotnet.exe"
        dotnet.write_bytes(b"stub")
        build_id = "a" * 64
        lang_id = "b" * 64
        manifest = {
            "platform": "web",
            "callConvention": "cdecl",
            "abiVersion": 1,
            "buildId": lang_id,
            "haloVersion": 1,
            "functions": {"Api": {
                "postCompletion": ["u32", "const Request*", "u64"],
                "haloCreate": ["u32", "const Scope*", "const HaloDefinition*", "HaloToken*", "HaloResult*"],
            }},
        }
        (sdk / "language/share/NovaLanguage/manifest.json").write_text(json.dumps(manifest), encoding="utf-8")

        for rel, content in (
            ("graphics/dev/lib/libnova_graphics.a", b"gdev"),
            ("graphics/ship/lib/libnova_graphics.a", b"gship"),
            ("language/lib/libnova_language.a", b"lang"),
            ("ship/lib/libnova_halo.a", b"halo"),
            ("world/lib/libnova_world.a", b"world"),
            ("resources/lib/libnova_resources.a", b"res-dev"),
            ("resources/lib/libnova_world_resources.a", b"wres-dev"),
            ("resources/ship/lib/libnova_resources.a", b"res-ship"),
            ("resources/ship/lib/libnova_world_resources.a", b"wres-ship"),
            ("runtime/lib/libnova_runtime.a", b"rt"),
        ):
            p = sdk / rel
            p.parent.mkdir(parents=True, exist_ok=True)
            p.write_bytes(content)

        dirty_rt = b"export function runtimeReady() { return true; }\n//# sourceMappingURL=dotnet.runtime.js.map\n"
        dirty_rt_gz = gzip.compress(dirty_rt)
        dirty_rt_br = _brotli_compress(node, dirty_rt)
        real_run = subprocess.run

        for development in (True, False):
            tag = "dev" if development else "ship"
            work = self.work / f"work_{tag}"
            out = self.work / f"out_{tag}"
            work.mkdir()
            out.mkdir()
            (out / "p").mkdir()
            for name in ("delivery.json", "catalog.json", "startup.pack"):
                (out / "p" / name).touch()

            def fake_run(argv, **kwargs):
                if argv[0] == str(node) and len(argv) >= 2 and argv[1] == "-e":
                    return real_run(argv, **kwargs)
                if len(argv) >= 2 and argv[0] == "cmake" and argv[1] == "-G":
                    self.assertIn("-DNOVA_WEB_DEMAND_BY_SLOT=0", argv)
                    bdir = Path(argv[argv.index("-B") + 1])
                    bdir.mkdir(parents=True, exist_ok=True)
                    profile = "dev" if development else "ship"
                    res = "resources" if development else "resources/ship"
                    pkgs = [
                        lang_id,
                        *(
                            str(sdk / folder / "lib" / f"libnova_{name}.a")
                            for name, folder in (
                                ("graphics", "graphics/" + profile),
                                ("language", "language"),
                                ("halo", "ship"),
                                ("world_resources", res),
                                ("world", "world"),
                                ("resources", res),
                                ("runtime", "runtime"),
                            )
                        ),
                    ]
                    (bdir / "packages.txt").write_text("\n".join(pkgs), encoding="utf-8")
                    site = bdir / "site"
                    site.mkdir()
                    for name in ("index.html", "main.js", "bootstrap.js"):
                        (site / name).write_text("export const ok = true;\n", encoding="utf-8")
                    app_dir = bdir / "app"
                    header = app_dir / "obj/Release/net10.0/wasm/for-publish/wasm_m2n_invoke.g.h"
                    header.parent.mkdir(parents=True)
                    header.write_text('{"IIIII", wasm_invoke_iiiii},\n{"IIL", wasm_invoke_iil},\n', encoding="utf-8")
                    linkmap = "".join(
                        f" - a 10 libnova_{n}.a(o):(f)\n"
                        for n in ("runtime", "language", "halo", "world", "resources", "world_resources", "graphics", "web_bridge")
                    )
                    linkmap += "".join(
                        f" - a 10 {s}\n"
                        for s in ("NovaWebStart", "NovaWebState", "NovaWebInput", "NovaWebTick", "NovaWebStop", "NovaLangBind", "mono_wasm_invoke")
                    )
                    (app_dir / "nova.map").write_text(linkmap, encoding="utf-8")
                elif argv[0] == str(dotnet) and len(argv) >= 2 and argv[1] == "publish":
                    pub = Path(argv[argv.index("-o") + 1])
                    fw = pub / "wwwroot/_framework"
                    fw.mkdir(parents=True, exist_ok=True)
                    (fw / "dotnet.js").write_bytes(_make_dotnet_js())
                    (fw / "dotnet.native.q9q5kdmuoi.wasm").write_bytes(b"\x00asm\x01\x00\x00\x00")
                    (fw / "dotnet.runtime.5nc8i5dl74.js").write_bytes(dirty_rt)
                    (fw / "dotnet.runtime.5nc8i5dl74.js.gz").write_bytes(dirty_rt_gz)
                    (fw / "dotnet.runtime.5nc8i5dl74.js.br").write_bytes(dirty_rt_br)
                return subprocess.CompletedProcess(argv, 0)

            with self.subTest(development=development), mock.patch.object(web.subprocess, "run", side_effect=fake_run):
                web.build(
                    source=source,
                    sdk=sdk,
                    work=work,
                    output=out,
                    managed=True,
                    development=development,
                    build_id=build_id,
                    options={"jobs": 1, "emscripten": em, "cache": cache, "build_node": node, "dotnet": dotnet, "feed": feed},
                )

            pub_rt = work / "publish/wwwroot/_framework/dotnet.runtime.5nc8i5dl74.js"
            out_rt = out / "_framework/dotnet.runtime.5nc8i5dl74.js"
            out_gz = out / "_framework/dotnet.runtime.5nc8i5dl74.js.gz"
            out_br = out / "_framework/dotnet.runtime.5nc8i5dl74.js.br"
            # publish/ must NEVER be mutated in either profile
            self.assertEqual(pub_rt.read_bytes(), dirty_rt)
            if development:
                self.assertEqual(out_rt.read_bytes(), dirty_rt)
                self.assertEqual(out_gz.read_bytes(), dirty_rt_gz)
                self.assertEqual(out_br.read_bytes(), dirty_rt_br)
            else:
                expected = b"export function runtimeReady() { return true; }\n"
                self.assertEqual(out_rt.read_bytes(), expected)
                self.assertEqual(gzip.decompress(out_gz.read_bytes()), expected)
                self.assertEqual(_brotli_decompress(node, out_br.read_bytes()), expected)


if __name__ == "__main__":
    unittest.main()
