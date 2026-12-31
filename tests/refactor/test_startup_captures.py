"""Recheck captured business decisions. Never launch a game, browser or device."""

from hashlib import sha256
import json
import os
from pathlib import Path
import sys
import unittest

from check import HERE, RECORDS


def pinned(kind):
    key = "NOVA_REF_" + kind.upper()
    folder, pin = os.environ.get(key + "_ROOT"), os.environ.get(key + "_PIN")
    if not folder and not pin:
        raise unittest.SkipTest(f"no {kind} archive selected")
    if not folder or not pin:
        raise ValueError(f"{kind} requires both folder and independent digest")
    root = Path(folder)
    data = (root / RECORDS[kind]).read_bytes()
    if sha256(data).hexdigest() != pin:
        raise ValueError(f"{kind} archive changed")
    return root, pin, data


def snapshot(root):
    return {file.relative_to(root).as_posix(): sha256(file.read_bytes()).hexdigest()
            for file in root.rglob("*") if file.is_file()}


class WindowsGame(unittest.TestCase):
    def test_same_game_with_ten_cold_starts(self):
        root, _, data = pinned("win")
        from targets.windows import run

        result = json.loads(data)
        self.assertEqual((result["task"], result["status"], result["channel"]),
                         ("RFPORT-01", "business-passed", "not-tested"))
        for key, file in (("events", "events.jsonl"), ("inputs", "inputs.json"),
                          ("installation", "installed.json")):
            self.assertEqual(result[key], run.digest(root / file))
        self.assertEqual(run.read(root / "installed.json"), run.snapshot(root / "install"))
        events = [json.loads(line) for line in (root / "events.jsonl").read_bytes().splitlines()]
        self.assertEqual([e["action"] for e in events[:7]],
                         ["game", "environment", "issued", "sealed", "issued", "reissued", "control"])
        self.assertEqual(events[3]["install"], result["installation"])
        receipt_path = root / "package/receipt.json"
        self.assertEqual(events[0]["receipt"], run.digest(receipt_path))
        receipt = run.read(receipt_path)
        self.assertEqual(receipt["buildId"], result["build"])
        self.assertEqual(receipt["content"], result["content"])
        for folder, event in (("install/rules/baseline", 2), ("downloads/B", 4), ("downloads/B2", 5)):
            self.assertEqual(run.snapshot(root / folder), events[event]["digests"])
        a, b, b2 = [events[n]["digests"] for n in (2, 4, 5)]
        self.assertEqual(result["modules"], {"A": a["Rule.dll"], "B": b["Rule.dll"]})
        self.assertNotEqual(a["Rule.dll"], b["Rule.dll"])
        for key in ("Rule.dll", "Eligibility.dll"):
            self.assertEqual(b[key], b2[key])
        manifests = {"B": b["manifest.json"], "B2": b2["manifest.json"]}
        self.assertNotEqual(*manifests.values())
        stages = [e for e in events if e["action"] == "stage"]
        for state in ("normal", "missing", "interrupted"):
            self.assertEqual([(e["package"], e["error"], e["status"]) for e in stages if e["state"] == state],
                             [("B", "", 0), ("B", "quarantined", 1), ("B2", "", 0)])
        self.assertEqual(len(stages), 9)
        starts = [e for e in events if e["action"] == "start"]
        exits = [e for e in events if e["action"] == "exit"]
        self.assertEqual(len({e["desktop"] for e in exits}), 10)
        cases = (("whileA", "A", 0, None), ("coldB", "B", 2, None), ("offlineB", "B", 3, None),
                 ("pendingMissing", "A", 2, "candidate_changed"), ("pendingRetry", "B2", 4, None),
                 ("confirmedMissing", "A", 4, "confirmed_changed"), ("confirmedRetry", "B2", 6, None),
                 ("killedB", "B", 2, None), ("restoredA", "A", 3, "unconfirmed"),
                 ("interruptedRetry", "B2", 5, None))
        for case, begin, end, row in zip(cases, starts, exits, result["runs"], strict=True):
            name, version, generation, reason = case
            self.assertEqual([begin["name"], end["name"], row["name"]], [name] * 3)
            with self.subTest(case=name):
                for key in ("pid", "exit", "desktop", "wallNs"):
                    self.assertEqual(end[key], row[key])
                game, log = root / (name + ".jsonl"), root / (name + ".log")
                self.assertEqual((run.digest(game), run.digest(log)), (end["game"], end["log"]))
                decisions = [json.loads(line) for line in game.read_bytes().splitlines()]
                self.assertEqual(decisions, end["decisions"])
                self.assertEqual(decisions[0], row["first"])
                self.assertEqual(decisions[0]["generation"], generation)
                text = log.read_text("utf-8")
                host = run.win.parse(text)
                cut = name == "killedB"
                self.assertEqual((row["exit"], len(decisions)), (19, 1) if cut else (0, 2))
                if not cut:
                    if "UNAVAILABLE" in host:
                        run.check_private_exit(host, row["exit"])
                    else:
                        run.win.validate(text, row["exit"], row["pid"], receipt, ["Right"])
                current = None if cut else manifests.get(version)
                self.assertEqual((end["after"].get("Current") or {}).get("Manifest"), current)
                self.assertEqual(bool(end["after"].get("Attempt")), cut)
                pending = manifests["B"] if name in ("whileA", "killedB") else None
                self.assertEqual((end["after"].get("Pending") or {}).get("Manifest"), pending)
                run.check_frames(host, decisions, row["pid"], receipt, version,
                                 result["modules"]["A" if version == "A" else "B"], reason,
                                 control=name.endswith(("Retry", "Missing")),
                                 pending=version != "A" and name != "offlineB", interrupted=cut)


