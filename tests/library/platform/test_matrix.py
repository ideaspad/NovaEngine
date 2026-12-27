"""Reject missing, duplicated and mixed application rows even with complete individual builds."""
from copy import deepcopy
from hashlib import sha256
from itertools import product
from pathlib import Path
import tempfile
import unittest
import zipfile

from check_matrix import archive, check_libraries, group


class MatrixTest(unittest.TestCase):
    def setUp(self):
        self.targets = ("windows", "web")
        self.rows = [
            dict(target=t, profile=p, language=language, receipt=str(i), buildId="app" + str(i),
                 assets={"p": "red", "q": "green"}, content=[t, p], tools=[t, language])
            for i, (t, p, language) in enumerate(product(
                self.targets, ("development", "shipping"), ("native", "managed")))
        ]

    def test_one_target_can_be_reviewed_independently(self):
        self.assertEqual(len(group(self.rows[:4], ["windows"])), 4)
        self.assertEqual(len(group(self.rows[4:], ["web"])), 4)
        self.assertEqual(len(group(self.rows, self.targets)), 8)
        with self.assertRaises(ValueError):
            group(self.rows[:4], self.targets)
        with self.assertRaises(ValueError):
            group([], [])

    def test_dropped_and_duplicated_rows(self):
        for i, case in enumerate(self.rows):
            with self.subTest(i=i):
                with self.assertRaisesRegex(ValueError, "missing"):
                    group(self.rows[:i] + self.rows[i + 1:], self.targets)
                with self.assertRaisesRegex(ValueError, "duplicate"):
                    group(self.rows + [case], self.targets)

    def test_no_reused_pin_or_changed_workload(self):
        for field in ("receipt", "buildId", "content", "tools", "assets"):
            changed = deepcopy(self.rows)
            changed[-1][field] = self.rows[0][field] if field != "assets" else {"p": "green", "q": "red"}
            with self.subTest(field=field), self.assertRaises(ValueError):
                group(changed, self.targets)
        self.assertEqual(len(group(self.rows, self.targets)), 8)

    def test_other_installed_libraries_cannot_replace_a_required_role(self):
        for target in self.targets:
            with self.subTest(target=target):
                pattern = "{}/lib/nova_{}.lib" if target == "windows" else "{}/lib/libnova_{}.a"
                native = {pattern.format(directory, name): name for directory, name in (
                    ("ship", "halo"), ("language", "language"), ("runtime", "runtime"),
                    ("resources", "resources"), ("resources", "world_resources"), ("world", "world"),
                    ("graphics/dev", "graphics"))}
                extra = {"coreclr/lib/nova_coreclr.lib": "coreclr"} if target == "windows" else {}
                other = {pattern.format("graphics/ship", "graphics"): "ship"}
                kit = {"sdk/" + name: value for name, value in (native | extra | other).items()}
                check_libraries(target, "development", "native", native, kit)
                check_libraries(target, "development", "managed", native | extra, kit)
                for path in native:
                    for replacement in (other, extra) if extra else (other,):
                        wrong = native | replacement
                        del wrong[path]
                        with self.assertRaisesRegex(ValueError, "wrong archive set"):
                            check_libraries(target, "development", "native", wrong, kit)
                with self.assertRaisesRegex(ValueError, "differs"):
                    check_libraries(target, "development", "native",
                                    native | {pattern.format("world", "world"): "wrong"}, kit)
                check_libraries(target, "development", "native", native, kit)

    def test_archive_is_stable_and_excludes_private_files(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            source = root / "build"
            (source / "app").mkdir(parents=True)
            (source / "app/test.txt").write_bytes(b"contents")
            (source / "receipt.json").write_bytes(b"{}")
            (source / "private.map").write_bytes(b"private")
            digest = sha256(b"{}").hexdigest()
            packages = [(source, digest)]
            tag = "web/shipping/native"
            row = dict(receipt=digest, files={"test.txt": sha256(b"contents").hexdigest()})
            report = dict(builds={tag: row})
            first = archive(report, packages, root / "a")
            self.assertEqual(first, archive(report, packages, root / "b"))
            with zipfile.ZipFile(root / "a" / first[tag]["file"]) as result:
                self.assertEqual(result.namelist(), ["app/test.txt", "receipt.json"])
            with self.assertRaises(ValueError):
                archive(report, packages, root / "a")
            (source / "receipt.json").write_bytes(b"changed")
            with self.assertRaisesRegex(ValueError, "changed archive entry"):
                archive(report, packages, root / "changed")
            self.assertFalse((root / "changed").exists())


if __name__ == "__main__":
    unittest.main()
