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
        self.config = self.root / "emsdk/.emscripten"
        self.config.touch()
        self.cache = self.root / "inherited"
        self.files = {
            LIBC: b"libc",
            Path("sysroot_install.stamp"): b"stamp",
            Path("symbol_lists/symbols"): b"symbols",
        }
        self._populate_cache(self.cache, self.files)

    @staticmethod
    def _populate_cache(target: Path, files: dict[Path, bytes]) -> None:
        for name, data in files.items():
            (target / name).parent.mkdir(parents=True, exist_ok=True)
            (target / name).write_bytes(data)

    @staticmethod
    def _load_probe(probe: str):
        spec = importlib.util.spec_from_file_location(probe, ROOT / "tests" / probe / "verify.py")
        module = importlib.util.module_from_spec(spec)
        with patch.object(sys, "dont_write_bytecode", True):
            spec.loader.exec_module(module)
        return module

    def resolve_env(
        self,
        probe: str,
        writable: bool,
        *,
        env_override: dict[str, str] | None = None,
        dotnet_cache: Path | None = None,
        dotnet_base: Path | None = None,
        which_fn=None,
        out_name: str | None = None,
    ) -> tuple[dict[str, str], Path]:
        module = self._load_probe(probe)
        out = self.root / (out_name or probe)
        out.mkdir(parents=True, exist_ok=True)
        env = {
            "NOVA_TOOLCHAIN_ROOT": str(self.root),
            "EM_CACHE": str(self.cache),
            "EM_CONFIG": str(self.config),
        }
        if env_override is not None:
            env = dict(env_override)
        which_mock = which_fn if which_fn is not None else (lambda name, path=None: str(self.emxx))
        dotnet_cache_path = dotnet_cache if dotnet_cache is not None else (self.root / "empty_dotnet_cache")
        dotnet_base_path = dotnet_base if dotnet_base is not None else (self.root / "empty_dotnet_base")
        with patch.dict(os.environ, env, clear=True), \
                patch.object(module, "_is_writable_dir", return_value=writable), \
                patch.object(module, "DOTNET_EMSDK_CACHE", dotnet_cache_path), \
                patch.object(module, "DOTNET_EMSDK_BASE", dotnet_base_path), \
                patch("shutil.which", side_effect=which_mock):
            if probe == "sust01_container_san":
                resolved, _ = module.resolve_toolchain(out)
            else:
                resolved = module.build_env(out)
        return resolved, out

    def resolve_cache(self, probe, writable):
        resolved, _ = self.resolve_env(probe, writable)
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

    def test_in_repo_writable_em_cache_is_rejected(self):
        in_repo = ROOT / "tests"
        for probe in PROBES:
            with self.subTest(probe=probe):
                env = {
                    "NOVA_TOOLCHAIN_ROOT": str(self.root),
                    "EM_CACHE": str(in_repo),
                    "EM_CONFIG": str(self.config),
                }
                with self.assertRaisesRegex(RuntimeError, "EM_CACHE must be outside"):
                    self.resolve_env(probe, True, env_override=env)

    def test_frozen_cache_env_and_config_are_unfrozen_without_mutating_source(self):
        frozen_cfg = self.root / "emsdk/.emscripten"
        original_cfg = (
            "LLVM_ROOT = r'C:/fake/bin'\n"
            "FROZEN_CACHE = True\n"
            "CACHE = r'C:/readonly/cache'\n"
        )
        frozen_cfg.write_text(original_cfg, encoding="utf-8")
        for probe in PROBES:
            with self.subTest(probe=probe):
                env = {
                    "NOVA_TOOLCHAIN_ROOT": str(self.root),
                    "EM_CACHE": str(self.cache),
                    "EM_CONFIG": str(frozen_cfg),
                    "EM_FROZEN_CACHE": "1",
                }
                resolved, out = self.resolve_env(probe, False, env_override=env, out_name=f"frozen_{probe}")
                self.assertNotIn("EM_FROZEN_CACHE", resolved)
                self.assertEqual(resolved["PYTHONDONTWRITEBYTECODE"], "1")
                self.assertEqual(frozen_cfg.read_text(encoding="utf-8"), original_cfg)
                rewritten = Path(resolved["EM_CONFIG"])
                self.assertTrue(rewritten.is_relative_to(out))
                rewritten_text = rewritten.read_text(encoding="ascii")
                self.assertNotIn("FROZEN_CACHE", rewritten_text)
                self.assertIn(f"CACHE = r'{out / 'em_cache'}'", rewritten_text)

    def test_unset_or_blank_em_cache_falls_back_to_seed_candidates(self):
        dotnet_seed = self.root / "dotnet_seed"
        dotnet_files = {
            LIBC: b"dotnet-libc",
            Path("sanity.txt"): b"dotnet-sanity",
        }
        self._populate_cache(dotnet_seed, dotnet_files)
        for probe in PROBES:
            for blank in (None, "", "   "):
                with self.subTest(probe=probe, blank=blank):
                    env = {
                        "NOVA_TOOLCHAIN_ROOT": str(self.root),
                        "EM_CONFIG": str(self.config),
                    }
                    if blank is not None:
                        env["EM_CACHE"] = blank
                    out_name = f"blank_{probe}_{'none' if blank is None else len(blank)}"
                    resolved, out = self.resolve_env(
                        probe,
                        True,
                        env_override=env,
                        dotnet_cache=dotnet_seed,
                        out_name=out_name,
                    )
                    dest = Path(resolved["EM_CACHE"])
                    self.assertEqual(dest, out / "em_cache")
                    self.assertEqual((dest / LIBC).read_bytes(), b"dotnet-libc")
                    self.assertEqual((dest / "sanity.txt").read_bytes(), b"dotnet-sanity")

    def test_existing_populated_out_cache_is_not_overwritten_by_seed(self):
        for probe in PROBES:
            with self.subTest(probe=probe):
                out_name = f"prepopulated_{probe}"
                pre_cache = self.root / out_name / "em_cache"
                self._populate_cache(
                    pre_cache,
                    {
                        LIBC: b"existing-libc",
                        Path("sanity.txt"): b"existing-marker",
                    },
                )
                resolved, _ = self.resolve_env(probe, False, out_name=out_name)
                self.assertEqual(Path(resolved["EM_CACHE"]), pre_cache)
                self.assertEqual((pre_cache / LIBC).read_bytes(), b"existing-libc")
                self.assertEqual((pre_cache / "sanity.txt").read_bytes(), b"existing-marker")

    def test_seed_without_optional_files_or_without_any_valid_seed(self):
        minimal_seed = self.root / "minimal_seed"
        self._populate_cache(minimal_seed, {LIBC: b"minimal-libc"})
        empty_seed = self.root / "empty_seed"
        empty_seed.mkdir()
        for probe in PROBES:
            with self.subTest(probe=probe, case="minimal_seed"):
                env = {
                    "NOVA_TOOLCHAIN_ROOT": str(self.root),
                    "EM_CACHE": str(minimal_seed),
                    "EM_CONFIG": str(self.config),
                }
                resolved, out = self.resolve_env(
                    probe, False, env_override=env, out_name=f"minimal_{probe}"
                )
                dest = Path(resolved["EM_CACHE"])
                self.assertEqual(dest, out / "em_cache")
                self.assertEqual((dest / LIBC).read_bytes(), b"minimal-libc")
                self.assertFalse((dest / "sanity.txt").exists())
                self.assertFalse((dest / "symbol_lists").exists())

            with self.subTest(probe=probe, case="no_valid_seed"):
                env = {
                    "NOVA_TOOLCHAIN_ROOT": str(self.root),
                    "EM_CACHE": str(empty_seed),
                    "EM_CONFIG": str(self.config),
                }
                resolved, out = self.resolve_env(
                    probe, False, env_override=env, out_name=f"noseed_{probe}"
                )
                dest = Path(resolved["EM_CACHE"])
                self.assertEqual(dest, out / "em_cache")
                self.assertTrue(dest.is_dir())
                self.assertFalse((dest / LIBC).exists())

    def test_is_writable_dir_positive_cleanup_and_file_collision_negative(self):
        for probe in PROBES:
            module = self._load_probe(probe)
            with self.subTest(probe=probe):
                good_dir = self.root / f"writable_{probe}"
                self.assertTrue(module._is_writable_dir(good_dir))
                self.assertTrue(good_dir.is_dir())
                self.assertFalse((good_dir / ".nova_write_probe").exists())

                blocker = self.root / f"file_blocker_{probe}"
                blocker.write_text("not a directory", encoding="ascii")
                self.assertFalse(module._is_writable_dir(blocker))

    def test_sust01_missing_emxx_or_node_fails_closed(self):
        missing_tc = self.root / "missing_tc"
        missing_tc.mkdir()
        env = {"NOVA_TOOLCHAIN_ROOT": str(missing_tc)}
        with self.assertRaisesRegex(RuntimeError, "Emscripten em\\+\\+ not found"):
            self.resolve_env(
                "sust01_container_san",
                False,
                env_override=env,
                which_fn=lambda name, path=None: None,
                out_name="no_emxx",
            )
        with self.assertRaisesRegex(RuntimeError, "node not found"):
            self.resolve_env(
                "sust01_container_san",
                False,
                env_override={"NOVA_TOOLCHAIN_ROOT": str(self.root)},
                which_fn=lambda name, path=None: None if name == "node" else str(self.emxx),
                out_name="no_node",
            )

    def test_loading_probes_leaves_zero_pycache(self):
        for probe in PROBES:
            self._load_probe(probe)
            self.assertFalse((ROOT / "tests" / probe / "__pycache__").exists())
