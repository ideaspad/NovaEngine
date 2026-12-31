"""Offline acceptance using only a pinned development build. Never launch the game."""
import argparse
from hashlib import sha256
import importlib.util
from pathlib import Path
import shutil
import unittest
import zipfile


spec = importlib.util.spec_from_file_location("counter_kit", Path(__file__).with_name("portable.py"))
kit = importlib.util.module_from_spec(spec)
spec.loader.exec_module(kit)
run = kit.run


class KitTests(unittest.TestCase):
    def test_templates(self):
        files = kit.local_files()
        self.assertEqual(set(files), {"Play.cmd", "messages.txt", "试玩说明.txt"})
        for name, data in files.items():
            kit.check_paths(name, data)
            self.assertNotIn(b"\n", data.replace(b"\r\n", b""))
        self.assertIn(b"Counter.dll --play --input", files["Play.cmd"])
        self.assertIn("F5", files["试玩说明.txt"].decode("utf-8-sig"))

    def test_guide_versions(self):
        # Minimal byte strings exercise guide selection, not game execution.
        base = {"tests/refactor/consumer/game/Program.cs": "a" * 64}
        modern = base | {"tests/refactor/consumer/game/Reopen.cs": "b" * 64,
                         "tests/refactor/consumer/game/ReopenExercise.cs": "c" * 64}
        previous = "--exercise".encode("utf-16le")
        current = previous + b"\0\0" + "--exercise-assets".encode("utf-16le")
        before = kit.local_files(kit.guide_name(base, previous))
        after = kit.local_files(kit.guide_name(modern, current))
        self.assertEqual(after, kit.local_files())
        self.assertEqual(set(before), set(after))
        for name in ("Play.cmd", "messages.txt"):
            self.assertEqual(before[name], after[name])
        self.assertEqual(sha256(before["试玩说明.txt"]).hexdigest(),
                         "703b1d63194923449b516f850022d54492b2a6bfa5b67be44f9d51549d4cdda7")
        for files, reopen in ((before, False), (after, True)):
            guide = files["试玩说明.txt"]
            kit.check_paths("试玩说明.txt", guide)
            self.assertTrue(guide.startswith(b"\xef\xbb\xbf"))
            self.assertNotIn(b"\n", guide.replace(b"\r\n", b""))
            self.assertIn("F5", guide.decode("utf-8-sig"))
            self.assertEqual("F6" in guide.decode("utf-8-sig"), reopen)

    def test_reject_mixed_or_missing_inputs(self):
        for flags in range(4):
            inputs = {kit.GAME + "Program.cs": "1" * 64}
            inputs.update({name: "2" * 64 for i, name in enumerate(kit.REOPEN) if flags & (1 << i)})
            for has_entry in (False, True):
                if flags == (3 if has_entry else 0):
                    continue
                dll = "--exercise-assets".encode("utf-16le" if has_entry else "ascii")
                with self.subTest(flags=flags, entry=has_entry), self.assertRaisesRegex(ValueError, "inconsistent"):
                    kit.guide_name(inputs, dll)
        invalid_digest = {kit.GAME + "Program.cs": "1" * 64, kit.REOPEN[0]: ""}
        for bad in (None, {}, [], invalid_digest):
            with self.subTest(bad=bad), self.assertRaisesRegex(ValueError, "input"):
                kit.guide_name(bad, b"")

    def test_private_paths(self):
        for path in (r"X:\Users\name\cache", "/home/name/project", r"\\office\share\project"):
            for encoding in ("utf-8", "utf-16le"):
                with self.subTest(path=path, encoding=encoding), self.assertRaisesRegex(ValueError, "local path"):
                    kit.check_paths("app/test", path.encode(encoding))


