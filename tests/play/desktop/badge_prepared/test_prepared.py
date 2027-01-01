"""Offline mutations of the same checks used by the .NET process runner."""
import json
from pathlib import Path
from runpy import run_path
import tempfile
import unittest


CHECK = run_path(str(Path(__file__).with_name("check.py")))


class PreparedEvidence(unittest.TestCase):
    def setUp(self):
        self.save = Path(self.enterContext(tempfile.TemporaryDirectory()))
        self.request = "a" * 32
        self.empty = CHECK["BASE"]["EMPTY"]
        self.ticket = CHECK["ticket"](self.request, "B", 6)
        self.pending = dict(self.ticket, state="pending")
        self.originals = {}
        self.images = []
        for name in ("ledger", "credential", "progress"):
            parent = self.save / "badge" / ("ledger" if name == "ledger" else "client")
            parent.mkdir(exist_ok=True, parents=True)
            target = parent / (name + ".json")
            target.write_bytes(CHECK["encode"](name, dict(balance=0, requests=[]) if name == "ledger" else self.empty))
            self.originals[name] = target
        values = [self.pending, dict(balance=0, requests=[self.pending]),
                  dict(balance=0, requests=[self.ticket]), self.ticket, self.ticket]
        for i, (name, value) in enumerate(zip(CHECK["ORDER"], values, strict=True)):
            path = Path(str(self.originals[name]) + f".{i:032x}.tmp")
            path.write_bytes(CHECK["encode"](name, value))
            self.images.append(path)

    def check_draft(self):
        request, paths = CHECK["draft"](self.save, "B", 6)
        self.assertEqual(request, self.request)
        self.assertEqual(paths, [p.relative_to(self.save).as_posix() for p in self.images])

    def test_all_five_images_and_initial_documents_are_bound(self):
        self.check_draft()
        for path in [*self.images, *self.originals.values()]:
            raw = path.read_bytes()
            path.write_bytes(raw + b" ")
            with self.subTest(path=path), self.assertRaises(ValueError):
                self.check_draft()
            path.write_bytes(raw)
        self.check_draft()

    def test_wrong_version_and_premature_publication(self):
        with self.assertRaises(ValueError):
            CHECK["draft"](self.save, "A", 6)
        self.originals["credential"].write_bytes(self.images[0].read_bytes())
        with self.assertRaises(ValueError):
            self.check_draft()

    def test_wrong_move_order_or_duplicate_flush(self):
        record = dict(killed=True, code=1, command=["dotnet", "A/bin/Latency.dll", "live", "8", "8", "2"])
        (self.save / "first.json").write_text(json.dumps(record))
        (self.save / "first.stderr").touch()
        rows = [dict(phase="opened", started=0, flushed=0, moved=[]),
                dict(phase="prepared", started=5, flushed=5, moved=[]),
                dict(phase="cut", started=5, flushed=5, moved=["credential", "ledger"])]

        def read(**changes):
            records = rows[:2] + [dict(rows[-1], **changes)]
            (self.save / "first.stdout").write_text("\n".join(map(json.dumps, records)))
            return CHECK["actor"](self.save, "first", "A", 8, 8, 2)

        self.assertEqual(read(), rows[-1])
        with self.assertRaises(ValueError):
            read(moved=["ledger", "credential"])
        with self.assertRaises(ValueError):
            read(started=10, flushed=10)


if __name__ == "__main__":
    unittest.main()
