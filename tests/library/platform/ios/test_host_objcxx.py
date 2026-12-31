"""Offline host checker regressions. No toolchain, SDK or device required."""
from contextlib import redirect_stderr, redirect_stdout
import io
import json
from pathlib import Path
import struct
import sys
import tempfile
import unittest
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parent))
import check_host_objcxx as host
from nova_builder import platform, platform_ios as ios


def fixture(platform_id=ios.MACHO_PLATFORM_IOS, minimum=ios.IOS_MIN_VERSION_PACKED):
    return (struct.pack("<8I", ios.MACHO_MAGIC_64, ios.MACHO_CPU_TYPE_ARM64, 0, 1, 1, 24, 0, 0)
            + struct.pack("<6I", ios.MACHO_LC_BUILD_VERSION, 24, platform_id, minimum, 0, 0))


class HostObjcxxTests(unittest.TestCase):
    def test_source_checks_cannot_claim_cross_compile_or_runtime(self):
        output = io.StringIO()
        with redirect_stdout(output), mock.patch.object(host.subprocess, "run") as run:
            self.assertEqual(host.main([]), 0)
            run.assert_not_called()
        report = json.loads(output.getvalue())
        self.assertIsNone(report["compile"])
        self.assertTrue(report["macHandoffRequired"])
        self.assertEqual(report["deviceExecution"], "not_run")
        with redirect_stderr(io.StringIO()), self.assertRaises(SystemExit):
            host.main(["--clang", "clang"])
        source = host.HOST.read_text(encoding="utf-8")
        for mark in ("TARGET_OS_SIMULATOR", "NOVA_METAL", "r::Target::Ios"):
            with self.subTest(mark=mark), self.assertRaisesRegex(ValueError, "missing"):
                host.source_contract(source.replace(mark, ""))
        with self.assertRaisesRegex(ValueError, "invalid resource"):
            host.source_contract(source + "\nusing Invalid = r::Target::IOS;")

    def test_only_arm64_ios15_object(self):
        for invalid in (b"", fixture()[:-1], fixture(ios.MACHO_PLATFORM_IOSSIMULATOR), fixture(minimum=0x000E0000),
                        fixture()[:4] + bytes(4) + fixture()[8:], fixture()[:36] + bytes(4) + fixture()[40:]):
            with self.subTest(invalid=invalid), self.assertRaisesRegex(ValueError, "object"):
                host.object_contract(invalid, "", False, False)

    def test_export_and_binding_isolation(self):
        common = "".join(f"00000014 T _{name}\n" for name in ios.REQUIRED_IOS_SYMBOLS)
        observation = "00000018 T _NovaIosQueryObservation\n"
        native, managed = " U __ZN4nova7project10BindNativeER12NovaLangGame\n", " U _NovaLangBind\n"
        for dev in (True, False):
            for use_managed in (True, False):
                exports = common + (observation if dev else "")
                binding = managed if use_managed else native
                table = exports + binding
                self.assertEqual(len(host.object_contract(fixture(), table, use_managed, dev)), 6 + dev)
                for bad in (table + "0 T _main", table + observation, table.replace("_NovaIosInput", "_Missing"),
                            exports + managed + native, exports + binding.replace(" U ", " T "),
                            exports + (native if use_managed else managed), exports):
                    with self.subTest(bad=bad), self.assertRaises(ValueError):
                        host.object_contract(fixture(), bad, use_managed, dev)

    def test_declarations_and_profile_paths(self):
        with tempfile.TemporaryDirectory() as tmp:
            sdk = Path(tmp)
            host.declarations(sdk / "stubs")
            self.assertIn("#ifndef TARGET_OS_SIMULATOR", (sdk / "stubs/TargetConditionals.h").read_text())
            self.assertEqual((sdk / "stubs/Metal/Metal.h").read_text(), '#include "host_objcxx_contract.h"\n')
            self.assertEqual(host.includes(sdk, True)[0], sdk / "graphics/dev/include")
            (sdk / "graphics/metal").mkdir(parents=True)
            (sdk / "resources/ship").mkdir(parents=True)
            self.assertEqual(host.includes(sdk, False)[:2], [sdk / "graphics/metal/ship/include",
                                                             sdk / "resources/ship/include"])
            self.assertEqual(host.includes(sdk, True)[1], sdk / "resources/include")

    def test_headers_must_be_consumed_and_match_pins(self):
        with tempfile.TemporaryDirectory() as tmp:
            sdk = Path(tmp).resolve() / "sdk"
            generated = sdk.parent / "packages.hpp"
            roots = host.includes(sdk, True)
            names = ("graphics.hpp", "resources.hpp resources_change.hpp", "language_host.hpp language.h",
                     "runtime.hpp frame.hpp", "world.hpp world_draw.hpp world_resources.hpp")
            trace = [host.HOST.with_suffix(".hpp"), host.SHARED / "application.hpp",
                     host.SHARED / "project.hpp", generated]
            inventory = {}
            for root, group in zip(roots, names):
                (root / "nova").mkdir(parents=True)
                for name in group.split():
                    file = root / "nova" / name
                    file.write_bytes(b"fixture")
                    trace.append(file)
                    inventory[file.relative_to(sdk).as_posix()] = host.digest(b"fixture")
            text = "".join(f".. {path}\r\n" for path in trace)
            self.assertEqual(host.observed_headers(text, sdk, inventory, roots, generated), inventory)
            with self.assertRaisesRegex(ValueError, "wrong SDK"):
                host.observed_headers(text, sdk, inventory, host.includes(sdk, False), generated)
            with self.assertRaisesRegex(ValueError, "missing host"):
                host.observed_headers(text.replace(str(generated), "wrong"), sdk, inventory, roots, generated)
            trace[-1].write_bytes(b"changed")
            with self.assertRaisesRegex(ValueError, "digest"):
                host.observed_headers(text, sdk, inventory, roots, generated)

    def test_ios_contents_profiles_and_escape(self):
        with tempfile.TemporaryDirectory() as tmp:
            cook = Path(tmp).resolve() / "cook"
            for letter in "pq":
                (cook / letter).mkdir(parents=True)
            for profile, abi in (("development", 1), ("shipping", 3)):
                report = {f"ios-{profile}-{s}": {"path": s, "pin": s * 64} for s in "pq"}
                data = {s: {"delivery": s, "compatibility": "ios"} for s in "pq"}
                with mock.patch.object(platform, "_pair", return_value=data) as pair:
                    header = host.content(cook, report, profile)
                    self.assertIn(f"kAbi = {abi};".encode(), header)
                    pair.assert_called_once_with(cook / "p", "p" * 64, cook / "q", "q" * 64, "ios", profile)
                    report[f"ios-{profile}-q"]["path"] = ".."
                    with self.assertRaisesRegex(ValueError, "outside cook"):
                        host.content(cook, report, profile)


if __name__ == "__main__":
    unittest.main()
