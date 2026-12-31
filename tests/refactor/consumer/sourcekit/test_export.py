"""Offline source-kit guards. Run unittest normally, or pass --build, --pin
and a fresh external --out to test an actual full development/pack build.
"""

import argparse
from hashlib import sha256
import importlib.util
import json
from pathlib import Path
import shutil
import sys
from tempfile import TemporaryDirectory
import unittest
from unittest.mock import patch
from xml.etree import ElementTree
from zipfile import ZIP_DEFLATED, ZipFile


HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
GAME = HERE.parent / "game"
spec = importlib.util.spec_from_file_location("starlight_code_export", HERE / "export.py")
kit = importlib.util.module_from_spec(spec)
spec.loader.exec_module(kit)

FOLDER = "StarlightCode"
ARCHIVE = FOLDER + ".zip"
MANAGED = {"Game.Types.dll", *("Nova." + name + ".dll" for name in
           ("Assets", "Composition", "Effects", "Language", "Scene", "SceneAssets", "Ui"))}
NATIVE = {"NovaCounter.dll", "NovaDirectPreview.dll", "NovaEffects.dll", "NovaGlyphs.dll", "NovaUiBinding.dll"}
PROJECT = {"types.json", "assets.ids.json", "nova.project.json", "art/blade.png", "art/blade.png.meta",
           *("assets/" + n + ".json" for n in ("card", "health", "panel", "scene", "stars", "sword"))}
CONFIG = ("Directory.Build.props", "Directory.Build.targets", "global.json", "NuGet.Config",
          "Properties/launchSettings.json")


def check(ok, message):
    if not ok:
        raise AssertionError(message)


def digest(data):
    return sha256(data).hexdigest()


def tree(root):
    return {p.relative_to(root).as_posix(): p.read_bytes() for p in root.rglob("*") if p.is_file()}


def game():
    # Derive the C# list from the original project, never the export or the test folder.
    xml = ElementTree.parse(GAME / "Counter.csproj")
    names = [node.attrib["Include"] for node in xml.iter("Compile")]
    check(len(names) == len(set(names)) == 14 and all(Path(n).name == n and n.endswith(".cs") for n in names),
          "expected 14 game source files")
    return {n: (GAME / n).read_bytes() for n in ["Counter.csproj", *names]}


def extras():
    files = {name: (HERE / "files" / (Path(name).name + ".in")).read_bytes() for name in CONFIG}
    return files | {"README.md": (HERE / "GUIDE.md").read_bytes()}


def expected(app, assets):
    return game() | extras() | {"sdk/" + n: app[n] for n in MANAGED | NATIVE} | {
        "project/" + n: assets[n] for n in PROJECT}


def verify(out, summary_pin, build_pin, files):
    actual = tree(out)
    summary = actual.pop("summary.json")
    archive = actual.pop(ARCHIVE)
    check(digest(summary) == summary_pin and len(files) == 45, "wrong summary or file count")
    check(json.loads(summary) == dict(schema=1, task="RFFLOW-01-CS", buildPin=build_pin, archive=ARCHIVE,
                                      bytes=len(archive), sha256=digest(archive),
                                      files={k: digest(v) for k, v in files.items()}), "wrong export inventory")
    check(actual == {FOLDER + "/" + name: data for name, data in files.items()}, "unexpected unpacked bytes")
    with ZipFile(out / ARCHIVE) as package:
        check(package.namelist() == sorted(actual), "wrong ZIP paths, duplicates or order")
        for entry in package.infolist():
            check(entry.date_time == (1980, 1, 1, 0, 0, 0) and entry.compress_type == ZIP_DEFLATED
                  and package.read(entry) == actual[entry.filename], f"wrong ZIP entry {entry.filename}")


