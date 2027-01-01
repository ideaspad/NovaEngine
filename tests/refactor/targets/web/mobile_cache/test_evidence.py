"""Reject altered observations in memory, keeping the accepted recording read-only."""
import argparse
import copy
from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parent))
import evidence


class Replay(unittest.TestCase):
    def test_replay(self):
        check = evidence.audit(accepted, source)
        self.assertEqual([check[k] for k in ("reads", "blocked", "repairs", "hits", "instances")],
                         [19, 8, 5, 6, 13])
        self.assertEqual(check["android"], "unmeasured")
        self.assertEqual(check["ios"], "unmeasured")

    def test_event_pin(self):
        with self.assertRaisesRegex(ValueError, "external event pin"):
            evidence.replay(args.out, "0" * 64, source)

    def test_duplicate(self):
        with self.assertRaises(ValueError):
            evidence.vm.document('{"sha":"first","sha":"last"}')

    def test_bad_phone(self):
        if args.archive:
            with self.assertRaisesRegex(ValueError, "Android event pin"):
                evidence.Source(args.desktop, args.desktop_pin, args.archive, args.out / "events.jsonl")

    def test_changed_worker(self):
        rows = copy.deepcopy(accepted)
        index = next(i for i, r in enumerate(rows) if r.get("index") == 1)
        check = dict(rows[index], action="workerCheck", path=source.worker, sha="0" * 64, status=200)
        del check["index"]
        rows.insert(index, check)
        with self.assertRaisesRegex(ValueError, "changed worker"):
            evidence.audit(rows, source)

    def test_worker_during_outage(self):
        rows = copy.deepcopy(accepted)
        close = rows[-7]
        rows.insert(len(rows) - 6, dict(timeNs=close["timeNs"], tickNs=close["tickNs"],
                                        action="workerCheck", path=source.worker,
                                        sha=source.identity["worker"], status=200))
        with self.assertRaisesRegex(ValueError, "outside online"):
            evidence.audit(rows, source)

    def test_handler_failure(self):
        rows = copy.deepcopy(accepted)
        last = rows[-3]
        rows.insert(len(rows) - 2, dict(timeNs=last["timeNs"], tickNs=last["tickNs"],
                                        action="handlerFailed"))
        with self.assertRaisesRegex(ValueError, "expected released"):
            evidence.audit(rows, source)


def reject(case, field, value):
    def test(self):
        rows = copy.deepcopy(accepted)
        reports = [r["report"] for r in rows if r["action"] == "report"]
        trials = [r for r in reports if r["event"] == "trial"]
        reads = [r for r in reports if r["event"] == "read"]
        gets = [r for r in rows if r["action"] == "get"]
        records = dict(start=rows[0], ready=reports[0], stage=reports[2], launch=rows[2],
                       trials=trials, reads=reads, preload=gets[0], repair=gets[-1],
                       offline=reports[-1], closed=rows[-7], reopen=rows[-6], end=rows[-1])
        parts = [int(p) if p.isdigit() else p for p in field.split("/")]
        target = records
        for key in parts[:-1]:
            target = target[key]
        old = target[parts[-1]]
        new = value(records) if callable(value) else value
        self.assertNotEqual(evidence.vm.canonical(old), evidence.vm.canonical(new))
        target[parts[-1]] = new
        with self.assertRaises(ValueError):
            evidence.audit(rows, source)
    setattr(Replay, "test_reject_" + case, test)


reject("wrong_site", "start/identity/site", "1" * 64)
reject("wrong_driver", "start/drivers", {})
reject("headless_flags", "launch/flags", [])
reject("pretend_mobile", "ready/ua", "Android HeadlessChrome/159")
reject("preload", "preload/sha", "0" * 64)
reject("missing_key", "ready/keys", [])
reject("different_package", "stage/staged/id", "0" * 64)
reject("early_approval", "trials/0/outcome/confirmed", 2)
reject("mismatched_generation", "trials/1/outcome/receipt/generation", 4)
reject("damaged_repaired_late", "trials/9/launched", None)
reject("damaged_erased", "trials/7/prior", None)
reject("deleted_became_cached", "trials/3/launched", lambda r: r["trials"][3]["before"])
reject("host_started", "trials/3/outcome/blocked/probe", "frame 1")
reject("index_started", "trials/11/outcome/blocked/at", "host")
reject("wrong_index_target", "trials/15/trial/step/read", "/files.json")
reject("retained_wrong_bytes", "reads/9/after", None)
reject("error_read_succeeded", "reads/4/result", {"status": 200})
reject("repeated_navigation", "trials/4/navigationMs", lambda r: r["trials"][3]["navigationMs"])
reject("wrong_repair_response", "repair/status", 503)
reject("wrong_repair_path", "repair/path", "/scores.json")
reject("cached_hit_missing", "reads/18/result/status", 503)
reject("short_outage", "reopen/tickNs", lambda r: r["closed"]["tickNs"] + 1)
reject("clock_jump", "closed/timeNs", lambda r: r["closed"]["timeNs"] + 1_000_000_000)
reject("unreserved", "closed/reserved", False)
reject("online_before_frame", "offline/failures/0/failure", "ok")
reject("online_after_frame", "offline/failures/1/failure", "ok")
reject("offline_transfer", "offline/receipt/transfer", 1)
reject("wrong_binding", "offline/receipt/result/binding", "other")
reject("wrong_decision", "offline/receipt/result/allowed/3", False)
reject("boolean_frame", "offline/receipt/result/frame", True)
reject("old_instance", "offline/receipt/result/instance",
       lambda r: r["trials"][18]["outcome"]["receipt"]["result"]["instance"])
reject("historical_instance", "offline/receipt/result/instance", lambda _: source.frames[4]["result"]["instance"])
reject("profile_retained", "end/profileRemoved", False)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    evidence.arguments(parser)
    parser.add_argument("--pin", required=True)
    args, flags = parser.parse_known_args()
    source = evidence.inputs(args)
    accepted, _ = evidence.replay(args.out, args.pin, source)
    unittest.main(argv=[sys.argv[0], *flags])
