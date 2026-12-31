"""Small offline regressions for distribution. No SDK or GPU required."""
import json
from pathlib import Path
import tempfile
import unittest

import distribution as audit


class V07DistributionTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory(prefix="nova-v07-")
        self.addCleanup(temp.cleanup)
        self.folder = Path(temp.name).resolve()

    def test_dev_markers_and_recovery(self):
        shared = b'--play\0"sourceMap"\0"sources.json"\0NovaGraphicsOwnsCanvas\0'
        for marker in audit.FORBIDDEN:
            for encoding in ("utf-8", "utf-16le"):
                with self.subTest(marker=marker, encoding=encoding):
                    with self.assertRaisesRegex(ValueError, "development marker"):
                        audit.reject_controls(shared + marker.swapcase().encode(encoding), "fixture")
                    audit.reject_controls(shared, "fixture")

    def test_reject_private_or_duplicate_link_inputs(self):
        for windows in (False, True):
            obj = "cmakefiles/app.dir/app.cpp." + ("obj" if windows else "o")
            lib = "c:/test folder/sdk/lib/" + ("nova_world.lib" if windows else "libnova_world.a")
            link = ("link.exe /nologo " if windows else "em++.bat ") + obj + ' "' + lib + '"'
            link += " kernel32.lib /implib:nova_trace_app.lib" if windows else " -Wl,-Map=nova_trace_app.map"
            for token in ("other.a", '"private input.LIB"', "extra.cpp.obj", "extra.cpp.o",
                          "-lprivate", "@args", "/DEFAULTLIB:private", "-Wl,--whole-archive",
                          f'"{lib}"', obj):
                with self.subTest(windows=windows, token=token):
                    with self.assertRaises(ValueError):
                        audit.link_inputs(link + " " + token, windows, [lib], [obj])
                    audit.link_inputs(link, windows, [lib], [obj])

    def test_linker_wrapper(self):
        obj = "app.o"
        text = r'C:\Windows\cmd.exe /C "cd . && "C:\tool chain\em++.bat" app.o && cd ."'
        with self.assertRaisesRegex(ValueError, "wrapper"):
            audit.link_inputs(text + " unchanged.a", False, [], [obj])
        audit.link_inputs(text, False, [], [obj])

    def test_compile_output_must_stay_inside_origin_and_match_link(self):
        root = "e:/中文 验证/build-ship"
        for suffix in (".obj", ".o"):
            obj = "CMakeFiles/nova_trace_app.dir/app.cpp" + suffix
            for output in (obj, root + "/" + obj, obj.replace("/", "\\")):
                observed = audit.object_path(output, root)
                self.assertEqual(observed, obj.lower())
                audit.link_inputs("link " + obj, suffix == ".obj", [], [observed])
                with self.assertRaisesRegex(ValueError, "unexpected linked object"):
                    audit.link_inputs("link other" + suffix, suffix == ".obj", [], [observed])
            for bad in ("../", root + "/../", "c:/", "d:", "/", "//server/", "a//", r"a\.." + "\\"):
                with self.subTest(bad=bad), self.assertRaisesRegex(ValueError, "bad compilation output"):
                    audit.object_path(bad + obj, root)

    def test_ambiguous_json(self):
        for bad in (b'{"asset":{"key":"a","key":"b"}}', b'{"cost":NaN}', b'{"cost":Infinity}'):
            with self.assertRaises(ValueError):
                audit.parse(bad)
        self.assertEqual(audit.parse(b'{"cost":1}'), {"cost": 1})

    def test_source_identity_across_individually_pinned_inputs(self):
        name = "tests/library/trace/app.cpp"
        extension = "tests/library/trace/updates/game.cpp"
        for path in ("project/" + name, "project/" + extension, "shipping/" + name):
            file = self.folder / path
            file.parent.mkdir(parents=True, exist_ok=True)
            file.write_bytes(b"shared")

        def check(changed):
            (self.folder / "shipping" / name).write_bytes(changed)
            inputs = {"manifest": "pin", "sdk": {}, "application": audit.tree(self.folder / "project"),
                      "shipping": audit.tree(self.folder / "shipping")}
            raw = json.dumps(inputs).encode()
            (self.folder / "inputs.json").write_bytes(raw)
            receipt = {"inputs": audit.sha(raw), "sdk": "pin"}
            return audit.source_pair(self.folder, receipt, False, {})

        with self.assertRaisesRegex(ValueError, "different dev/ship"):
            check(b"different")
        self.assertEqual(set(check(b"shared")["ship"]), {name})

    def test_authored_paths_in_rehashed_content(self):
        mapping = {"assets": {"01": {"path": "art/Blade.png", "declaredAt": "art/Blade.png.meta"}}}
        catalog = self.folder / "catalog.json"

        def check(data):
            catalog.write_bytes(data)
            audit.check_content(self.folder, {catalog.name: audit.sha(data)}, mapping)

        for data in (br'{"field":"A\u0052t/blade.png"}', br'{"path":"art\\blade.png.meta"}',
                     br'{"src":"art\/blade.png"}', br'{"nested":{"s\u006FurceMap":{}}}',
                     br'{"foo":{"declaredAt":"another.json"}}'):
            with self.subTest(body=data), self.assertRaises(ValueError):
                check(data)
            check(b'{"key":"game:gear/blade","field":"nodes[0].image","source":"nova.project.json"}')

    def test_web_page_and_plan(self):
        runner = self.folder / "runner.py"
        runner.write_text("PAGE = '<a>/*CONTROL*/</a>'\nraise Exception('never execute')\n", encoding="utf-8")
        page = self.folder / "index.html"
        plan = self.folder / "plan.json"

        def check():
            return audit.check_web(self.folder, runner, {}, {}, ["--play"])

        plan.write_bytes(b'{"argv":["--play"],"files":{},"artifacts":{}}')
        page.write_bytes(b"<a>NovaReceive()</a>")
        with self.assertRaisesRegex(ValueError, "Web page"):
            check()
        page.write_bytes(b"<a></a>")
        self.assertEqual(set(check()), {"index.html", "plan.json"})
        plan.write_bytes(b'{"argv":["--update"],"files":{},"artifacts":{}}')
        with self.assertRaisesRegex(ValueError, "Web plan"):
            check()
        plan.write_bytes(b'{"argv":["--play"],"files":{},"artifacts":{}}')
        self.assertEqual(set(check()), {"index.html", "plan.json"})

    def test_nested_sidecar_is_visible(self):
        (self.folder / "data").mkdir()
        file = self.folder / "data" / "sources.json"
        file.write_bytes(b"{}")
        self.assertIn("data/sources.json", audit.tree(self.folder))
        file.unlink()
        self.assertEqual(audit.tree(self.folder), {})


if __name__ == "__main__":
    unittest.main()