class ExportTests(unittest.TestCase):
    def test_game_manifest(self):
        files = game()
        pins = {(GAME / k).relative_to(ROOT).as_posix(): digest(v) for k, v in files.items()}
        self.assertEqual(kit.game_files(pins), files)
        for key in pins:
            with self.subTest(key=key), self.assertRaises(ValueError):
                kit.game_files(pins | {key: "0" * 64})
        missing = pins.copy()
        missing.pop("tests/refactor/consumer/game/Reopen.cs")
        for bad in (missing, pins | {"tests/refactor/consumer/game/Old.cs": "0" * 64}):
            with self.assertRaises(ValueError):
                kit.game_files(bad)
        self.assertEqual(kit.game_files(pins), files)

    def test_project_dependencies_and_templates(self):
        xml = ElementTree.parse(GAME / "Counter.csproj")
        refs = [ref.attrib["Include"] for ref in xml.iter("Reference")]
        self.assertCountEqual(refs, ["$(NovaDir)/" + name for name in MANAGED])
        self.assertEqual(set(kit.DLLS), MANAGED | NATIVE)
        files = kit.local_files()
        self.assertEqual(files, extras())
        targets = ElementTree.fromstring(files["Directory.Build.targets"])
        native = [path.strip() for item in targets.iter("NovaNative") for path in item.attrib["Include"].split(";")]
        self.assertCountEqual(native, ["sdk/" + name for name in NATIVE])
        sources = ElementTree.fromstring(files["NuGet.Config"]).find("packageSources")
        self.assertEqual([item.tag for item in sources], ["clear"])
        profile = json.loads(files["Properties/launchSettings.json"])["profiles"]["Counter"]
        self.assertEqual(profile["commandLineArgs"], "--play --input project")
        props = ElementTree.fromstring(files["Directory.Build.props"])
        self.assertEqual(props.findtext("PropertyGroup/StartArguments"), profile["commandLineArgs"])

    def test_archive_without_a_build(self):
        # Only the verified bytes are substituted. Exercise the real package writer.
        files = expected({k: k.encode() for k in MANAGED | NATIVE}, {k: k.encode() for k in PROJECT})
        pin = "a" * 64
        with TemporaryDirectory() as tmp, patch.object(kit, "verified", return_value=files):
            root = Path(tmp).resolve()
            build = root / "input"
            build.mkdir()
            first, second = root / "first", root / "带 空格"
            first_pin = kit.make(build, pin, first)
            verify(first, first_pin, pin, files)
            original = tree(first)
            for bad in (first, build / "nested"):
                with self.assertRaises(ValueError):
                    kit.make(build, pin, bad)
            self.assertFalse((build / "nested").exists())
            self.assertEqual(kit.make(build, pin, second), first_pin)
            self.assertEqual(tree(second), original)
            self.assertEqual(tree(first), original)

    def test_reject_play_only_guide_then_restore(self):
        with TemporaryDirectory() as tmp:
            folder = Path(tmp).resolve()
            shutil.copytree(HERE / "files", folder / "files")
            guide = folder / "GUIDE.md"
            shutil.copyfile(HERE.parent / "portable/guide.txt", guide)
            with patch.object(kit, "HERE", folder):
                with self.assertRaises(ValueError):
                    kit.local_files()
                shutil.copyfile(HERE / "GUIDE.md", guide)
                self.assertEqual(kit.local_files(), extras())

    def test_change_during_export_cannot_issue_receipt(self):
        files = expected({k: k.encode() for k in MANAGED | NATIVE}, {k: k.encode() for k in PROJECT})
        changed = files | {"README.md": files["README.md"] + b"\n"}
        with TemporaryDirectory() as tmp, patch.object(kit, "verified", side_effect=[files, changed]):
            root = Path(tmp).resolve()
            build = root / "input"
            build.mkdir()
            with self.assertRaises(ValueError):
                kit.make(build, "b" * 64, root / "changed")
            self.assertFalse((root / "changed/summary.json").exists())


