"""Set NOVA_FLOW_REGRESSION to a sealed 01 root, NOVA_FLOW_INTERACTION to a 02 recording.

The first group uses private copies and local protocol messages, with no window.
The optional second group checks the game's actual save and reload sequence.
"""
from hashlib import sha256
import json
import os
from pathlib import Path
import shutil
import tempfile
import unittest
from unittest.mock import patch
from uuid import uuid4

from save_cycle import SaveCycle, SCENE, _qpc


def read(path):
    return json.loads(path.read_bytes())


def sha(path):
    return sha256(path.read_bytes()).hexdigest()


def inventory(directory):
    return {p.relative_to(directory).as_posix(): sha(p) for p in directory.rglob("*") if p.is_file()}


def revision(hashes):
    stream = b"".join(path.encode() + bytes.fromhex("00" + hashes[path]) for path in sorted(hashes))
    return sha256(stream).hexdigest()


def stamps(directory):
    return {p.relative_to(directory).as_posix(): (p.stat().st_ino, p.stat().st_mtime_ns, sha(p))
            for p in directory.rglob("*") if p.is_file()}


@unittest.skipUnless(os.name == "nt" and os.getenv("NOVA_FLOW_REGRESSION"), "set NOVA_FLOW_REGRESSION on Windows")
class SaveTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.home = Path(temp.name)
        self.regression = Path(os.environ["NOVA_FLOW_REGRESSION"])
        self.order = self.regression / "normal"
        self.broken = self.regression / "project/broken/project"
        self.a = inventory(self.order / "initial")
        self.b = inventory(self.order / "candidate")
        self.bad = inventory(self.broken)
        self.session = str(uuid4())
        self.pid = os.getpid()
        self.target = self.home / "新建 exercise"

    def cycle(self):
        return SaveCycle(self.target, self.order, self.broken)

    def request(self, phase, **changes):
        return dict(pid=self.pid, session=self.session, phase=phase, qpc=_qpc(),
                    revision=revision(self.a if phase == "save" else self.b)) | changes

    def done(self):
        return dict(pid=self.pid, session=self.session, phase="done", file="interaction.json", sha256="2"*64)

    def test_isolated_cycle(self):
        sources = [self.order / name for name in ("initial", "work", "candidate")] + [self.broken]
        before = [stamps(path) for path in sources]
        cycle = self.cycle()
        self.assertEqual(inventory(cycle.project), self.a)
        other = stamps(cycle.project)
        for phase, tree in (("save", self.b), ("broken", self.bad), ("repair", self.b)):
            request = self.request(phase)
            reply = cycle.step(request, pid=self.pid)
            self.assertEqual(reply, dict(phase=phase, session=self.session, sha256=tree[SCENE]))
            self.assertEqual(inventory(cycle.project), tree)
            current = stamps(cycle.project)
            self.assertEqual({k for k in current if current[k] != other[k]}, {SCENE})
            self.assertNotEqual(current[SCENE][0], other[SCENE][0])
            other = current
        result = cycle.finish(self.done(), pid=self.pid)
        self.assertEqual([stamps(p) for p in sources], before)
        self.assertEqual(result["hashes"], self.b)
        self.assertEqual(result["finalRevision"], revision(self.b))
        self.assertEqual(result["ticketId"], read(self.order / "edit.json")["write"]["ticketId"])
        self.assertEqual({p.name for p in self.target.iterdir()}, {"saves.jsonl", "work"})
        self.assertEqual(sha(self.target / "saves.jsonl"), result["logPin"])
        with self.assertRaises(ValueError):
            cycle.finish(self.done(), pid=self.pid)
        self.assertEqual(stamps(cycle.project), other)

    def test_bad_request_before_any_write(self):
        for change in (dict(pid=self.pid+1), dict(revision=revision(self.b)), dict(qpc=True),
                       dict(qpc=1), dict(qpc=1 << 62), dict(session="bad"), dict(override=True)):
            self.target = self.home / str(uuid4())
            cycle = self.cycle()
            original = stamps(self.target)
            with self.subTest(changed=change), self.assertRaises(ValueError):
                cycle.step(self.request("save", **change), pid=self.pid)
            self.assertEqual(stamps(self.target), original)

    def test_refuse_reordered_and_repeated_commands(self):
        cycle = self.cycle()
        with self.assertRaises(ValueError):
            cycle.step(self.request("repair"), pid=self.pid)
        self.assertEqual(inventory(cycle.project), self.a)
        self.target = self.home / "next"
        cycle = self.cycle()
        request = self.request("save")
        cycle.step(request, pid=self.pid)
        original = stamps(self.target)
        with self.assertRaises(ValueError):
            cycle.step(request, pid=self.pid)
        self.assertEqual(stamps(self.target), original)

    def test_repair_expects_last_published_version(self):
        cycle = self.cycle()
        for phase in ("save", "broken"):
            cycle.step(self.request(phase), pid=self.pid)
        original = stamps(self.target)
        with self.assertRaisesRegex(ValueError, "stale active"):
            cycle.step(self.request("repair", revision=revision(self.bad)), pid=self.pid)
        self.assertEqual(stamps(self.target), original)

    def test_wrong_second_session(self):
        cycle = self.cycle()
        cycle.step(self.request("save"), pid=self.pid)
        original = stamps(self.target)
        with self.assertRaisesRegex(ValueError, "changed session"):
            cycle.step(self.request("broken", session=str(uuid4())), pid=self.pid)
        self.assertEqual(stamps(self.target), original)

    def test_preserve_changed_dependencies(self):
        for name in (SCENE, "types.json", "assets/card.json", "assets/new.json"):
            self.target = self.home / str(uuid4())
            cycle = self.cycle()
            (cycle.project / name).write_bytes(b"new editor contents")
            original = stamps(self.target)
            with self.subTest(name=name), self.assertRaises(ValueError):
                cycle.step(self.request("save"), pid=self.pid)
            self.assertEqual(stamps(self.target), original)

    def test_refuse_log_change(self):
        cycle = self.cycle()
        cycle.step(self.request("save"), pid=self.pid)
        (self.target / "saves.jsonl").write_bytes(b"{}")
        original = stamps(self.target)
        with self.assertRaisesRegex(ValueError, "log changed"):
            cycle.step(self.request("broken"), pid=self.pid)
        self.assertEqual(stamps(self.target), original)

    def test_replace_error_stops_without_a_reply(self):
        cycle = self.cycle()
        original = stamps(self.target)
        with patch("save_cycle.os.replace", side_effect=PermissionError("test refusal")), self.assertRaises(OSError):
            cycle.step(self.request("save"), pid=self.pid)
        with self.assertRaises(ValueError):
            cycle.step(self.request("save"), pid=self.pid)
        self.assertEqual(stamps(self.target), original)

    def test_preserve_existing_folder_and_refuse_wrong_sources(self):
        self.target.mkdir()
        (self.target / "marker").write_bytes(b"preserve")
        with self.assertRaises(ValueError):
            self.cycle()
        self.assertEqual(inventory(self.target), {"marker": sha(self.target / "marker")})
        with self.assertRaises(ValueError):
            SaveCycle(self.home / "reused", self.order, self.regression / "project/stale/project")
        with self.assertRaises(ValueError):
            SaveCycle(self.order / "invalid", self.order, self.broken)
        self.assertFalse((self.home / "reused").exists())

    def test_resealed_but_unapproved_edit(self):
        root = self.home / "regression"
        order = root / "normal"
        broken = root / "project/broken/project"
        shutil.copytree(self.broken, broken)
        shutil.copytree(self.regression / "project/normal/project", root / "project/normal/project")
        for name in ("initial", "work", "candidate"):
            shutil.copytree(self.order / name, order / name)
        (order / "evidence").mkdir()
        for name in ("clear.json", "clear.rgba", "applied.json"):
            shutil.copyfile(self.order / "evidence" / name, order / "evidence" / name)
        doc = read(self.order / "edit.json")
        doc["write"]["ticketId"] = "f"*64
        (order / "edit.json").write_text(json.dumps(doc), encoding="utf-8")
        (root / "summary.json").write_text(json.dumps(dict(schema=1, task="RFFLOW-01", files=inventory(root))))
        with self.assertRaisesRegex(ValueError, "approval"):
            SaveCycle(self.target, order, broken)
        self.assertFalse(self.target.exists())


