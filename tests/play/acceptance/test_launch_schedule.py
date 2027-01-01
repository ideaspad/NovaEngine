"""CPU-only scheduling tests. A trace with an early input must still fail review."""
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parent))
import play


def launch(tick_ns):
    return (
        "WIN_PRESENT frame=1 nowNs=0 doneNs=300000000\n"
        "WIN_INPUT serial=1 action=capture\n"
        "WIN_RECEIPT serial=1 frame=6 result=game\n"
        "WIN_PRESENT frame=6 nowNs=931252400 doneNs=933633900\n"
        "WIN_INPUT serial=2 action=uncapture\n"
        "WIN_RECEIPT serial=2 frame=7 result=game\n"
        f"WIN_PRESENT frame=7 nowNs=933888100 doneNs={933888100 + tick_ns}\n"
    )


class Schedule(play.Session):
    """Run the actual action sequence with a virtual monotonic clock."""
    def __init__(self, folder):
        self.work = folder
        super().__init__(self, dict(variant="changed", quick=False))
        self.clock = 0
        self.stamps = {}

    def now(self):
        return self.clock

    def advance(self, seconds):
        self.clock += round(seconds * 1e9)

    def click(self, name, x, y):
        self.stamps[name] = self.clock
        self.advance(.015)
        return self.clock

    def capture(self, name, expected):
        self.stamps[name] = self.clock
        self.advance(.040)

    def query_again(self):
        pass


class LaunchTests(unittest.TestCase):
    def setUp(self):
        self.folder = Path(self.enterContext(tempfile.TemporaryDirectory()))
        self.log = self.folder / "stdout.log"

    def schedule(self, tick):
        self.log.write_bytes(launch(tick).encode())
        session = Schedule(self.folder)
        with patch.object(play, "sleep", session.advance):
            session.starfall()
        return session

    def test_compensate_only_lost_launch_time(self):
        fast = self.schedule(4_981_400)
        self.assertEqual(fast.stamps, self.schedule(150_000_000).stamps)
        slow = self.schedule(355_295_800)
        self.assertEqual(slow.report["launchTiming"], dict(frame=7, tickNs=355_295_800, offsetNs=205_295_800))
        self.assertEqual(fast.stamps["lane2"] - fast.stamps["launch"], (3150 + 15) * play.MS)
        for action in fast.stamps:
            with self.subTest(action=action):
                delay = 0 if action in ("title", "launch") else 205_295_800
                self.assertEqual(slow.stamps[action] - fast.stamps[action], delay)

    def test_step_checker_does_not_move_recorded_inputs(self):
        # 358.1404 ms was clamped to 150 ms, then 18 x 150 ms + 64.5827 ms.
        deltas = [0, 358_140_400] + [150_000_000] * 18 + [64_582_700] + [10_000_000] * 22
        samples = [dict(frame=str(i), elapsedNs=str(dt)) for i, dt in enumerate(deltas)]
        clicks = [dict(name="launch", uncapture=dict(frame=0)), dict(name="lane2", capture=dict(frame=21))]
        with self.assertRaisesRegex(ValueError, "late or early lane2 at step 291"):
            play.battle_steps(samples, clicks)
        clicks[1] = dict(name="lane2", capture=dict(frame=42))
        play.battle_steps(samples, clicks)
        self.assertEqual(clicks[1]["inferredStepBeforeInput"], 312)

    def test_partial_line_must_be_completed(self):
        self.log.write_bytes(launch(355_295_800).encode()[:-3])

        def finish(_):
            with self.log.open("ab") as f:
                f.write(launch(355_295_800).encode()[-3:])

        with patch.object(play, "sleep", side_effect=finish) as wait:
            self.assertEqual(play.wait_for_launch(self.log)["offsetNs"], 205_295_800)
        wait.assert_called_once()

    def test_missing_launch_times_out_without_sending_lane(self):
        self.log.write_bytes(b"")
        session = Schedule(self.folder)
        with patch.object(play, "perf_counter_ns", session.now), patch.object(play, "sleep", session.advance):
            with self.assertRaises(TimeoutError):
                session.starfall()
        self.assertEqual(list(session.stamps), ["title", "launch"])

    def test_wrong_or_ambiguous_transition(self):
        good = launch(355_295_800)
        cases = [good.replace("uncapture", "capture"), good.replace("frame=7 result=game", "frame=7 result=none"),
                 good + good, launch(-1)]
        for bad in cases:
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                play.launch_timing([play.parse(line) for line in bad.splitlines()])

    def test_new_source_requires_independent_pin_and_correct_game(self):
        names = ["Game.cs", "Nova.Game.cs", "Nova.UI.cs", "Nova.Vfx.cs", "Flight.cs", "Hud.cs",
                 "Simulation.cs", "Game.Landscape.cs"]
        project = dict.fromkeys(names, "b" * 64)
        pin = "c" * 64
        play.check_scripts(project, "Starfall", "original", None)
        with self.assertRaises(ValueError):
            play.check_scripts(project, "Starfall", "original", pin)
        project["FlightStartup.cs"] = pin
        play.check_scripts(project, "Starfall", "original", pin)
        for bad in (None, "C" * 64, "0" * 64, ""):
            with self.subTest(pin=bad), self.assertRaises(ValueError):
                play.check_scripts(project, "Starfall", "original", bad)
        with self.assertRaises(ValueError):
            play.check_scripts(project, "Starport", "original", pin)
        with self.assertRaises(ValueError):
            play.check_scripts(project, "Starfall", "changed", pin)
        project[play.TRIAL] = "d" * 64
        play.check_scripts(project, "Starfall", "changed", pin)


if __name__ == "__main__":
    unittest.main()