def check_build(build, pin, out):
    """Exercise real bytes and refusals. Only the private copy is changed."""
    build, out = build.resolve(strict=True), out.resolve()
    check(not out.is_relative_to(ROOT) and not out.is_relative_to(build), "use a separate output")
    raw = (build / "build.json").read_bytes()
    check(digest(raw) == pin, "wrong supplied build pin")
    files = expected(tree(build / "play/app"), tree(build / "play/project"))
    out.mkdir(parents=True)
    first, second, copy = out / "first", out / "搬迁 重建", out / "独立 副本"
    first_pin = kit.make(build, pin, first)
    verify(first, first_pin, pin, files)
    shutil.copytree(build / "play", copy / "play")
    manifest = copy / "build.json"
    manifest.write_bytes(raw)
    refused = {}

    def reject(label, fingerprint=pin):
        destination = out / ("unexpected-" + label)
        try:
            kit.make(copy, fingerprint, destination)
        except ValueError as exc:
            check(not destination.exists(), f"failed export left output for {label}")
            refused[label] = str(exc)
        else:
            raise AssertionError(f"accepted invalid build: {label}")

    reject("wrong-pin", "0" * 64)
    for name in ("Play.cmd", "runtime/LICENSE.txt", "app/Counter.dll", "app/NovaDirectPreview.dll",
                 "app/Game.Types.dll", "project/types.json", "project/assets/panel.json"):
        path = copy / "play" / name
        original = path.read_bytes()
        path.write_bytes(original + b"changed")
        try:
            reject(path.name)
        finally:
            path.write_bytes(original)
    extra = copy / "play/app/Unexpected.dll"
    extra.write_bytes(b"unexpected")
    try:
        reject("extra-file")
    finally:
        extra.unlink()

    def altered(label, doc):
        manifest.write_bytes((json.dumps(doc, sort_keys=True, separators=(",", ":")) + "\n").encode())
        try:
            reject(label, digest(manifest.read_bytes()))
        finally:
            manifest.write_bytes(raw)

    old = json.loads(raw)
    del old["inputs"]["tests/refactor/consumer/game/Reopen.cs"]
    altered("missing-reopen", old)
    drift = json.loads(raw)
    drift["inputs"]["tests/refactor/consumer/game/Shop.cs"] = "0" * 64
    altered("changed-game-pin", drift)
    # Keep the C# sources and F6 marker intact. An independently rehashed
    # manifest must still match both halves of the approved build.
    drift = json.loads(raw)
    drift["inputs"]["tests/refactor/consumer/native/display.cpp"] = "0" * 64
    altered("changed-display-pin", drift)
    check(refused["changed-display-pin"] == "expected the F6 sample and matching build inputs",
          "expected the input graph guard")
    # A replacement manifest can agree with the modified file yet still
    # contradict the fixed managed profile or required development feature.
    for name in ("Nova.Assets.dll", "NovaCounter.dll", "Counter.dll"):
        path = copy / "play/app" / name
        original = path.read_bytes()
        changed = (original.replace("F6".encode("utf-16le"), "F0".encode("utf-16le"))
                   if name == "NovaCounter.dll" else original + b"changed")
        check(changed != original, "expected an F6 window")
        doc = json.loads(raw)
        doc["apps"]["source"][name] = digest(changed)
        path.write_bytes(changed)
        try:
            altered("rehashed-" + name, doc)
        finally:
            path.write_bytes(original)
    check(refused["rehashed-Counter.dll"] == "wrong development profile", "expected the managed profile guard")
    for name in ("Counter.dll", "Nova.Assets.dll", "Nova.SceneAssets.dll", "NovaCounter.dll"):
        path = copy / "play/app" / name
        original = path.read_bytes()
        packed = (build / "pack/app" / name).read_bytes()
        doc = json.loads(raw)
        check(packed != original and digest(packed) == doc["apps"]["pack"][name], "unexpected package profile")
        path.write_bytes(packed)
        try:
            reject("mixed-" + name)
            doc["apps"]["source"][name] = digest(packed)
            altered("relabeled-" + name, doc)
        finally:
            path.write_bytes(original)

    second_pin = kit.make(copy, pin, second)
    verify(second, second_pin, pin, files)
    check(first_pin == second_pin and tree(first) == tree(second), "different restored export")
    check(kit.verified(build, pin) == files, "original inputs changed")
    report = dict(summary=first_pin, files=len(files), refused=refused, restored=True)
    data = (json.dumps(report, ensure_ascii=False, sort_keys=True, indent=2) + "\n").encode()
    with (out / "checks.json").open("xb") as stream:
        stream.write(data)
    return digest(data)


if __name__ == "__main__":
    if "--build" not in sys.argv:
        unittest.main()
    else:
        parser = argparse.ArgumentParser(description=__doc__)
        parser.add_argument("--build", required=True, type=Path)
        parser.add_argument("--pin", required=True)
        parser.add_argument("--out", required=True, type=Path)
        print(check_build(**vars(parser.parse_args())))