def check_archive(folder, row, offline):
    path = folder / row["archive"]
    run.require(run.digest(path) == row["sha256"] and path.stat().st_size == row["bytes"], "wrong zip")
    expected = row["files"]
    prefix = "StarlightShop/"
    with zipfile.ZipFile(path) as archive:
        run.require(len(expected) == (223 if offline else 30) and archive.testzip() is None, "count or CRC")
        run.require(archive.namelist() == [prefix + k for k in sorted(expected)], "mixed root or order")
        for member in archive.infolist():
            name = member.filename.removeprefix(prefix)
            run.require(member.date_time == (1980, 1, 1, 0, 0, 0) and not member.extra, "timestamps")
            run.require(sha256(archive.read(member)).hexdigest() == expected[name], "archive changed")
        launch = archive.read(prefix + "Play.cmd").decode("ascii")
        run.require(f'set "SHOP_OFFLINE={int(offline)}"' in launch and "\r\n" in launch, "launcher mode")
        reopen = "--exercise-assets".encode("utf-16le") in archive.read(prefix + "app/Counter.dll")
        guide = kit.text("guide.txt" if reopen else "guide-f5.txt", "utf-8-sig")
        run.require(archive.read(prefix + "试玩说明.txt") == guide, "guide does not match the game")
        for name in ("runtime/dotnet.exe", "runtime/LICENSE.txt", "runtime/ThirdPartyNotices.txt"):
            run.require((name in expected) == offline, f"wrong distribution: {name}")
        scene = run.decode(archive.read(prefix + "project/assets/scene.json"))
        children = scene["children"]
        run.require([c["localId"] for c in children] == ["16", "17"] and
                    all("overrides" not in c for c in children), "not the initial game")


def check_build(build, pin, out):
    original = kit.verified(build, pin)
    root = run.output(out, build)
    copy = root / "独立 副本"
    shutil.copytree(build / "play", copy / "play")
    manifest = copy / "build.json"
    shutil.copyfile(build / "build.json", manifest)
    baseline = manifest.read_bytes()
    first = kit.make(build, pin, root / "first")
    rejected = {}

    def refuse(label, error, *, target=None, fingerprint=pin):
        target = target or root / "unexpected"
        try:
            kit.make(copy, fingerprint, target)
        except ValueError as exc:
            run.require(error in str(exc), f"{label}: wrong rejection {exc}")
            rejected[label] = error
        else:
            raise AssertionError(f"{label}: accepted")

    refuse("wrong-pin", "wrong pin", fingerprint="0" * 64)
    refuse("existing-output", "new output", target=root / "first")
    refuse("inside-input", "new output", target=copy / "result")
    for name in ("Play.cmd", "app/Counter.dll", "project/assets/scene.json",
                 "runtime/LICENSE.txt", "runtime/ThirdPartyNotices.txt"):
        item = copy / "play" / name
        previous = item.read_bytes()
        item.write_bytes(previous + b"changed")
        refuse(name, "play does not match")
        item.write_bytes(previous)
    extra = copy / "play/runtime/unexpected.txt"
    extra.write_bytes(b"do not distribute")
    refuse("extra", "play does not match")
    altered = run.decode(baseline)
    altered["runtime"][extra.name] = run.digest(extra)
    manifest.write_bytes(run.encode(altered))
    refuse("rehashed-extra", "unexpected runtime", fingerprint=run.digest(manifest))
    extra.unlink()
    manifest.write_bytes(baseline)
    for name in ("runtime/LICENSE.txt", "runtime/ThirdPartyNotices.txt"):
        altered = run.decode(baseline)
        del altered["runtime"][name.split("/", 1)[1]]
        manifest.write_bytes(run.encode(altered))
        refuse("omitted-" + name, "unexpected runtime", fingerprint=run.digest(manifest))
    manifest.write_bytes(baseline)

    run.require(kit.verified(copy, pin) == original == kit.verified(build, pin), "restoration failed")
    second = kit.make(copy, pin, root / "中文 重建")
    run.require(first == second and run.inventory(root / "first") == run.inventory(root / "中文 重建"),
                "rebuild differs")
    for folder in (root / "first", root / "中文 重建"):
        report = run.pinned(folder / "summary.json", first)
        for profile in ("slim", "offline"):
            check_archive(folder, report[profile], profile == "offline")
    run.require(not (root / "unexpected").exists() and not (copy / "result").exists(), "unexpected write")
    return run.write(root / "checks.json", dict(summary=first, rejected=rejected, restored=True))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", required=True, type=Path)
    parser.add_argument("--pin", required=True)
    parser.add_argument("--out", required=True, type=Path)
    params = parser.parse_args()
    print(check_build(params.build.resolve(strict=True), params.pin, params.out))
