"""Read-only checks on pinned UI, effect and client recordings. No game or device needed."""

from hashlib import sha256
import json
import os
from pathlib import Path
import sys
import tempfile
import unittest


def recording(name):
    prefix = f"NOVA_REF_{name}_"
    root, pin = os.environ.get(prefix + "ROOT"), os.environ.get(prefix + "PIN")
    if not root and not pin:
        raise unittest.SkipTest(f"no {name} recording selected")
    if not root or not pin:
        raise ValueError("both the recording folder and original digest are required")
    root = Path(root)
    data = (root / "summary.json").read_bytes()
    if sha256(data).hexdigest() != pin:
        raise ValueError("recording summary changed")
    return root, pin, json.loads(data)


class ChoiceCapture(unittest.TestCase):
    def setUp(self):
        from acceptance.placement import contrast

        self.root, pin, self.summary = recording("CONTRAST")
        self.source, self.source_pin, self.original = recording("INTENT")
        self.assertEqual(self.summary.get("source"), self.source_pin,
                         "order comparison must use the original menu recording")
        self.result = contrast.verify(self.root, pin, self.source, self.source_pin)

    def test_read_only_order_pairs_with_same_seeds(self):
        from acceptance.placement import contrast

        self.assertEqual((self.summary["task"], self.original["mode"]), ("RFFLOW-03-CONTRAST", "scripted"))
        result = self.result
        self.assertEqual(result["selection"]["calls"], 30)
        self.assertEqual(result["selection"]["totals"]["cache"], 0)
        self.assertEqual(set(result["groups"]), set(contrast.PROMPTS))
        for row in result["groups"].values():
            self.assertEqual(sum(row[key] for key in ("first", "second", "blocked", "decline")), 6)
            self.assertLessEqual(row["bothCorrect"] * 2, row["correct"])
        # Never make a test pass contingent on a particular model score.
        print(json.dumps(result["groups"], sort_keys=True))

    def test_model_cannot_resolve_its_own_scope_or_authorize_a_preview(self):
        # Replay the actual answers on the corresponding original displays.
        # The recorded host cannot open an app, approve or write a patch.
        from acceptance.placement import boundary, contrast, verify_intent

        merge = self.source / "live" / "merge"
        cases = verify_intent._json(merge / "summary.json", self.original["mergePin"])["cases"]
        menus = contrast.source_menus(self.source, self.source_pin)
        views = []
        for name in verify_intent.CASES:
            pins = cases["reordered"]["conflict"] if name == "reordered/conflict" else cases[name]
            directory = merge / name / "a"
            proof = boundary.replay.inspect_trace(directory, pin=pins["a"])
            views.append((directory, proof))
        denied, proposed, stopped = 0, 0, 0
        for index, case in enumerate(contrast.schedule(menus), 1):
            name = f"{index:02d}.json"
            reply = verify_intent._json(self.root / "turns" / name, self.summary["turns"][name])
            decision = reply["decision"]
            if decision["action"] in ("blocked", "decline"):
                stopped += 1
                continue
            directory, proof = views[case["view"]]
            host = boundary.Recorded(directory, proof)
            host.policy.update(target=None, point=None, write=0.3)
            # No independent target exists, even for a perfectly plausible ID and value.
            menu = boundary.PlacementMenu(host, proof, locate=boundary.replay.locate)
            self.assertCountEqual(menu.items, case["items"])
            with self.assertRaisesRegex(ValueError, "outside approved intent"):
                menu.prepare(decision)
            denied += 1
            requested = contrast.COORDINATES.get(case["name"])
            if requested is None:
                continue
            # Explicit selection is independent of the option returned by the model.
            slot = "16" if case["name"] == "left" else "17"
            x = requested[0]
            host.policy.update(target=dict(boundary.ADDRESS, placements=[slot, "4"]), point=requested,
                               region=[x - 12, 246, x + 12, 270], red=[255, 143])
            with self.assertRaisesRegex(ValueError, "changed placement evidence"):
                menu.prepare(decision)
            fresh = boundary.PlacementMenu(host, proof, locate=boundary.replay.locate)
            if contrast.judge(case, decision)[1]:
                request = fresh.prepare(decision)
                self.assertEqual(request["target"], host.policy["target"])
                self.assertEqual(request["write"], 0.3)
                proposed += 1
            else:
                with self.assertRaisesRegex(ValueError, "outside approved intent"):
                    fresh.prepare(decision)
        self.assertEqual(denied + stopped, 30)
        self.assertEqual(proposed, sum(self.result["groups"][key]["correct"] for key in ("left", "right")))
        print(json.dumps(dict(noScopeRefusals=denied, stops=stopped, explicitlyScopedProposals=proposed)))