@unittest.skipUnless(os.getenv("NOVA_FLOW_INTERACTION"), "set NOVA_FLOW_INTERACTION to the sealed 02 capture")
class CaptureTests(unittest.TestCase):
    def test_same_process_and_source_versions(self):
        root = Path(os.environ["NOVA_FLOW_INTERACTION"])
        run = root / "exercise"
        reg = root / "regression"
        a = inventory(reg / "normal/initial")
        b = inventory(reg / "normal/candidate")
        bad = inventory(reg / "project/broken/project")
        evidence = run / "evidence/interaction.json"
        log = [json.loads(line) for line in (run / "saves.jsonl").read_bytes().splitlines()]
        doc = read(evidence)
        frames = {v["name"]: v for v in doc["frames"]}
        saves = read(run / "save.json")
        self.assertEqual(saves["done"]["sha256"], sha(evidence))
        self.assertEqual(saves["editPin"], sha(reg / "normal/edit.json"))
        self.assertEqual(saves["logPin"], sha(run / "saves.jsonl"))
        self.assertEqual(saves["hashes"], inventory(run / "work"))
        self.assertEqual(saves["hashes"], b)
        self.assertEqual([line["request"]["phase"] for line in log], ["save", "broken", "repair"])
        for row, start, end, active, before, after in zip(log, ("held", "released", "broken"),
                ("edited", "broken", "repaired"), (a, b, b), (a, b, bad), (b, bad, b), strict=True):
            request = row["request"]
            self.assertEqual((request["pid"], request["session"]), (doc["pid"], doc["session"]))
            self.assertEqual(row["before"], before)
            self.assertEqual(row["after"], after)
            self.assertEqual(row["writeSet"], {SCENE: after[SCENE]})
            self.assertEqual(row["revisionBefore"], revision(before))
            self.assertEqual(row["revisionAfter"], revision(after))
            self.assertEqual(request["revision"], revision(active))
            self.assertEqual(row["reply"], dict(session=doc["session"], phase=request["phase"], sha256=after[SCENE]))
            self.assertLessEqual(frames[start]["qpc"], request["qpc"])
            self.assertLessEqual(request["qpc"], row["beginQpc"])
            self.assertLessEqual(row["beginQpc"], row["endQpc"])
            self.assertLessEqual(row["endQpc"], frames[end]["qpc"])
            self.assertEqual(frames[start]["hashes"], active)
            self.assertEqual(frames[end]["hashes"], b)
            self.assertIn(SCENE, frames[end]["reads"])
            self.assertEqual(frames[end]["game"]["right"]["opacity"], .5)
            self.assertEqual(frames[end]["game"]["left"]["opacity"], 1)
            self.assertEqual(frames[end]["game"]["requests"], 0)
            self.assertEqual(frames[end]["game"]["grants"], 0)
        old_fault = read(reg / "normal/evidence/broken.json")["fault"]
        self.assertEqual(frames["broken"]["fault"], old_fault)
        self.assertIsNone(frames["repaired"]["fault"])
        self.assertEqual(frames["held"]["game"]["right"]["opacity"], 1)
        self.assertEqual(frames["released"]["game"]["requests"], 0)


if __name__ == "__main__":
    unittest.main()
