"""Device-free Lab packaging controls. All mutable inputs live in a fresh fixture."""
from hashlib import sha256
import importlib.util
import json
from pathlib import Path
from tempfile import TemporaryDirectory
import unittest
from unittest.mock import patch
import zipfile


HERE = Path(__file__).resolve().parent
spec = importlib.util.spec_from_file_location("starlight_lab_package", HERE / "package.py")
lab = importlib.util.module_from_spec(spec)
spec.loader.exec_module(lab)


def write(folder, files):
    for name, data in files.items():
        path = folder / name
        path.parent.mkdir(exist_ok=True, parents=True)
        path.write_bytes(data)


def pins(files):
    return {k: sha256(v).hexdigest() for k, v in files.items()}


class LabTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        temp = TemporaryDirectory()
        cls.addClassCleanup(temp.cleanup)
        cls.root = Path(temp.name).resolve()
        cls.kit, cls.code, cls.record = (cls.root / k for k in ("shop", "code", "record"))
        cls.shop = cls.kit / "offline/StarlightShop"
        cls.project = cls.code / "StarlightCode"
        cls.assets = {k: k.encode() for k in lab.run.PROJECT}
        cls.edited = cls.assets | {"assets/scene.json": b"right opacity .5"}
        sdk = {f"lib{i}.dll": bytes([i]) for i in range(13)}
        app = sdk | {k: k.encode() for k in ("Counter.dll", "Counter.deps.json", "Counter.runtimeconfig.json")}
        game = {"project/" + n: v for n, v in cls.assets.items()}
        shop = game | {"app/" + n: v for n, v in app.items()} | {f"runtime/{i}": b"x" for i in range(196)}
        source = game | {"sdk/" + n: v for n, v in sdk.items()} | {f"{i}.cs": b"src" for i in range(21)}
        write(cls.shop, shop)
        write(cls.project, source)
        write(cls.record / "StarlightCode", source)
        cls.kit_doc = dict(task="RFFLOW-02-KIT", schema=1, buildPin="b", offline=dict(files=pins(shop)))
        cls.code_doc = dict(task="RFFLOW-01-CS", schema=1, buildPin="b", files=pins(source), sha256="zip")
        write(cls.record, {"kit.json": json.dumps(cls.code_doc).encode()})
        evidence = {f"{i}.rgba": bytes([i]) for i in range(10)}
        cls.expected = {"StarlightShop/" + k: v for k, v in shop.items()} | {
            "StarlightCode/" + k: v for k, v in source.items()}
        for label, mode, assets in (("A", "play", cls.assets), ("B", "play-b", cls.edited)):
            frames = evidence | {"play.json": label.encode()}
            write(cls.record / mode / "project", assets)
            write(cls.record / mode / "app", app)
            write(cls.record / mode / "evidence", frames)
            cls.expected.update({"Samples/" + label + "/" + k: v for k, v in frames.items()})
        modes = ("play", "play-b")
        cls.record_doc = dict(task="RFFLOW-01-CS-LIVE", schema=1, buildPin="b", archive="zip",
                              files=pins({f.relative_to(cls.record).as_posix(): f.read_bytes()
                                          for f in cls.record.rglob("*") if f.is_file()}),
                              counter={m: pins(app)["Counter.dll"] for m in modes}, states={m: {} for m in modes})
        cls.samples = {f"{folder}/{n}": b"json" for folder in lab.examples.PROFILES.values()
                       for n in lab.examples.FILES}
        cls.samples["01-scene/scene.json"] = cls.edited["assets/scene.json"]
        cls.expected.update({"StarlightAssets/" + k: v for k, v in cls.samples.items()})
        write(cls.root, {"Review.py": b"review", "Start.txt": b"start"})
        cls.expected.update({"Review.py": b"review", "Start.txt": b"start"})
        cls.expected.update({name: (lab.run.ROOT / name).read_bytes() for name in lab.LIBRARIES})

    def setUp(self):
        self.enterContext(patch.object(lab, "HERE", self.root))
        self.enterContext(patch.object(lab.run, "play_check", return_value={}))
        self.enterContext(patch.object(lab.run, "play_pair"))
        self.enterContext(patch.object(lab.examples, "example_files", return_value=self.samples))
        self.args = self.fixture()

    def fixture(self, **replace):
        args = []
        for root, doc in ((self.kit, self.kit_doc), (self.code, self.code_doc), (self.record, self.record_doc)):
            if root == self.record:
                doc = dict(doc, kitPin=args[3]) | replace
            raw = json.dumps(doc).encode()
            write(root, {"summary.json": raw})
            args.extend([root, sha256(raw).hexdigest()])
        # Substitute approved fixture pins only. The real CLI has no override.
        self.enterContext(patch.object(lab, "APPROVED", tuple(args[1::2])))
        return args

    def test_archive(self):
        prior = None
        for name in ("copy", "离线 副本"):
            out = self.root / name
            pin = lab.make(*self.args, out)
            data = (out / "summary.json").read_bytes()
            self.assertEqual(pin, sha256(data).hexdigest())
            summary = json.loads(data)
            self.assertEqual(summary["files"], pins(self.expected))
            self.assertEqual(len(self.expected), 323)
            folder = out / "StarlightLab"
            self.assertEqual({f.relative_to(folder).as_posix(): f.read_bytes() for f in folder.rglob("*")
                              if f.is_file()}, self.expected)
            archive = out / "StarlightLab.zip"
            self.assertEqual(sha256(archive.read_bytes()).hexdigest(), summary["sha256"])
            with zipfile.ZipFile(archive) as z:
                self.assertEqual(z.namelist(), ["StarlightLab/" + n for n in sorted(self.expected)])
                for entry, n in zip(z.infolist(), sorted(self.expected), strict=True):
                    self.assertEqual(entry.date_time, (1980, 1, 1, 0, 0, 0))
                    self.assertEqual(z.read(entry), self.expected[n])
            if prior:
                self.assertEqual(data, prior)
            prior = data
            with self.assertRaises(ValueError):
                lab.make(*self.args, out)
            self.assertEqual((out / "summary.json").read_bytes(), data)

    def test_foreign_and_mixed_pins(self):
        for i in (1, 3, 5):
            bad = self.args.copy()
            bad[i] = "0" * 64
            with self.assertRaises(ValueError):
                lab.collect(*bad)
        for fields in (dict(buildPin="another"), dict(kitPin="other"), dict(archive="other")):
            with self.assertRaisesRegex(ValueError, "mixed lab builds"):
                lab.collect(*self.fixture(**fields))

    def test_wrong_b_even_with_matching_record_inventory(self):
        path = self.record / "play-b/project/assets/scene.json"
        try:
            path.write_bytes(self.assets["assets/scene.json"])
            files = self.record_doc["files"] | {"play-b/project/assets/scene.json": sha256(path.read_bytes()).hexdigest()}
            with self.assertRaisesRegex(ValueError, "wrong sample inputs: B"):
                lab.collect(*self.fixture(files=files))
        finally:
            path.write_bytes(self.edited["assets/scene.json"])

    def test_missing_changed_and_extra(self):
        for folder, name in ((self.shop, "app/Counter.dll"), (self.project, "sdk/lib0.dll"),
                             (self.record, "play/evidence/0.rgba")):
            target = folder / name
            raw = target.read_bytes()
            extra = folder / "extra.txt"
            try:
                target.unlink()
                with self.assertRaises(ValueError):
                    lab.collect(*self.args)
                target.write_bytes(raw + b"x")
                with self.assertRaises(ValueError):
                    lab.collect(*self.args)
                target.write_bytes(raw)
                extra.write_bytes(b"private")
                with self.assertRaises(ValueError):
                    lab.collect(*self.args)
            finally:
                target.write_bytes(raw)
                extra.unlink(missing_ok=True)

    def test_protected_output(self):
        for parent in (self.kit, self.code, self.record):
            target = parent / "nested"
            with self.assertRaises(ValueError):
                lab.make(*self.args, target)
            self.assertFalse(target.exists())

    def test_change_during_packaging(self):
        build, data = lab.collect(*self.args)
        out = self.root / "unstable"
        with patch.object(lab, "collect", side_effect=[(build, data), (build, {})]):
            with self.assertRaises(ValueError):
                lab.make(*self.args, out)
        self.assertFalse((out / "summary.json").exists())


if __name__ == "__main__":
    unittest.main()