class PlacementCapture(unittest.TestCase):
    def test_proposals_and_approvals_survive_conflict_and_disk_restart(self):
        from acceptance.placement import run

        root, pin, summary = recording("INTENT")
        self.assertEqual((summary.get("task"), summary.get("schema")), ("RFFLOW-03-PUBLIC", 1))
        result = run.verify(root, pin)
        self.assertEqual(result["pin"], pin)
        self.assertIn(summary["mode"], ("scripted", "model"))
        self.assertEqual(result["mode"], summary["mode"])
        self.assertEqual(result["mergePin"], summary["mergePin"])
        self.assertEqual((result["choices"], result["commits"], result["staleRefusals"]), (3, 2, 1))
        for flag in ("verified", "preserved", "frameEvidence", "diskIdentityChecked"):
            self.assertIs(result[flag], True)
        self.assertIs(result["relocated"], False)
        first, second = result["restarts"]
        self.assertNotEqual(first["session"], second["session"])
        self.assertEqual(first["image"], second["image"])
        self.assertRegex(first["image"], r"^[0-9a-f]{64}$")


class ReopenCapture(unittest.TestCase):
    def test_development_game_reopens_the_saved_sources(self):
        from consumer.reopen import run

        root, pin, _ = recording("REOPEN")
        report = run.verify(root, pin)
        self.assertEqual((report["task"], report["schema"]), (run.TASK, 1))
        self.assertEqual((report["frames"], report["saves"]), (28, 14))
        checks = report["checks"]["verify"]
        self.assertEqual((checks["reopens"], checks["rewards"]), (9, 3))
        refused = {name for name, data in report["timings"].items() if not data["accepted"]}
        self.assertEqual(refused, {"sceneBad", "prefabBad", "uiBad", "vfxBad"})
        self.assertEqual(set(checks["rejected"]), refused)
        print(json.dumps(report["timings"], sort_keys=True))


class ReopenPair(unittest.TestCase):
    """Combine only captures of the same installed game, even if pack buildId survived a source-only edit."""

    def test_kit(self):
        _, _, opened = recording("REOPEN")
        _, pin, kit = recording("KIT")
        self.assertEqual(opened["kitPin"], pin)
        self.assertEqual(opened["buildPin"], kit["buildPin"])
        folder = "StarlightShop/"
        offline = {k.removeprefix(folder): v for k, v in opened["files"].items() if k.startswith(folder)}
        self.assertEqual(offline, kit["offline"]["files"])

    def _game(self, original, prefix):
        _, _, opened = recording("REOPEN")
        self.assertEqual(opened["buildPin"], original["buildPin"])
        files = original["files"]
        for subtree, location in (("app/", "source/"), ("runtime/", "source/"), ("project/", "play/")):
            root = prefix + location
            before = {k.removeprefix(root): v for k, v in files.items() if k.startswith(root + subtree)}
            after = {k.removeprefix("StarlightShop/"): v for k, v in opened["files"].items()
                     if k.startswith("StarlightShop/" + subtree)}
            self.assertTrue(before, subtree)
            self.assertEqual(before, after)
        self.assertEqual(files[prefix + "play/evidence/initial.rgba"], opened["files"]["evidence/initial.rgba"])

    def test_interaction(self):
        self._game(recording("INTERACTION")[2], "regression/")

    def test_flow(self):
        self._game(recording("FLOW")[2], "")


