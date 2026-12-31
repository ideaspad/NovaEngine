"""Real single-pack cooks, platform preflight and optional replay of a linked build.

Run with --package BUILD --pin RECEIPT_SHA256 --fixture FIXTURE to cross-check
a build of single_content_fixture.py against its independent inputs.
"""
import argparse
import hashlib
import json
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch
from zipfile import ZipFile

from single_content_fixture import ROOT, FIRST_GUID, stage
from startup_project import cook_project, texture

sys.path[:0] = [str(ROOT / "tools/asset_baker"), str(ROOT / "tools/project_builder")]
from nova_builder import library_project, platform, platform_ios


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def inventory(root):
    return {path.relative_to(root).as_posix(): digest(path) for path in root.rglob("*") if path.is_file()}


def require(condition, message):
    if not condition:
        raise ValueError(message)


def check_seed(folder, pin, target, profile):
    delivery = library_project.inspect_delivery(folder, target=target, delivery_sha256=pin)
    expected = {"delivery.json", "catalog.json", "startup.pack"}
    if profile == "development":
        expected.add("sources.json")
    require(delivery["profile"] == profile and set(inventory(folder)) == expected, "wrong startup files")
    catalog = json.loads((folder / "catalog.json").read_bytes())
    guid = f"{FIRST_GUID:016x}"
    require(set(catalog["assets"]) == {guid} and catalog["graph"]["startup"] == [guid]
            and not catalog["graph"]["onDemand"] and set(catalog["packs"]) == {"startup"},
            "expected exactly one startup texture")
    image = catalog["assets"][guid]
    require((image["width"], image["height"], image["slices"], image["key"]) == (2, 2, [], "garden:art/seed"),
            "unexpected texture metadata")
    block = (folder / "startup.pack").read_bytes()[image["offset"]:][:image["size"]]
    require(block.startswith(b"NBL1") and block.endswith(bytes((40, 91, 175, 255)) * 4), "wrong seed pixels")
    return {"delivery": pin, **{k: delivery[k] for k in ("buildId", "contentRevision", "compatibility")}}


def replay(package, pin, fixture):
    result = platform.verify(package=package, pin=pin)
    receipt = json.loads((package / "receipt.json").read_bytes())
    inputs = receipt["inputs"]
    app = package / "app"
    target = receipt["target"]
    profile = receipt["profile"]
    base_pin = (fixture / "argv.txt").read_text(encoding="utf-8").splitlines()[2]
    content = {"p": check_seed(app / "p", base_pin, target, profile)}
    require(receipt["content"] == inputs["content"] == content, "receipt differs from the cooked input")
    require(inventory(fixture / "p") == inventory(app / "p") and not (app / "q").exists(), "extra content")
    require(inventory(fixture / "project") == inputs["project"], "wrong application project")
    require(inventory(package / "src") == inputs["sources"], "staged source mismatch")
    require(inventory(app) == receipt["files"], "application inventory mismatch")
    work = (package / "work").resolve(strict=True)
    link_map = (work / receipt["map"]).resolve(strict=True)
    require(link_map.is_relative_to(work) and digest(link_map) == receipt["mapSha256"], "link map mismatch")
    require(not any("halo" in key.lower() for key in receipt["archives"]), "unexpected sample archive")
    header = (package / "src/generated/packages.hpp").read_text(encoding="ascii")
    require(header.count(base_pin) == 1 and '"q"' not in header and '"p"' in header, "wrong package table")
    if target in ("android", "ios"):
        prefix = "assets/" if target == "android" else "Payload/NovaGame.app/"
        with ZipFile(app / receipt["entry"]) as archive:
            names = [p for p in archive.namelist() if p.startswith((prefix + "p/", prefix + "q/"))
                     and not p.endswith("/")]
            expected = [prefix + "p/" + name for name in ("catalog.json", "delivery.json", "startup.pack")]
            require(sorted(names) == expected, "unexpected mobile content")
            for name in names:
                require(archive.read(name) == (app / name.removeprefix(prefix)).read_bytes(),
                        f"wrong embedded bytes for {name}")
    return dict(result, target=target, profile=profile, basePin=base_pin, deviceExecution="not_run")


class SinglePackageTest(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name).resolve()

    def test_real_single_pack_cooks_across_profiles(self):
        for target in ("windows", "web", "android", "ios"):
            for profile, abi in (("development", 1), ("shipping", 3)):
                with self.subTest(target=target, profile=profile):
                    fixture = self.root / target / profile
                    pin = stage(fixture, target, profile)
                    p = fixture / "p"
                    pair = platform._pair(p, pin, None, None, target, profile)
                    self.assertEqual(pair, {"p": check_seed(p, pin, target, profile)})
                    header = platform._header(pair, abi)
                    self.assertIn(f"kAbi = {abi};", header)
                    self.assertEqual(header.count(pin), 1)
                    self.assertNotIn('"q"', header)
                    damaged = p / "startup.pack"
                    before = damaged.read_bytes()
                    damaged.write_bytes(before[:-1] + bytes([before[-1] ^ 1]))
                    with self.assertRaises(ValueError):
                        platform._pair(p, pin, None, None, target, profile)

    def test_managed_build_options_stop_before_tool_discovery_on_bad_content(self):
        # Run actual project and content validation. No compiler or host is
        # impersonated as a successful build in these argument tests.
        class ReachedTools(Exception):
            pass

        for target, paths in (("windows", ()), ("android", ("ndk", "android_sdk", "java")),
                              ("web", ("emscripten", "cache", "build_node", "feed")), ("ios", ())):
            fixture = self.root / target
            pin = stage(fixture, target)
            # Same project and identity with an actual second texture revision.
            (fixture / "inputs/art/seed.png").write_bytes(texture(41))
            q, alt = cook_project(fixture / "inputs", fixture / "tools", fixture / "next", target)
            options = dict(kit_pin="unused", project=fixture / "project", base=fixture / "p", base_pin=pin,
                           language="managed", profile="development", jobs=1, dotnet=Path(sys.executable),
                           **{path: fixture / "tools" for path in paths})
            with (self.subTest(target=target),
                  patch.object(platform, "_kit", return_value={"target": target}),
                  patch.object(platform_ios, "require_macos_host"),
                  patch.object(platform, "_tools", side_effect=ReachedTools) as tools):
                for bad in (dict(alternate=q), dict(alternate_pin=alt), dict(alternate=q, alternate_pin=pin),
                            dict(alternate=fixture / "p", alternate_pin=pin), dict(base_pin=alt),
                            dict(profile="shipping")):
                    with self.subTest(args=bad), self.assertRaises(ValueError):
                        platform.build(out=fixture / "invalid", **(options | bad))
                tools.assert_not_called()
                self.assertFalse((fixture / "invalid").exists())
                for name, args in (("single", {}), ("dual", dict(alternate=q, alternate_pin=alt))):
                    with self.assertRaises(ReachedTools):
                        platform.build(out=fixture / name, **options, **args)
                self.assertEqual(tools.call_count, 2)


if __name__ == "__main__":
    if "--package" in sys.argv:
        parser = argparse.ArgumentParser(description=__doc__)
        parser.add_argument("--package", type=Path, required=True)
        parser.add_argument("--pin", required=True)
        parser.add_argument("--fixture", type=Path, required=True)
        print(json.dumps(replay(**vars(parser.parse_args())), sort_keys=True))
    else:
        unittest.main()
