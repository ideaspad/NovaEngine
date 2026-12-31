"""Exercise real installed package configs on the Windows CMake abort reproducer."""
from contextlib import chdir, nullcontext
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[3]
sys.path[:0] = [str(ROOT / "tools/project_builder"), str(ROOT / "tools/asset_baker")]
try:
    from nova_builder import cmake_work, library_export
finally:
    del sys.path[:2]


class CMakeWorkspaceTests(unittest.TestCase):
    def test_relative_web_cache_resolved_before_switching_to_build_directory(self):
        with tempfile.TemporaryDirectory() as tmp:
            work = Path(tmp).resolve()
            for name in ("cache with spaces", "中文 缓存"):
                src = work / name
                (src / "sysroot").mkdir(parents=True)
                (src / "sysroot" / "stamp").write_bytes(b"pinned")
                with chdir(work), patch.object(library_export, "_compile_in") as invoke, patch.dict(
                        os.environ, EM_CACHE=name):
                    def check(*args):
                        cache = Path(args[-2]["EM_CACHE"])
                        self.assertTrue(cache.is_absolute())
                        self.assertEqual((cache / "sysroot" / "stamp").read_bytes(), b"pinned")
                        if os.name == "nt":
                            self.assertTrue(str(cache).isascii())
                    invoke.side_effect = check
                    library_export._compile(work, None, "web", None, None, Path("toolchain"))
                    invoke.assert_called_once()
                    self.assertEqual(os.environ["EM_CACHE"], name)
                self.assertTrue((src / "sysroot" / "stamp").is_file())

    def test_safe_paths_are_used_directly(self):
        work = Path("work with space")
        with cmake_work.cmake_work(work, cache=Path("cache")) as cwd:
            self.assertEqual(cwd, work)

    def test_disposable_workspace_avoids_cache_and_cleans_up_on_failure(self):
        with tempfile.TemporaryDirectory() as tmp:
            base = Path(tmp).resolve()
            cache = base / "缓存"
            work = base / "重定位 SDK"
            cache.mkdir()
            work.mkdir()
            marker = cache / "source"
            marker.write_bytes(b"keep")
            # Reproduce a Unicode TEMP on Windows, including in POSIX CI.
            with patch.object(cmake_work, "os") as os_module, patch.object(
                    tempfile, "gettempdir", return_value=str(cache)):
                os_module.name = "nt"
                with self.assertRaisesRegex(RuntimeError, "compiler failed"):
                    with cmake_work.cmake_work(work, cache=cache) as cwd:
                        self.assertTrue(str(cwd).isascii())
                        self.assertFalse(cwd.is_relative_to(cache))
                        (cwd / "scratch").touch()
                        raise RuntimeError("compiler failed")
            self.assertFalse(cwd.exists())
            self.assertEqual(marker.read_bytes(), b"keep")
            self.assertEqual(list(work.iterdir()), [])

    def test_tool_root_without_symlink_privilege_cleans_copy_and_preserves_inputs(self):
        with tempfile.TemporaryDirectory() as tmp:
            base = Path(tmp).resolve()
            tools = base / "中文 NDK"
            tools.mkdir()
            (tools / "linker").write_bytes(b"tool")
            work = base / "用户 项目"
            work.mkdir()
            with patch.object(cmake_work, "os") as system, patch.object(
                    Path, "symlink_to", side_effect=PermissionError) as create_link:
                system.name = "nt"
                with self.assertRaisesRegex(RuntimeError, "configure failed"):
                    with cmake_work.cmake_tool_root(work, tools) as local:
                        self.assertTrue(str(local).isascii())
                        self.assertEqual((local / "linker").read_bytes(), b"tool")
                        (local / "linker").write_bytes(b"copy")
                        raise RuntimeError("configure failed")
                create_link.assert_called_once()
            self.assertFalse(local.exists())
            self.assertEqual((tools / "linker").read_bytes(), b"tool")
            self.assertFalse(list(work.iterdir()))

    def test_tool_root_directly_usable_without_staging(self):
        tools = Path("NDK with spaces")
        with cmake_work.cmake_tool_root(Path("out"), tools) as root:
            self.assertEqual(root, tools)


@unittest.skipUnless(all(shutil.which(tool) for tool in ("cmake", "ctest", "ninja"))
                     and shutil.which("cl.exe" if os.name == "nt" else "c++"),
                     "requires a C++ developer shell with CMake, CTest and Ninja")
