"""Offline verification of the optional package slot and per-slot pack selection."""
import contextlib
import io
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch
from zipfile import ZipFile

sys.path.insert(0, str(Path(__file__).resolve().parents[3] / "tools/project_builder"))
from nova_builder import platform


def content(folder, groups=("startup",), *, demand=None, mutate=None):
    folder.mkdir()
    compatibility = "c" * 64
    packs = {}
    for group in groups:
        path = folder / (group + ".pack")
        payload = b"NPK1" + bytes(12) + bytes.fromhex(compatibility) + folder.name.encode()
        path.write_bytes(payload)
        packs[group] = dict(file=path.name, size=len(payload), sha256=platform._sha(path))
    if demand is None:
        demand = ["texture"] if "onDemand" in groups else []
    graph = dict(groups=dict(startup=[], onDemand=[]), startup=["seed"], onDemand=demand)
    assets = {"seed": dict(pack="startup"), **{guid: dict(pack="onDemand") for guid in demand}}
    if mutate:
        mutate(graph, assets)
    catalog = dict(schema="nova.library.catalog", version=1, target="windows", compatibility=compatibility,
                   packs=packs, graph=graph, assets=assets)
    revision = platform._publish(folder / "catalog.json", catalog)
    delivery = dict(schema="nova.library.delivery.v1", buildId="b" * 64, linked=False, target="windows",
                    abi=3, profile="shipping", compatibility=compatibility, packs=packs,
                    contentRevision=revision, catalog=dict(file="catalog.json", sha256=revision))
    return platform._publish(folder / "delivery.json", delivery)


class SingleContent(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.p, self.q = self.root / "p", self.root / "q"
        self.pin = content(self.p)

    def pair(self, alt=None, pin=None):
        return platform._pair(self.p, self.pin, alt, pin, "windows", "shipping")

    def test_cli_without_alternate(self):
        args = ["build", "--kit-pin", "k", "--project", "src", "--base", str(self.p),
                "--base-pin", self.pin, "--language", "native", "--profile", "shipping", "--out", "build"]
        with patch.object(platform, "build", return_value={}) as build, contextlib.redirect_stdout(io.StringIO()):
            self.assertEqual(platform.main(args), 0)
            self.assertIsNone(build.call_args.kwargs["alternate"])
            self.assertIsNone(build.call_args.kwargs["alternate_pin"])

    def test_optional_spatial_helper_is_staged_from_the_selected_sdk(self):
        sdk = self.root / "sdk"
        sources = sdk / "language/share/NovaLanguage"
        sources.mkdir(parents=True)
        for name in ("Nova.Language.cs", "Nova.Language.g.cs", "Nova.UI.cs", "Nova.Vfx.cs"):
            (sources / name).write_bytes(name.encode())
        for variant in ("legacy", "spatial"):
            if variant == "spatial":
                (sources / "Nova.Spatial.cs").write_bytes(b"helper")
            staged = self.root / variant
            staged.mkdir()
            platform._stage_managed_sdk(sdk, staged)
            self.assertEqual(platform._files(staged), platform._files(sources))

    def test_sdk_probe_avoids_persistent_first_run_changes(self):
        host = self.root / "dotnet"
        host.write_bytes(b"probe")
        with patch.object(platform.shutil, "which", return_value=str(host)), \
                patch.object(platform.subprocess, "run") as probe:
            probe.return_value.stdout = b"unsupported"
            probe.return_value.returncode = 1
            with self.assertRaisesRegex(ValueError, "expected a .NET 10 SDK"):
                platform._tools("web", True, dict(dotnet=host, probe=self.root))
        env = probe.call_args.kwargs["env"]
        self.assertEqual(env["DOTNET_ADD_GLOBAL_TOOLS_TO_PATH"], "0")
        self.assertEqual(env["DOTNET_GENERATE_ASPNET_CERTIFICATE"], "false")

    def test_single_slot_and_mixed_pack_counts(self):
        single = self.pair()
        self.assertEqual(set(single), {"p"})
        header = platform._header(single, 3)
        self.assertIn("kPackages[2]", header)
        self.assertIn(self.pin, header)
        self.assertNotIn('"q"', header)
        alt = content(self.q, ("startup", "onDemand"))
        for folder, pin in ((self.q, None), (None, alt), (self.q, ""), (self.p, self.pin)):
            with self.subTest(folder=folder, pin=pin), self.assertRaises(ValueError):
                self.pair(folder, pin)
        both = self.pair(self.q, alt)
        self.assertEqual(both["p"], single["p"])
        self.assertEqual(both["q"]["delivery"], alt)
        (self.q / "onDemand.pack").unlink()
        with self.assertRaises((ValueError, OSError)):
            self.pair(self.q, alt)

    def test_startup_required_and_undeclared_demand_rejected(self):
        for i, (groups, demand) in enumerate((((), []), (("onDemand",), ["texture"]),
                                               (("startup", "extra"), []), (("startup",), ["texture"]))):
            folder = self.root / str(i)
            pin = content(folder, groups, demand=demand)
            with self.subTest(groups=groups), self.assertRaises(ValueError):
                platform._content(folder, pin, "windows", "shipping")
        (self.p / "onDemand.pack").write_bytes(b"extra")
        with self.assertRaisesRegex(ValueError, "unexpected file"):
            self.pair()

    def test_embedded_content_matches_selected_slots(self):
        receipt = dict(profile="shipping", content=self.pair(), files=platform._files(self.root))
        for prefix, kind in (("assets/", "APK"), ("Payload/NovaGame.app/", "IPA")):
            for extra in (None, "q/delivery.json", "p/onDemand.pack", "P/extra.bin"):
                with self.subTest(prefix=prefix, extra=extra), ZipFile(io.BytesIO(), "w") as archive:
                    for name in receipt["files"]:
                        archive.writestr(prefix + name, (self.root / name).read_bytes())
                    if extra:
                        archive.writestr(prefix + extra, b"extra")
                    names = platform._archive_names(archive)
                    if extra:
                        with self.assertRaisesRegex(ValueError, "unexpected"):
                            platform._archive_content(archive, names, receipt, prefix, kind)
                    else:
                        platform._archive_content(archive, names, receipt, prefix, kind)

    def test_reissued_catalog_requires_complete_pack_partition(self):
        for i, mutate in enumerate((
            lambda graph, assets: graph.pop("startup"),
            lambda graph, assets: graph.pop("onDemand"),
            lambda graph, assets: graph["groups"].pop("onDemand"),
            lambda graph, assets: graph.update(startup=[]),
            lambda graph, assets: graph.update(startup=["seed", "seed"]),
            lambda graph, assets: graph.update(onDemand=False),
            lambda graph, assets: assets["seed"].update(pack="onDemand"),
        )):
            folder = self.root / str(i)
            pin = content(folder, mutate=mutate)
            with self.subTest(case=i), self.assertRaisesRegex(ValueError, "catalog pack graph"):
                platform._pair(folder, pin, None, None, "windows", "shipping")


if __name__ == "__main__":
    unittest.main()
