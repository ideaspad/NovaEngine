"""CPU counterexamples. No game or issuer process is launched."""
from copy import deepcopy
from hashlib import sha256
from pathlib import Path
from runpy import run_path
from tempfile import TemporaryDirectory
from types import SimpleNamespace
import unittest
from uuid import UUID

iso = SimpleNamespace(**run_path(str(Path(__file__).with_name("run.py"))))


def cases():
    result, i = {}, 0
    for target in iso.GAMES:
        group = result[target] = {}
        for step, game, version in iso.plan(target):
            root = Path.cwd() / target / "Nova" / game.lower() / "preview"
            i += 1
            row = group[step] = dict(saveRoot=str(root), version=version, launchNs=i*2, endNs=i*2+1, session=str(i))
            row["firstAction"] = "launch" if game == "Starfall" else "ground-zh"
            if game == "Starfall":
                row.update(opening=[] if step == "peer-a" else ["id"], requests=["id"],
                           ledgers=dict(opening="a", final="a"))
            else:
                point = dict(chinese=True, grounded=True, launched=False, aboveFloor=0, landings=1, pixels="screen")
                row.update(requests={f"{i}/1": "ground-zh"}, milestones={k: dict(point) for k in (
                    "ground-zh", "launch", "switch-at-400", "first-ground", "relaunch")})
    return result


def inputs():
    return {g: dict(profile="preview", application=g.lower(), sdkPin="0"*64, trustPin="0"*64,
                    exePin="a"*64, hostPin="b"*64, baselinePin=str(i)*64,
                    **{v: dict(version=v, **{field: v.lower()*64 for field in iso.update.FILES}) for v in "AB"})
            for i, g in enumerate(iso.GAMES)}


class Isolation(unittest.TestCase):
    def test_profiles_and_installations(self):
        baseline = inputs()
        iso.scope(baseline)
        for key, value in (("application", "starfall"), ("profile", "pack"), ("trustPin", "1"*64),
                           ("sdkPin", "2"*64), ("baselinePin", "0"*64)):
            wrong = deepcopy(baseline)
            wrong["Starport"][key] = value
            with self.subTest(field=key), self.assertRaises(ValueError):
                iso.scope(wrong)

    def test_one_local_directory_per_group(self):
        rows = cases()
        iso.check_sequence(rows)
        first = rows["Starfall"]
        for step in ("stage-a", "cold-b"):
            first[step]["saveRoot"] = rows["Starport"]["peer-a"]["saveRoot"]
        with self.assertRaisesRegex(ValueError, "share one"):
            iso.check_sequence(rows)
        for step in ("peer-a", "peer-again"):
            first[step]["saveRoot"] = rows["Starport"]["stage-a"]["saveRoot"]
        with self.assertRaisesRegex(ValueError, "share one"):
            iso.check_sequence(rows)

    def test_wrong_order_version_or_session(self):
        for key, wrong in (("version", "B"), ("session", "1"), ("launchNs", 1)):
            rows = cases()
            rows["Starport"]["peer-again"][key] = wrong
            with self.subTest(field=key), self.assertRaisesRegex(ValueError, "order"):
                iso.check_sequence(rows)

    def test_badge_loss_or_replacement(self):
        for key, wrong in (("opening", []), ("requests", ["new"]), ("ledgers", dict(opening="a", final="b"))):
            rows = cases()
            rows["Starport"]["peer-again"][key] = wrong
            with self.subTest(field=key), self.assertRaisesRegex(ValueError, "badge"):
                iso.check_sequence(rows)

    def test_landing_or_first_gesture_changed(self):
        rows = cases()
        last = rows["Starfall"]["peer-again"]
        last["milestones"]["relaunch"]["pixels"] = "denied"
        with self.assertRaisesRegex(ValueError, "relaunch"):
            iso.check_sequence(rows)
        last["requests"] = rows["Starfall"]["peer-a"]["requests"]
        with self.assertRaisesRegex(ValueError, "gestures"):
            iso.check_sequence(rows)

    def test_first_action_uses_actual_edges(self):
        state = dict(screen="Playing", ticks=0, gems=0, lives=3, x=336)
        down = dict(name="launch-down", number=3, mouse=["down", 480, 490], edges=[1])
        up = dict(name="launch", number=4, mouse=["up", 480, 490], edges=[2], observation=dict(state=state))
        trace = dict(frames=[dict(edges=[]), down, up])
        self.assertEqual(iso.first_action(trace, "Starfall")["state"], state)
        up["mouse"][1] += 1
        with self.assertRaisesRegex(ValueError, "operation"):
            iso.first_action(trace, "Starfall")
        rows = cases()
        rows["Starport"]["peer-again"]["firstAction"] = "claim"
        with self.assertRaisesRegex(ValueError, "operation"):
            iso.check_sequence(rows)

    def test_stage_then_first_frame_keep_old_health_and_slot(self):
        inp = inputs()["Starport"]
        slot = dict(Id=str(UUID(int=1)))
        ready = dict(journal=dict(Ready=slot, Current=None), pin="ready")
        done = dict(journal=dict(Ready=None, Current=slot), pin="selected", attempt=str(UUID(int=2)))
        before = iso.expected_store(inp, "A", {}, ready, {})
        after = iso.expected_store(inp, "B", {}, done, before)
        prefix = "business/" + inp["baselinePin"] + "/"
        self.assertEqual(after["business/health-00.json"], "A")
        self.assertEqual(after["business/health-01.json"], "B")
        self.assertEqual(before[prefix + "writer.lock"], sha256(UUID(int=1).bytes_le).hexdigest())
        self.assertEqual(after[prefix + "writer.lock"], sha256(UUID(int=2).bytes_le).hexdigest())
        self.assertEqual({k for k in after if after[k] != before.get(k)}, {
            "business/health-01.json", "business/health.lock", prefix+"selection.json", prefix+"writer.lock"})

    def test_stamp_peer_and_extra_file(self):
        with TemporaryDirectory() as path:
            local = Path(path).resolve()
            data = {}
            for game in iso.GAMES:
                root = local / "Nova" / game.lower() / "preview"
                root.mkdir(parents=True)
                iso.save(root / "health", game)
                data[game] = iso.files(root)
            iso.local_state(local, data)
            extra = root / "selection.json"
            iso.save(extra, {})
            with self.assertRaisesRegex(ValueError, "selection"):
                iso.local_state(local, data)
            extra.unlink()
            (root / "health").write_bytes(b"changed")
            with self.assertRaisesRegex(ValueError, "health"):
                iso.local_state(local, data)
            iso.save(local / "other", {})
            with self.assertRaisesRegex(ValueError, "outside"):
                iso.local_state(local, data)
            with self.assertRaisesRegex(ValueError, "digest"):
                iso.pinned(root / "health", data[game]["health"])


if __name__ == "__main__":
    unittest.main()