class AndroidBuild(unittest.TestCase):
    def test_fixed_assets_and_issued_rules(self):
        root, pin, _ = pinned("apk")
        # These standalone readers use sibling imports. Each platform runs in a fresh process.
        sys.path.insert(0, str(HERE / "targets/android"))
        from device import replay

        self.assertEqual(replay(root, pin)["deviceExecution"], "not_run")


class AndroidPhone(unittest.TestCase):
    def test_installed_app_cut_and_cleanup(self):
        root, pin, _ = pinned("phone")
        build, build_pin, _ = pinned("apk")
        sys.path.insert(0, str(HERE / "targets/android"))
        from phone import verify

        report = verify(build, build_pin, root, pin)
        self.assertEqual((report["starts"], report["receipts"], report["cleanup"]), (9, 19, "verified"))
        self.assertTrue(0 < report["cutElapsedNs"] < 45_000_000_000)


class IosHostOnly(unittest.TestCase):
    def test_non_apple_receipts_stay_host_only(self):
        root, _, data = pinned("ioshost")
        from targets.ios import check_receipts as reader, transfer

        result = json.loads(data, object_pairs_hook=reader.unique)
        self.assertEqual(result["task"], "RFPORT-03-PREP")
        self.assertEqual(result["hostExecution"], "passed")
        self.assertEqual(result["deviceExecution"], "not_run")
        self.assertEqual(result["interpreterExecution"], "not_run")
        self.assertIs(result["macPublish"], False)
        self.assertIs(result["distributionApproved"], False)
        plan = json.loads(reader.read(root / "expected.json", result["planPin"]),
                          object_pairs_hook=reader.unique)
        self.assertEqual(snapshot(root / "install"), result["frozen"])
        self.assertEqual(snapshot(root / "Candidates"), plan["packages"])
        delivery = transfer.verify(root / "expected.json", result["planPin"], root / "Candidates", "host")
        self.assertEqual((delivery["status"], delivery["fileCount"]), ("matched_files_offline_only", 15))
        self.assertEqual(delivery["packages"], plan["packages"])
        self.assertIs(delivery["signatureVerified"], False)
        self.assertEqual(delivery["deviceExecution"], "not_run")
        self.assertIs(delivery["distributionApproved"], False)
        with self.assertRaises(transfer.TransferError):
            transfer.verify(root / "expected.json", result["planPin"], root / "Candidates", "mac")
        rows = reader.load_trace(root / "data/Documents/receipts.jsonl", result["tracePin"])
        self.assertEqual(reader.verify(plan, rows, "host"),
                         dict(status="matched_offline_only", family="host", starts=5, events=14,
                              deviceExecution="not_run", distributionApproved=False))
        for family in ("iPhone", "iPad"):
            with self.assertRaises(ValueError):
                reader.verify(plan, rows, family)


class DesktopBrowser(unittest.TestCase):
    def test_frozen_browser_and_cold_cache(self):
        root, pin, _ = pinned("web")
        sys.path.insert(0, str(HERE / "targets/web"))
        from verify import verify

        result = verify(root, pin)
        self.assertEqual(result, json.loads((root / "result.json").read_bytes()))
        self.assertEqual((result["instances"], result["frames"]), (9, 10))
        self.assertEqual(result["android"], "unmeasured")
        self.assertEqual(result["ios"], "unmeasured")


class BrowserRepetition(unittest.TestCase):
    def test_independent_browser_run_uses_first_signed_site_and_packages(self):
        first, pin, events = pinned("activation")
        peer, new_pin, rows = pinned("repeat")
        self.assertNotEqual(first, peer)
        self.assertNotEqual(pin, new_pin)
        sys.path.insert(0, str(HERE / "targets/web"))
        try:
            import run
        finally:
            del sys.path[0]
        self.assertEqual(Path(run.__file__).resolve(), HERE / "targets/web/run.py")
        a, b = run.verify_run(first, pin), run.verify_run(peer, new_pin)
        self.assertNotIn("replayOf", a)
        self.assertEqual(b["replayOf"], pin)
        self.assertEqual((peer / "source.jsonl").read_bytes(), events)
        self.assertTrue(run.instances(list(map(json.loads, rows.splitlines()))).isdisjoint(
            run.instances(list(map(json.loads, events.splitlines())))))
        for name in ("install", "packages"):
            self.assertEqual(snapshot(first / name), snapshot(peer / name))
        for root, result in ((first, a), (peer, b)):
            self.assertEqual(result, json.loads((root / "result.json").read_bytes()))
            self.assertEqual(result["task"], "RFPORT-04-GESTURE")
            self.assertEqual((result["instances"], result["frames"]), (9, 10))
            self.assertIs(result["activation"]["human"], False)
            self.assertEqual(result["activation"]["popup"], "default")
            self.assertEqual((result["android"], result["ios"]), ("unmeasured", "unmeasured"))


class MobileBrowser(unittest.TestCase):
    def test_same_bytes_in_isolated_webview(self):
        root, pin, _ = pinned("webview")
        desktop, desktop_pin, _ = pinned("web")
        sys.path.insert(0, str(HERE / "targets/web"))
        from verify_mobile import verify

        result = verify(root, pin, desktop, desktop_pin)
        self.assertEqual((result["instances"], result["frames"]), (9, 10))
        self.assertEqual(result["target"], "Android System WebView")
        self.assertEqual(result["shell"]["windows"], 2)
        self.assertIs(result["shell"]["cleanup"], True)
        self.assertEqual(result["androidChrome"], "unmeasured")
        self.assertEqual(result["iosSafari"], "unmeasured")