class PlayableKit(unittest.TestCase):
    def test_both_archives_match_the_development_copy(self):
        from consumer.portable import test_portable

        kit = test_portable.kit
        root, pin, _ = recording("KIT")
        doc = kit.run.pinned(root / "summary.json", pin)
        self.assertEqual((doc["task"], doc["schema"]), ("RFFLOW-02-KIT", 1))
        self.assertRegex(doc["buildPin"], r"^[a-f0-9]{64}$")
        for profile, archive in (("slim", "StarlightShop.zip"),
                                 ("offline", "StarlightShop-offline-win-x64.zip")):
            with self.subTest(package=profile):
                row = doc[profile]
                self.assertEqual(row["archive"], archive)
                test_portable.check_archive(root, row, profile == "offline")
                self.assertEqual(kit.run.inventory(root / profile / kit.FOLDER), row["files"])
        slim, offline = doc["slim"]["files"], doc["offline"]["files"]
        shared = {name: digest for name, digest in offline.items() if not name.startswith("runtime/")}
        self.assertEqual(set(slim), set(shared))
        self.assertEqual([name for name in slim if slim[name] != shared[name]], ["Play.cmd"])
        for folder, expected in (("runtime/", kit.RUNTIME), ("project/", kit.PROJECT)):
            files = {n.removeprefix(folder): digest for n, digest in offline.items() if n.startswith(folder)}
            self.assertEqual(sha256(kit.run.encode(files)).hexdigest(), expected)


class StorefrontCapture(unittest.TestCase):
    def test_one_scene_override_can_also_change_the_button(self):
        from consumer.portable import scope

        root, _, summary = recording("FLOW")
        # Take both play.json digests from the separately pinned parent record.
        views = [(root / name / "evidence", summary["files"][name + "/evidence/play.json"])
                 for name in ("play", "play-b")]
        strict = scope.compare(*views, "sword")
        both = scope.compare(*views, "sword-and-gem")
        self.assertEqual((both["before"]["opacity"], both["after"]["opacity"]), (1, 0.5))
        self.assertEqual((strict["before"], strict["after"]), (both["before"], both["after"]))
        counts = summary["playChanges"]["initial"]
        expected = {"sword": counts["sword"], "gem": counts["button"]}
        self.assertEqual(strict["byRegion"], expected)
        self.assertFalse(strict["matches"])
        self.assertEqual(strict["outsideChanges"], counts["button"])
        self.assertIsNotNone(strict["firstOutside"])
        self.assertTrue(both["matches"])
        self.assertEqual(both["byRegion"], expected)
        self.assertEqual(both["changedPixels"], sum(expected.values()))
        self.assertEqual(both["outsideChanges"], 0)
        self.assertIsNone(both["firstOutside"])

    def test_game_and_pair_of_playable_variants(self):
        from consumer import run

        root, pin, summary = recording("FLOW")
        self.assertEqual(summary.get("task"), "RFFLOW-01")
        # The early smoke run only captured one playable variant. It cannot
        # establish that the player's sword also changed after the source edit.
        self.assertEqual((summary["processes"], summary["evidenceFrames"]), (7, 21))
        self.assertNotEqual(summary["play"]["session"], summary["playB"]["session"])
        for variant in ("play", "playB"):
            self.assertEqual((summary[variant]["inputs"], summary[variant]["frames"]), (14, 10))
        self.assertEqual(len(summary["playChanges"]), 10)
        for delta in summary["playChanges"].values():
            self.assertGreater(delta["button"], 0)
            self.assertGreater(delta["sword"], 0)
        with tempfile.TemporaryDirectory() as temp:
            work = Path(temp)
            report_pin = run.verify(work, root, pin)
            data = (work / "results.json").read_bytes()
            self.assertEqual(sha256(data).hexdigest(), report_pin)
            report = json.loads(data)
            self.assertEqual(report["recordPin"], pin)
            self.assertEqual(report["buildPin"], summary["buildPin"])
            self.assertEqual(set(report["reports"]), {"source", "visual"})
            for name, digest in report["reports"].items():
                self.assertEqual(sha256((work / f"{name}.json").read_bytes()).hexdigest(), digest)


