"""Exercise the installed-consumer drivers without requiring VS, Emscripten or a device."""
from contextlib import contextmanager
import importlib.util
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import patch


LIBRARY = Path(__file__).resolve().parents[1]
with patch.object(sys, "path", [str(LIBRARY.parents[1] / "tools/project_builder"), *sys.path]):
    from nova_builder import cmake_work


def driver(relative):
    path = LIBRARY / relative
    spec = importlib.util.spec_from_file_location("driver", path)
    module = importlib.util.module_from_spec(spec)
    # Several independent suites have a local run_isolated.py or verify.py.
    with patch.dict(sys.modules), patch.object(sys, "path", [str(path.parent), *sys.path]):
        for name in ("run_isolated", "verify", "signatures"):
            sys.modules.pop(name, None)
        spec.loader.exec_module(module)
    return module


@contextmanager
def windows_work(root):
    # Reproduce Windows path selection without changing pathlib on POSIX.
    with patch.object(cmake_work, "os", SimpleNamespace(name="nt")), \
            patch.object(tempfile, "gettempdir", return_value=str(root)):
        yield


class InstalledDriverTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name).resolve()
        self.work = self.root / "重定位 SDK Web"
        self.work.mkdir()
        self.cache = self.root / "缓存"
        (self.cache / "sysroot/include").mkdir(parents=True)
        (self.cache / "marker").write_bytes(b"original")

    def test_windows_cmake_failure_cleans_scratch_and_leaves_consumer_cwd(self):
        embed = driver("embed/run_isolated.py")
        with patch.object(embed, "toolchain", return_value={"PATH": ""}):
            run = embed.Run(self.work)
        with windows_work(self.root), patch.object(subprocess, "run") as process:
            process.return_value = subprocess.CompletedProcess([], 1, b"missing header")
            with self.assertRaisesRegex(RuntimeError, "command failed"):
                run("reject", "cmake", "-S", self.work, "-B", self.work / "build")
            scratch = process.call_args.kwargs["cwd"]
            self.assertTrue(str(scratch).isascii())
            self.assertFalse(scratch.exists())
            process.return_value = subprocess.CompletedProcess([], 0, b"ok")
            run("recover", "cmake.exe", "--build", self.work / "build")
            run("execute", "consumer")
            self.assertEqual(process.call_args.kwargs["cwd"], self.work)
        records = [json.loads(line) for line in (self.work / "commands.jsonl").read_text().splitlines()]
        self.assertEqual([item["exit"] for item in records], [1, 0, 0])
        self.assertEqual(records[0]["cwd"], str(scratch))
        self.assertEqual(records[1]["argv"][-1], str(self.work / "build"))

    def test_wasm_retains_one_private_sysroot_across_build_and_retry(self):
        web = driver("resources/run_web.py")
        compiler = self.root / ("em++.bat" if os.name == "nt" else "em++")
        compiler.touch()
        toolchain = self.root / "cmake/Modules/Platform/Emscripten.cmake"
        toolchain.parent.mkdir(parents=True)
        toolchain.touch()
        args = SimpleNamespace(out=self.work, cache=self.cache, emscripten=self.root, node=compiler)
        with windows_work(self.root), patch.object(web.shutil, "which", return_value=str(compiler)), \
                patch.object(subprocess, "run") as process:
            process.return_value = subprocess.CompletedProcess([], 0, b"ok")
            tools = web.WasmBuild(args)
            self.addCleanup(tools.close)
            private = Path(tools.env["EM_CACHE"])
            self.assertTrue(str(private).isascii())
            self.assertEqual((private / "marker").read_bytes(), b"original")
            (private / "marker").write_bytes(b"updated")
            process.return_value = subprocess.CompletedProcess([], 1, b"rejected")
            with self.assertRaisesRegex(RuntimeError, "rejected"):
                tools.run("reject", "cmake", "-B", self.work / "build")
            process.return_value = subprocess.CompletedProcess([], 0, b"ok")
            tools.run("recover", "cmake", "-B", self.work / "build")
            tools.run("build", "cmake", "--build", self.work / "build")
            for call in process.call_args_list[-3:]:
                self.assertEqual(call.kwargs["cwd"], private.parent)
                self.assertEqual(call.kwargs["env"]["EM_CACHE"], str(private))
            tools.run("node-site", "node", cwd=self.work / "site")
            self.assertEqual(process.call_args.kwargs["cwd"], self.work / "site")
            tools.close()
        self.assertFalse(private.exists())
        self.assertEqual((self.cache / "marker").read_bytes(), b"original")

    def test_wasm_setup_failure_does_not_leave_a_workspace(self):
        web = driver("resources/run_web.py")
        args = SimpleNamespace(out=self.work, cache=self.cache, emscripten=self.root, node=self.root / "node")
        with windows_work(self.root), patch.object(web.shutil, "which", return_value=None):
            with self.assertRaisesRegex(RuntimeError, "missing cmake"):
                web.WasmBuild(args)
            self.assertEqual(list(self.root.glob("nova-cmake-*")), [])

    def test_language_cache_uses_scratch_and_keeps_managed_output(self):
        language = driver("language/web/run_web.py")
        args = SimpleNamespace(work=self.work, cache=self.cache, emscripten=self.root, build_node=self.root / "node")
        with windows_work(self.root), language.cmake_work(self.work, cache=self.cache) as scratch:
            env = language.setup(args, scratch)
            self.assertEqual(Path(env["EM_CACHE"]), scratch / "cache")
            self.assertEqual(Path(env["NUGET_PACKAGES"]), self.work / "packages")
            self.assertEqual(Path(env["DOTNET_CLI_HOME"]), self.work / "home")
        self.assertFalse(scratch.exists())
        self.assertTrue((self.work / "home").is_dir())

    def test_detached_consumer_restores_after_failure_without_checkout(self):
        source = self.root / "独立消费者"
        source.mkdir()
        for name in ("run_web.py", "signatures.py", "verify.py"):
            shutil.copyfile(LIBRARY / "language/web" / name, source / name)
        language = driver(source / "run_web.py")
        with patch.object(language, "os", SimpleNamespace(name="nt")), \
                patch.object(tempfile, "gettempdir", return_value=str(self.cache)):
            with self.assertRaisesRegex(RuntimeError, "failed publish"):
                with language.cmake_work(self.work, cache=self.cache) as scratch:
                    self.assertTrue(str(scratch).isascii())
                    self.assertFalse(scratch.is_relative_to(self.cache))
                    raise RuntimeError("failed publish")
            self.assertFalse(scratch.exists())
            with language.cmake_work(self.work, cache=self.cache) as recovered:
                self.assertTrue(recovered.is_dir())
        self.assertFalse(recovered.exists())


if __name__ == "__main__":
    unittest.main()
