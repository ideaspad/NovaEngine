"""Exercise the container probes' cache setup without invoking any SDK tools."""
import importlib.util
import os
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch


ROOT = Path(__file__).resolve().parents[1]
PROBES = ("sust01_container_san", "harden_containers")
LIBC = Path("sysroot/lib/wasm32-emscripten/libc.a")


class ContainerEmCacheTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name).resolve()
        self.install = self.root / "emsdk/install"
        self.llvm = self.install / "bin"
        self.llvm.mkdir(parents=True)
        self.emxx = self.install / "emscripten/em++.bat"
        self.emxx.parent.mkdir()
        self.emxx.touch()
        self.config = self.root / ".emscripten"
        self.config.touch()
        self.cache = self.root / "inherited"
        self.files = {
            LIBC: b"libc",
            Path("sysroot_install.stamp"): b"stamp",
            Path("symbol_lists/symbols"): b"symbols",
        }
        for name, data in self.files.items():
            (self.cache / name).parent.mkdir(parents=True, exist_ok=True)
            (self.cache / name).write_bytes(data)

    def resolve_cache(self, probe, writable):
        spec = importlib.util.spec_from_file_location(probe, ROOT / "tests" / probe / "verify.py")
        module = importlib.util.module_from_spec(spec)
        with patch.object(sys, "dont_write_bytecode", True):
            spec.loader.exec_module(module)
        out = self.root / probe
        out.mkdir(exist_ok=True)
        env = {"NOVA_TOOLCHAIN_ROOT": str(self.root), "EM_CACHE": str(self.cache),
               "EM_CONFIG": str(self.config)}
        with patch.dict(os.environ, env, clear=True), \
                patch.object(module, "_is_writable_dir", return_value=writable), \
                patch.object(module, "DOTNET_EMSDK_CACHE", self.root / "empty"), \
                patch("shutil.which", return_value=str(self.emxx)):
            if probe == "sust01_container_san":
                resolved, _ = module.resolve_toolchain(out)
            else:
                resolved = module.build_env(out)
        return Path(resolved["EM_CACHE"])

    def test_inherited_fingerprint_is_owned_by_sdk(self):
        marker = self.cache / "sanity.txt"
        for probe in PROBES:
            for llvm in (self.llvm, self.root / "other-bin"):
                with self.subTest(probe=probe, llvm=llvm):
                    fingerprint = f"4.0.1|{llvm}|20.0".encode()
                    marker.write_bytes(fingerprint)
                    self.assertEqual(self.resolve_cache(probe, True), self.cache)
                    self.assertEqual(marker.read_bytes(), fingerprint)

    def test_readonly_seed_copies_marker_and_sysroot_verbatim(self):
        fingerprint = b"4.0.1|another-sdk|20.0\r\n"
        (self.cache / "sanity.txt").write_bytes(fingerprint)
        for probe in PROBES:
            with self.subTest(probe=probe):
                dest = self.resolve_cache(probe, False)
                self.assertEqual(dest, self.root / probe / "em_cache")
                for name, data in {**self.files, Path("sanity.txt"): fingerprint}.items():
                    self.assertEqual((self.cache / name).read_bytes(), data)
                    self.assertEqual((dest / name).read_bytes(), data)
