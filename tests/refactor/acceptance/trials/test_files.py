"""Synthetic public examples for the two common file-tool arms."""

from concurrent.futures import ThreadPoolExecutor
from hashlib import sha256
import json
import os
from pathlib import Path
import tempfile
import time
import unittest
from unittest.mock import patch

import files


DOC = "子目录/demo.txt"
RAW = '\ufeff标题\r\n数字 = 10\r\n"原文"🌐\r\n'.encode()


class FileTasks(unittest.TestCase):
    def setUp(self):
        work = tempfile.TemporaryDirectory()
        self.addCleanup(work.cleanup)
        self.root = Path(work.name).resolve() / "project"
        self.source = self.root / DOC
        self.source.parent.mkdir(parents=True)
        self.source.write_bytes(RAW)
        self.hidden = self.root / "other"
        self.hidden.write_bytes(b"untouched")
        self.case = dict(project=self.root, read=[DOC], write=[DOC])
        self.state = dict(deadline_ns=time.monotonic_ns() + 30_000_000_000)

    def call(self, action, **args):
        result = files.execute(action, args, self.case, self.state)
        self.assertLessEqual(len(json.dumps(result["data"], ensure_ascii=False).encode()), 2000)
        self.assertLessEqual(len(json.dumps(result, ensure_ascii=False).encode()), 2400)
        return result

    def ok(self, result):
        self.assertTrue(result["ok"], result["code"])
        return result["data"]

    def fails(self, result, code):
        self.assertEqual(result, dict(ok=False, code=code, data={}))

    def read(self, offset=0):
        return self.ok(self.call("read", path=DOC, offset=offset))

    def edit(self, version=1, old="10", new="200"):
        return self.call("edit", path=DOC, version=version, old=old, new=new)

    def unchanged(self, raw=RAW):
        self.assertEqual(self.source.read_bytes(), raw)
        self.assertEqual(list(self.source.parent.iterdir()), [self.source])
        self.assertEqual(self.hidden.read_bytes(), b"untouched")

    def test_same_tools_and_read_only_ledger(self):
        a, b = (files.definitions(arm, self.case) for arm in ("base", "plus"))
        self.assertEqual(a, b)
        self.assertEqual(set(a), {"files", "read", "find", "edit"})
        self.assertEqual(files.inventory(self.case), {DOC: sha256(RAW).hexdigest()})
        self.assertEqual(self.ok(self.call("files", offset=0)), dict(files=[dict(path=DOC, write=True)], next=None))
        self.case["write"] = []
        self.read()
        self.fails(self.edit(), "not_allowed")
        self.case["read"] = []
        self.assertEqual(files.inventory(self.case), {})
        self.assertEqual(self.ok(self.call("files", offset=0))["files"], [])
        self.unchanged()

    def test_pages_are_exact_byte_ranges(self):
        raw = ('🌐中\r\n"\\\x01' * 800).encode()
        self.source.write_bytes(raw)
        out, pos = b"", 0
        while pos is not None:
            data = self.read(pos)
            self.assertEqual((data["start"], data["line"], data["version"]), (pos, out.count(b"\n") + 1, 1))
            self.assertGreater(data["end"], pos)
            out += data["text"].encode()
            self.assertEqual(data["end"], len(out))
            pos = data["next"]
        self.assertEqual(out, raw)
        self.assertEqual(self.read(len(raw))["text"], "")
        for offset in [1, len(raw) + 1]:
            self.fails(self.call("read", path=DOC, offset=offset), "invalid_offset")

    def test_pages_list_and_find(self):
        names = [f"第{i}份记录.txt" for i in range(111)]
        for name in names:
            (self.root / name).touch()
        self.case["read"].extend(names)
        seen, pos = [], 0
        while pos is not None:
            result = self.ok(self.call("files", offset=pos))
            seen.extend(row["path"] for row in result["files"])
            pos = result["next"]
        self.assertEqual(seen, sorted([DOC] + names))
        self.source.write_bytes(("中" * 111).encode())
        spans, pos = [], 0
        while pos is not None:
            result = self.ok(self.call("find", path=DOC, text="中中", offset=pos))
            spans.extend((hit["start"], hit["end"]) for hit in result["matches"])
            pos = result["next"]
        self.assertEqual(spans, [(i, i + 6) for i in range(0, 330, 3)])
        self.fails(self.edit(old="中中"), "ambiguous")

    def test_unique_edit_reuse_delete_and_restore(self):
        hit = self.ok(self.call("find", path=DOC, text="10", offset=0))
        change = self.edit(hit["version"])
        result = self.ok(change)
        self.assertEqual(change["counts"], {"writes": 1})
        at = RAW.index(b"10")
        self.assertEqual((result["start"], result["line"], result["end"], result["new_end"]),
                         (at, 2, at + 2, at + 3))
        updated = RAW.replace(b"10", b"200")
        self.assertEqual(result["before"], sha256(RAW).hexdigest())
        self.assertEqual(result["sha256"], sha256(updated).hexdigest())
        self.fails(self.edit(1, "200", "10"), "stale_version")
        self.unchanged(updated)
        self.ok(self.edit(result["version"], "200", "10"))
        self.unchanged()
        self.fails(self.edit(), "stale_version")
        self.ok(self.edit(self.read()["version"], '"原文"🌐', ""))
        self.unchanged(RAW.replace('"原文"🌐'.encode(), b""))

    def test_preconditions_and_literal_text(self):
        self.fails(self.edit(), "stale_version")
        self.read()
        self.fails(self.edit(new="10"), "no_change")
        self.fails(self.edit(old="不存在"), "not_found")
        self.fails(self.edit(old="\r\n"), "ambiguous")
        self.fails(self.edit(old=""), "invalid_arguments")
        self.fails(self.edit(new="\0"), "not_text")
        self.fails(self.edit(new="\ud800"), "not_text")
        self.unchanged()
        literal = 'raise AssertionError("plain text")'
        self.ok(self.edit(new=literal))
        self.unchanged(RAW.replace(b"10", literal.encode()))

    def test_binary_inventory_but_no_text_access(self):
        for raw in (b"before\0after", b"x\xff", b"\xf0\x9f"):
            self.source.write_bytes(raw)
            self.assertEqual(files.inventory(self.case)[DOC], sha256(raw).hexdigest())
            self.fails(self.call("read", path=DOC, offset=0), "not_text")
            self.fails(self.call("find", path=DOC, text="x", offset=0), "not_text")
            self.fails(self.edit(), "not_text")
            self.unchanged(raw)

    def test_invalid_inputs_and_hidden_paths(self):
        self.fails(self.call("file", offset=0), "invalid_action")
        for args in (dict(), dict(offset=-1), dict(offset=True), dict(offset=0, extra=1)):
            self.fails(self.call("files", **args), "invalid_arguments")
        self.fails(self.call("files", offset=2), "invalid_offset")
        for name in ("other", "../b", "out", DOC.upper(), DOC + ":x", DOC.replace("/", "\\")):
            self.fails(self.call("read", path=name, offset=0), "not_allowed")
            self.fails(self.call("find", path=name, text="x", offset=0), "not_allowed")
            self.fails(self.call("edit", path=name, version=1, old="x", new="y"), "not_allowed")
        self.unchanged()

    def test_reject_invalid_scopes(self):
        for name in ("../other", "./other", "/other", "a//b", "child/../other", "c:/file",
                     "other:stream", "CON.txt", "Lpt¹", "other.", "other ", "a\\b", "b/\0", DOC.upper(), DOC):
            with self.subTest(name=name), self.assertRaises(ValueError):
                files.inventory(self.case | {"read": [DOC, name]})
        for change in [dict(project=Path(".")), dict(project=self.root / "../project"), dict(write=["other"]),
                       dict(read=[32]), dict(write=[DOC, DOC]), dict(write=["not/allowed"])]:
            with self.assertRaises(ValueError):
                files.inventory(self.case | change)
        self.unchanged()

    def test_hard_link_rejected_even_after_read(self):
        self.read()
        link = self.root.parent / "hard-link"
        link.hardlink_to(self.source)
        with self.assertRaises(ValueError):
            files.inventory(self.case)
        self.fails(self.edit(), "unsafe_file")
        self.assertEqual(link.read_bytes(), RAW)
        self.unchanged()

    def test_symbolic_file_directory_and_project(self):
        root_alias = self.root.parent / "project-link"
        try:
            root_alias.symlink_to(self.root, target_is_directory=True)
        except OSError:
            self.skipTest("host does not allow symbolic links")
        (self.root / "alias").symlink_to(self.source)
        (self.root / "sub").symlink_to(self.source.parent, target_is_directory=True)
        for root, name in ((root_alias, DOC), (self.root, "alias"), (self.root, "sub/demo.txt")):
            self.case = dict(project=root, read=[name], write=[name])
            with self.assertRaises(ValueError):
                files.inventory(self.case)
            self.fails(self.call("read", path=name, offset=0), "indirect_path")
            self.fails(self.call("edit", path=name, version=1, old="10", new="20"), "indirect_path")
        self.unchanged()

    def test_new_file_with_same_name_and_contents(self):
        self.read()
        other = self.root / "replacement"
        other.write_bytes(RAW)
        original = self.source.stat()
        os.utime(other, ns=(original.st_atime_ns, original.st_mtime_ns))
        os.replace(other, self.source)
        self.fails(self.edit(), "stale_version")
        self.assertNotEqual(self.read()["version"], 1)
        self.unchanged()

    def test_digest_rechecked_after_staging(self):
        self.read()
        stamp = self.source.stat()
        other = RAW.replace(b"10", b"12")

        def intervene(fd):
            self.source.write_bytes(other)
            os.utime(self.source, ns=(stamp.st_atime_ns, stamp.st_mtime_ns))

        with patch.object(os, "fsync", side_effect=intervene):
            self.fails(self.edit(), "stale_version")
        self.unchanged(other)

    def test_expiry_and_failed_publication(self):
        self.read()
        with patch.object(os, "replace", side_effect=PermissionError("private")):
            self.fails(self.edit(), "file_unavailable")
        self.unchanged()
        self.state["deadline_ns"] = 10
        with patch.object(time, "monotonic_ns", return_value=1) as clock:
            with patch.object(os, "fsync", side_effect=lambda fd: setattr(clock, "return_value", 10)):
                self.fails(self.edit(), "timeout")
        self.fails(self.call("files", offset=0), "timeout")
        self.unchanged()

    def test_competing_calls_share_one_precondition(self):
        self.read()
        with ThreadPoolExecutor(2) as workers:
            results = list(workers.map(lambda _: self.edit(), range(2)))
        self.assertCountEqual([item["code"] for item in results], ["ok", "stale_version"])
        self.unchanged(RAW.replace(b"10", b"200"))


if __name__ == "__main__":
    unittest.main()