class InteractionCapture(unittest.TestCase):
    def test_original_inputs_failed_readback_retry_and_regression(self):
        from consumer import interact

        root, pin, summary = recording("INTERACTION")
        self.assertEqual(summary.get("task"), "RFFLOW-02")
        self.assertEqual((summary["frames"], summary["images"]), (25, 24))
        self.assertEqual((summary["inputs"], summary["events"]), (14, 10))
        original = (root / "regression/summary.json").read_bytes()
        self.assertEqual(sha256(original).hexdigest(), summary["regressionPin"])
        regression = json.loads(original)
        self.assertEqual(regression["buildPin"], summary["buildPin"])
        self.assertEqual(regression["evidenceFrames"], 21)
        self.assertEqual(regression["playB"]["frames"], 10)
        with tempfile.TemporaryDirectory() as temp:
            work = Path(temp)
            report_pin = interact.verify(work, root, pin)
            data = (work / "results.json").read_bytes()
            self.assertEqual(sha256(data).hexdigest(), report_pin)
            report = json.loads(data)
            self.assertEqual(report["recordPin"], pin)
            for key in ("session", "pid", "tracePin", "regressionPin", "buildPin", "buildId"):
                self.assertEqual(report[key], summary[key])
            self.assertEqual(set(report["reports"]), {"interactions", "stars", "viewports"})
            for name, digest in report["reports"].items():
                self.assertEqual(sha256((work / f"{name}.json").read_bytes()).hexdigest(), digest)
            rerun = (work / "regression/results.json").read_bytes()
            self.assertEqual(sha256(rerun).hexdigest(), report["regression"])
            self.assertEqual(json.loads(rerun)["recordPin"], summary["regressionPin"])


class CompositionCapture(unittest.TestCase):
    def test_composed_frames_match_reference_and_each_other(self):
        from effects.compose import run

        root, pin, _ = recording("COMPOSITE")
        run.verify(root, pin)


class AllocationCapture(unittest.TestCase):
    def test_paired_layout_commands_and_thread_allocations(self):
        from effects.compare.allocation import run

        root, pin, _ = recording("ALLOCATION")
        report = run.verify(root, pin)
        result = report["result"]
        self.assertEqual((result["warmup"], result["samples"]), (1200, 3000))
        self.assertEqual(set(result["sides"]), {"A", "B"})
        # Pair the same effect implementation across builds. A change in speed
        # or a lower allocation count is not a prerequisite for replay.
        for side, data in result["sides"].items():
            self.assertEqual(data["commands"], run.COMMANDS)
            for values in data["bytes"].values():
                total = sum(value for key, value in values.items() if key != "total")
                self.assertEqual(total, values["total"])
            print(json.dumps({side: data["bytesPerFrame"]}, sort_keys=True))


class EffectVersionCapture(unittest.TestCase):
    def test_compare_each_algorithm_across_two_verified_campaigns(self):
        from frame_versions import compare

        before, old_pin, _ = recording("FXBASE")
        after, new_pin, _ = recording("FX")
        result = compare(before, old_pin, after, new_pin)
        self.assertEqual(len(result["pairs"]), 10)
        self.assertGreater(result["framesPerVersion"], 0)
        print(json.dumps({"versions": result}, sort_keys=True))


class EffectCostCapture(unittest.TestCase):
    def test_formal_runs_match_recorded_work_and_timings(self):
        from effects.compare import run
        from frame_intervals import analyze

        root, pin, summary = recording("FX")
        self.assertEqual(summary["profile"], "full")
        run.verify(root, pin)
        intervals = analyze(root, summary["reports"]["metrics.json"])
        self.assertEqual(len(intervals), 10)
        print(json.dumps({"intervals": intervals}, sort_keys=True))
        self.assertIs(summary["matched"], True)
        if summary["gpuComplete"] is not True:
            self.skipTest("GPU timestamps are incomplete")
        self.assertIs(summary["fullComparison"], True)


class UiCostCapture(unittest.TestCase):
    def test_formal_cpu_distributions_match_recorded_steps(self):
        # The standalone reader imports its sibling oracle by name.
        sys.path.insert(0, str(Path(__file__).resolve().parent / "ui/compare"))
        try:
            import oracle
            import report
        finally:
            del sys.path[0]
        root, _, summary = recording("UI")
        self.assertEqual(summary["task"], "RFUI-03")
        self.assertIs(summary["trial"], False)
        self.assertIs(summary["passed"], True)
        data = (root / "report/summary.json").read_bytes()
        self.assertEqual(sha256(data).hexdigest(), summary["report"])
        self.assertEqual(summary["report"], summary["artifacts"]["report/summary.json"])
        observed = report.analyze(root / "cpu")
        self.assertEqual(observed["profile"], "full")
        oracle.same(observed, json.loads(data), "CPU report")
        for name, result in observed["runs"].items():
            self.assertEqual(result["sha256"], summary["artifacts"][f"cpu/{name}.jsonl"])
            self.assertEqual(result["sample"]["missing"], 0)
