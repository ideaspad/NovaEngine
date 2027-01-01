"""Device-free checks for the DirectPreview export and receipt boundaries."""
import importlib.util
from pathlib import Path
import unittest


SPEC = importlib.util.spec_from_file_location("capacity_check", Path(__file__).with_name("check.py"))
capacity = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(capacity)


class PreviewChecks(unittest.TestCase):
    def test_exact_exports(self):
        methods = ["Open", "Stage", "Release", "Draw", "Query", "Close", "OpenWithCapacity"]

        def table(symbols):
            return "\n".join(f"{i + 1} {i:x} 0000a1b2 ?{name}@preview@nova@@X" for i, name in enumerate(symbols))

        check = capacity.legacy.native.preview_exports
        self.assertEqual(check(table(methods)), set(methods))
        for i, name in enumerate(methods):
            with self.subTest(missing=name), self.assertRaises(RuntimeError):
                check(table(methods[:i] + methods[i + 1:]))
        with self.assertRaises(RuntimeError):
            check(table(methods + ["Open"]))
        with self.assertRaises(RuntimeError):
            check(table(methods).replace("Draw@preview", "Draw@elsewhere"))

    def test_sequence_and_capacity(self):
        text = "contract ok (no window)\n" + "".join(
            f"capacity={count} device={index} frame={frame} vendor=9 adapter=8 draws={count + 1} pixels=1056\n"
            for index, count in enumerate([3, 1, 16, 32, 3], 1) for frame in (1, 2))
        self.assertEqual(capacity.receipts(text), (9, 8))
        for before, after in (("capacity=32", "capacity=16"), ("device=5", "device=1"), ("adapter=8", "adapter=0"),
                              ("device=4 frame=2", "device=3 frame=2"), ("draws=33", "draws=32"),
                              ("frame=2", "frame=1"), ("pixels=1056", "pixels=0")):
            with self.subTest(before=before), self.assertRaises(RuntimeError):
                capacity.receipts(text.replace(before, after))
        with self.assertRaises(RuntimeError):
            capacity.receipts(text.rsplit("\n", 2)[0])


if __name__ == "__main__":
    unittest.main()
