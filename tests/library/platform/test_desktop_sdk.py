"""SDK plan and archive member checks without requiring a compiler."""
from importlib.util import module_from_spec, spec_from_file_location
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch


def load_producer(path):
    # Both files have the same name. Discovery order must not pick the wrong one.
    spec = spec_from_file_location("desktop_sdk", path)
    module = module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


producer = load_producer(Path(__file__).with_name("build_desktop_sdk.py"))
public = load_producer(producer.ROOT / "tools/project_builder/build_desktop_sdk.py")


class DesktopPlanTests(unittest.TestCase):
    def test_public_sdk_uses_only_the_production_hooks_and_omits_halo_by_default(self):
        original = Path(producer.__file__).resolve().with_name("windows_sdk.cmake")
        for host in (None, Path("hostfxr")):
            with self.subTest(windows=bool(host)):
                expected = list(producer.components(Path("sdk"), host, no_halo=True))
                # The old script retains its forwarding hook for captured SDK builds.
                expected = [(name, source, [flag.replace(original.as_posix(), public.WINDOWS_HOOK.as_posix())
                                            for flag in flags]) for name, source, flags in expected]
                plan = list(public.components(Path("sdk"), host))
                self.assertEqual(plan, expected)
                for _, source, flags in plan:
                    self.assertIn(Path(source).parts[0], ("cmake", "engine"))
                    for flag in flags:
                        if flag.startswith("-DCMAKE_PROJECT_INCLUDE="):
                            hook = Path(flag.split("=", 1)[1])
                            self.assertTrue(hook.is_relative_to(public.HERE))
                            self.assertTrue(hook.is_file())

    def test_public_command_imports_with_only_production_tools(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            tools = root / "tools/project_builder"
            shutil.copytree(public.HERE / "nova_builder", tools / "nova_builder",
                            ignore=shutil.ignore_patterns("__pycache__"))
            entry = tools / "build_desktop_sdk.py"
            shutil.copyfile(public.__file__, entry)
            result = subprocess.run([sys.executable, "-I", "-B", "-S", entry, "--help"], cwd=root,
                                    capture_output=True, timeout=30)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertIn(b"--target", result.stdout)
            self.assertNotIn(b"--no-halo", result.stdout)

    def test_generic_sdk_omits_only_halo_and_keeps_release_profiles(self):
        for host in (None, Path("hostfxr")):
            old = list(producer.components(Path("sdk"), host))
            new = list(producer.components(Path("sdk"), host, no_halo=True))
            self.assertIn("ship", [name for name, _, _ in old])
            self.assertEqual([name for name, _, _ in new], [name for name, _, _ in old if name != "ship"])
            for name, source, flags in new:
                self.assertNotEqual(source, "tests/library/metadata")
                self.assertFalse(any("NovaHalo" in arg for arg in flags))
                self.assertEqual("-DNOVA_LANGUAGE_HALO=OFF" in flags, name == "language")
                if name not in ("language", "coreclr"):
                    self.assertIn((name, source, flags), old)

    @unittest.skipUnless(shutil.which("cmake"), "needs CMake script mode")
    def test_archive_preserves_basenames_order_and_duplicate_members(self):
        script = Path(producer.__file__).resolve().with_name("windows_sdk.cmake")
        with tempfile.TemporaryDirectory() as temp:
            work = Path(temp).resolve()
            inputs = []
            for index, name in enumerate(("pipeline.cpp.obj", "pipeline.cpp.obj", "coreclr.cpp.obj")):
                obj = work / f"源码 {index}" / name
                obj.parent.mkdir()
                obj.write_text(str(index), encoding="ascii")
                inputs.append(obj)
            # Capture lib.exe's exact arguments and the bytes selected by the real CMake script.
            ar = work / "archive stub.py"
            ar.write_text(
                "import json, sys\nfrom pathlib import Path\n"
                "assert sys.argv[1] == '/OUT:sample.lib'\n"
                "rows = [[n, Path(n).read_text()] for n in sys.argv[2:]]\n"
                "Path('args.json').write_text(json.dumps(rows))\n", encoding="ascii")
            with producer.cmake_work(work) as cwd:
                def run(*args):
                    return subprocess.run(["cmake", "-P", script, "--", sys.executable, ar, *args],
                                          cwd=cwd, capture_output=True, timeout=30)
                result = run("/OUT:sample.lib", *inputs, inputs[0])
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                captured = cwd / "args.json"
                expected = [[f"sample.lib.objects/{i}/{inputs[j].name}", str(j)]
                            for i, j in enumerate((0, 1, 2, 0), start=1)]
                self.assertEqual(json.loads(captured.read_bytes()), expected)
                captured.unlink()
                for args in (("/OUT:sample.lib",), (f"/OUT:{work / 'absolute.lib'}", inputs[0]),
                             ("/OUT:sample.lib", "/OUT:again.lib", inputs[0]),
                             ("/OUT:sample.lib", ar)):
                    with self.subTest(args=args):
                        self.assertNotEqual(run(*args).returncode, 0)
                        self.assertFalse(captured.exists())
            self.assertEqual([p.read_bytes() for p in inputs], [b"0", b"1", b"2"])

    def test_compiler_is_a_single_explicit_file_path(self):
        with tempfile.TemporaryDirectory() as work:
            compiler = Path(work) / "编译器 版本" / "cl.exe"
            compiler.parent.mkdir()
            compiler.touch()
            with patch.object(producer.shutil, "which", return_value=str(compiler)) as which:
                self.assertEqual(producer.msvc_compiler_flag(),
                                 f"-DCMAKE_CXX_COMPILER:FILEPATH={compiler.resolve().as_posix()}")
                which.assert_called_once_with("cl.exe")
            for value in (None, "a;b/cl.exe"):
                with patch.object(producer.shutil, "which", return_value=value), self.assertRaises(ValueError):
                    producer.msvc_compiler_flag()

    def test_deterministic_hooks_scoped_to_their_own_windows_components(self):
        hook = producer.ROOT / "tools/project_builder/nova_builder/library_runtime.cmake"
        components = Path(producer.__file__).resolve().with_name("windows_sdk.cmake")
        self.assertTrue(hook.is_file())
        self.assertTrue(components.is_file())
        for host in (None, Path("hostfxr")):
            for name, source, flags in producer.components(Path("sdk"), host):
                options = [arg for arg in flags if arg.startswith("-DCMAKE_PROJECT_INCLUDE=")]
                selected = hook if source == "cmake/library" else components
                with self.subTest(name=name, windows=bool(host)):
                    self.assertEqual(options, [f"-DCMAKE_PROJECT_INCLUDE={selected.as_posix()}"] if host else [])

    def test_windows_runtime_rejects_embedded_build_path_before_distribution(self):
        with tempfile.TemporaryDirectory() as work:
            runtime = Path(work) / "新 SDK/runtime"
            library = runtime / "lib/nova_runtime.lib"
            library.parent.mkdir(parents=True)
            for data in (b"runtime.obj\x00D:\\work\\runtime.cpp", b"CMakeFiles\\nova_runtime.dir\\E_\\src"):
                library.write_bytes(data)
                with self.subTest(data=data), self.assertRaisesRegex(ValueError, "sdk_absolute_path"):
                    producer.check_windows_runtime(runtime)
                self.assertEqual(library.read_bytes(), data)

    def test_resource_and_graphics_profiles(self):
        for host in (None, Path("hostfxr")):
            plan = {directory: flags for directory, _, flags in producer.components(Path("sdk"), host)}
            self.assertEqual("coreclr" in plan, host is not None)
            for tag, path, flag in (("dev", "resources", "OFF"), ("ship", "resources/ship", "ON")):
                self.assertIn("-DNOVA_RESOURCES_SHIPPING_STRIP=" + flag, plan[path])
                gfx = plan["graphics/" + tag]
                self.assertIn(f"-DNovaResources_DIR=sdk/{path}/lib/cmake/NovaResources", gfx)
                self.assertIn("-DNOVA_SHIPPING=" + flag, gfx)
                self.assertIn("-DNOVA_GRAPHICS_TRACE=OFF", gfx)
                self.assertIn("-DNOVA_GRAPHICS_TESTS=OFF", gfx)

    def test_incomplete_and_mixed_toolchains_rejected_before_write(self):
        with tempfile.TemporaryDirectory() as work:
            root = Path(work)
            for target, options in (("web", {}), ("windows", {}), ("windows", {"hostfxr": root, "cache": root}),
                                    ("web", {"emscripten": root, "cache": root})):
                with self.subTest(target=target, options=options), self.assertRaises(ValueError):
                    producer.build(target, root / "rejected", 1, **options)
            self.assertFalse((root / "rejected").exists())

    def test_never_build_inside_input_or_overwrite_existing_directory(self):
        with tempfile.TemporaryDirectory() as work:
            root = Path(work)
            with self.assertRaises(ValueError):
                producer.build("windows", root / "child", 1, hostfxr=root)
            with self.assertRaises(FileExistsError):
                producer.build("windows", root, 1, hostfxr=producer.ROOT)
            self.assertEqual(list(root.iterdir()), [])


if __name__ == "__main__":
    unittest.main()