class InstalledPackageTests(unittest.TestCase):
    def command(self, *args, reject=None):
        # Deliberately bypass the Python cwd workaround. A user running CMake
        # directly must reach project() and the installed package checks.
        result = subprocess.run(list(map(str, args)), cwd=self.root, env=self.env, timeout=180,
                                stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                encoding="utf-8", errors="replace")
        if reject is None:
            self.assertEqual(result.returncode, 0, result.stdout)
        else:
            self.assertEqual(result.returncode, 1, result.stdout)
            self.assertIn(reject, result.stdout)
        return result.stdout

    def configure(self, source, name, *options, reject=None):
        build = self.root / name
        self.command("cmake", "-G", "Ninja", "-S", ROOT / source, "-B", build,
                     "-DCMAKE_BUILD_TYPE=Release", "-DCMAKE_INSTALL_LIBDIR=lib",
                     "-DCMAKE_FIND_USE_PACKAGE_REGISTRY=OFF", "-DCMAKE_FIND_USE_SYSTEM_PACKAGE_REGISTRY=OFF",
                     *options, reject=reject)
        return build

    @unittest.skipUnless(os.name == "nt", "Windows Ninja mixed-language discovery")
    def test_direct_root_configure_restores_find_policy_after_both_languages(self):
        with tempfile.TemporaryDirectory() as tmp:
            self.root = Path(tmp).resolve() / "重定位 SDK"
            self.root.mkdir()
            self.env = dict(os.environ, VSLANG="1033")
            for key in ("CC", "CXX", "CMAKE_TOOLCHAIN_FILE"):
                self.env.pop(key, None)
            # The second language repeats an already cached linker lookup.
            # At the end of configuration the project's normal policy must
            # apply again, including on a second pass through the same tree.
            hook = self.root / "策略 检查.cmake"
            hook.write_text(
                'cmake_language(DEFER CALL cmake_policy GET CMP0125 policy_after_project)\n'
                'cmake_language(DEFER CALL file WRITE "${CMAKE_BINARY_DIR}/observed.txt"\n'
                '    "${policy_after_project}|${CMAKE_C_COMPILER_ID}|${CMAKE_CXX_COMPILER_ID}")\n',
                encoding="utf-8")
            for _ in range(2):
                build = self.configure(".", "根 工程", f"-DCMAKE_PROJECT_INCLUDE={hook.as_posix()}")
                observed = build / "observed.txt"
                policy, cc, cxx = observed.read_text(encoding="utf-8").split("|")
                self.assertEqual(policy, "NEW")
                self.assertTrue(cc and cxx)
                observed.unlink()
            self.command("cmake", "--build", build, "--target", "nova_foundation_tests", "--parallel", "2")
            self.command("ctest", "--test-dir", build, "-R", "^nova_foundation_tests$",
                         "--no-tests=error", "--output-on-failure")

    @unittest.skipUnless(os.name == "nt", "Windows x64 deterministic archive producer")
    def test_deterministic_runtime_accepts_ninja_check_but_rejects_private_tests(self):
        with tempfile.TemporaryDirectory() as tmp:
            self.root = Path(tmp).resolve() / "可复现 构建"
            self.root.mkdir()
            self.env = dict(os.environ, VSLANG="1033")
            for key in ("CMAKE_TOOLCHAIN_FILE", "CXX"):
                self.env.pop(key, None)
            hook = ROOT / "tools/project_builder/nova_builder/library_runtime.cmake"
            option = f"-DCMAKE_PROJECT_INCLUDE={hook.as_posix()}"
            outputs = []
            for name in ("本地 安装", "异地 安装"):
                build = self.configure("cmake/library", name, option)
                self.command("cmake", "--build", build)
                self.assertIn("runtime.hpp", self.command("ninja", "-C", build, "-t", "deps"))
                outputs.append((build / "nova_runtime.lib").read_bytes())
            self.assertEqual(*outputs)
            self.configure("cmake/library", "带有测试", option, "-DNOVA_RUNTIME_TESTS=ON",
                           reject="Expected only nova_runtime")

    def test_detached_consumer_needs_no_checkout_or_compiler_hook(self):
        # An external project's project() runs before any installed config.
        # Exercise it unmodified, including its own compiler discovery.
        with tempfile.TemporaryDirectory() as tmp:
            self.root = Path(tmp).resolve() / "重定位 SDK"
            self.root.mkdir()
            self.env = dict(os.environ, VSLANG="1033")
            for key in ("CMAKE_PREFIX_PATH", "CMAKE_TOOLCHAIN_FILE", "CXX", "DESTDIR"):
                self.env.pop(key, None)
            sdk = self.root / "独立 安装"
            provider = self.configure("cmake/library", "producer")
            self.command("cmake", "--build", provider)
            self.command("cmake", "--install", provider, "--prefix", sdk)
            if os.name == "nt":
                probe = self.configure("probes/library_managed/windows", "传输 探针",
                                       f"-DNovaRuntime_DIR={sdk / 'lib/cmake/NovaRuntime'}")
                self.command("cmake", "--build", probe, "--target", "nova_transport")
            consumer = self.root / "外部 工程"
            consumer.mkdir()
            for name in ("main.cpp", "CMakeLists.txt"):
                shutil.copyfile(ROOT / "tests/library/embed" / name, consumer / name)

            match = re.search(r"cmake version (\d+)\.(\d+)", self.command("cmake", "--version"))
            self.assertIsNotNone(match)
            legacy = os.name == "nt" and tuple(map(int, match.groups())) < (4, 3)
            build = self.root / "应用 构建"
            with (cmake_work.cmake_work(self.root) if legacy else nullcontext(self.root)) as cwd:
                # Equivalent to using a separate working directory from a
                # shell. The source, build and installed prefixes stay put.
                launch = ["cmake", "-E", "chdir", cwd] if legacy else []
                self.command(*launch, "cmake", "-G", "Ninja", "-S", consumer, "-B", build,
                             "-DCMAKE_BUILD_TYPE=Release", f"-DNovaRuntime_DIR={sdk / 'lib/cmake/NovaRuntime'}")
                self.command(*launch, "cmake", "--build", build)
                self.command(*launch, "ctest", "--test-dir", build, "--no-tests=error", "--output-on-failure")

                if os.name == "nt" and shutil.which("cl.exe"):
                    # Preserve the unmodified consumer above. Migrate its existing
                    # Ninja graph with a standalone, project-scoped helper.
                    helper = consumer / "NovaMsvcIncludes.cmake"
                    shutil.copyfile(ROOT / "cmake" / helper.name, helper)
                    self.command(*launch, "cmake", "-S", consumer, "-B", build,
                                 f"-DCMAKE_PROJECT_NovaEmbed_INCLUDE:FILEPATH={helper.as_posix()}")
                    self.command(*launch, "cmake", "--build", build)
                    for directory in (provider, build):
                        deps = self.command("ninja", "-C", directory, "-t", "deps")
                        self.assertIn("runtime.hpp", deps)
                    header = sdk / "include/nova/runtime.hpp"
                    saved = header.read_bytes()
                    try:
                        header.write_bytes(saved + b"\n#error NOVA_CHANGED_INSTALLED_HEADER\n")
                        self.command(*launch, "cmake", "--build", build, reject="NOVA_CHANGED_INSTALLED_HEADER")
                    finally:
                        header.write_bytes(saved)
                    self.command(*launch, "cmake", "--build", build)
                    self.command(*launch, "ctest", "--test-dir", build, "--no-tests=error", "--output-on-failure")

    @unittest.skipUnless(os.name == "nt", "Windows Ninja compiler discovery")
    def test_direct_ninja_prefers_explicit_compilers_and_preserves_cxx_options(self):
        with tempfile.TemporaryDirectory() as tmp:
            self.root = Path(tmp).resolve() / "重定位 SDK"
            self.root.mkdir()
            self.env = dict(os.environ, VSLANG="1033")
            self.env.pop("CMAKE_TOOLCHAIN_FILE", None)
            cl = Path(shutil.which("cl.exe")).resolve()
            forced = self.root / "强制 头.hpp"
            forced.write_text("#ifndef NOVA_USER\n#error Missing explicit user flags\n#endif\n", "ascii")
            self.env["CXX"] = f'"{cl}" /DNOVA_CHECK_OPTION /FI"{forced}"'
            for number in (1, 2):
                build = self.configure("cmake/library", "args", f"-DCMAKE_CXX_FLAGS:STRING=/DNOVA_USER={number}")
                log = self.command("cmake", "--build", build, "--verbose")
                self.assertEqual(log.count("/DNOVA_CHECK_OPTION"), 1)
                self.assertIn(f"/DNOVA_USER={number}", log)
                self.assertIn(str(forced), log)

            self.env["CXX"] = "missing-nova-compiler.exe"
            self.configure("cmake/library", "missing", reject="compiler selected by CXX")
            for candidate, name in ((self.root, "directory"), (self.root / "missing.exe", "not-found")):
                self.configure("cmake/library", name, f"-DCMAKE_CXX_COMPILER:FILEPATH={candidate.as_posix()}",
                               reject="Invalid CMAKE_CXX_COMPILER")
            self.configure("cmake/library", "pinned", f"-DCMAKE_CXX_COMPILER:FILEPATH={cl.as_posix()}")
            toolchain = self.root / "指定 工具.cmake"
            toolchain.write_text(f'set(CMAKE_CXX_COMPILER "{cl.as_posix()}" CACHE FILEPATH "toolchain")\n'
                                 'set(NOVA_USER_TOOLCHAIN ON CACHE BOOL "")\n', encoding="utf-8")
            for source in ("arg", "before", "env"):
                if source == "env":
                    self.env["CMAKE_TOOLCHAIN_FILE"] = str(toolchain)
                if source == "before":
                    options = [f"-DCMAKE_PROJECT_NovaRuntime_INCLUDE_BEFORE={toolchain.as_posix()}"]
                else:
                    options = [f"-DCMAKE_TOOLCHAIN_FILE={toolchain.as_posix()}"] if source == "arg" else []
                configured = self.configure("cmake/library", "tool-" + source, *options)
                self.assertIn("NOVA_USER_TOOLCHAIN:BOOL=ON", (configured / "CMakeCache.txt").read_text("utf-8"))
            self.env.pop("CXX")
            toolchain.write_text('set(CMAKE_SYSTEM_NAME Windows)\n', encoding="utf-8")
            default = self.configure("cmake/library", "tool-auto")
            self.command("cmake", "--build", default)

    def test_import_recovery_and_install_conflict_in_unicode_prefix(self):
        with tempfile.TemporaryDirectory() as tmp:
            self.root = Path(tmp).resolve() / "重定位 SDK 工作区"
            self.root.mkdir()
            self.env = dict(os.environ, VSLANG="1033")
            for key in ("CMAKE_PREFIX_PATH", "CMAKE_TOOLCHAIN_FILE", "DESTDIR", "CXX"):
                self.env.pop(key, None)
            original = self.root / "原始 安装"
            sdk = self.root / "重定位 SDK"
            second = self.root / "重定位 SDK 2"
            for source, name in (("cmake/library", "runtime"), ("engine/extension/package", "modules"),
                                 ("engine/reflection/package", "metadata")):
                build = self.configure(source, name, f"-DCMAKE_PREFIX_PATH={original.as_posix()}")
                self.command("cmake", "--build", build, "--parallel", "2")
                if os.name == "nt" and shutil.which("cl.exe") and name != "metadata":
                    # NovaMetadata installs headers only. The other two
                    # producers compile the Runtime and Services archives.
                    header = "runtime.hpp" if name == "runtime" else "services.hpp"
                    self.assertIn(header, self.command("ninja", "-C", build, "-t", "deps"))
                self.command("cmake", "--install", build, "--prefix", original)
            original.rename(sdk)
            shutil.copytree(sdk, second)
            project = "tests/library/trace/packages"
            self.configure(project, "same", f"-DA={sdk}", f"-DB={sdk}/../{sdk.name}",
                           reject="Two different SDK roots are required")
            consumer = self.configure(project, "consumer", f"-DA={sdk}", f"-DB={second}")
            self.command("cmake", "--build", consumer, "--parallel", "2")
            if os.name == "nt" and shutil.which("cl.exe"):
                self.assertIn("runtime.hpp", self.command("ninja", "-C", consumer, "-t", "deps"))
            self.command("ctest", "--test-dir", consumer, "--no-tests=error", "--output-on-failure")

            build = self.configure("engine/scene/library", "world", f"-DCMAKE_PREFIX_PATH={sdk.as_posix()}")
            self.command("cmake", "--build", build, "--parallel", "2")
            if os.name == "nt" and shutil.which("cl.exe"):
                self.assertIn("world.hpp", self.command("ninja", "-C", build, "-t", "deps"))
            prefix = self.root / "重定位 SDK 世界"
            self.command("cmake", "--install", build, "--prefix", prefix)
            before = {p: p.read_bytes() for p in prefix.rglob("*") if p.is_file()}
            self.assertTrue(before)
            self.command("cmake", "--install", build, "--prefix", prefix,
                         reject="NovaWorld installation conflict")
            self.assertEqual({p: p.read_bytes() for p in prefix.rglob("*") if p.is_file()}, before)


if __name__ == "__main__":
    unittest.main()
