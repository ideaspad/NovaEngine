"""In-memory checks, with an opt-in host socket test. No ADB or phone output."""
import argparse
import copy
from http.client import HTTPConnection
from pathlib import Path
import socket
import time
import unittest
from unittest.mock import patch
from uuid import uuid4

import mobile
import verify_mobile as check


class Lease(unittest.TestCase):
    def setUp(self):
        self.events = []
        self.calls = []
        self.target = None
        self.refuse = False

    def adb(self, *args):
        self.calls.append(args)
        if args == ("reverse", "--list"):
            extra = "UsbFfs tcp:3002 tcp:3003\n"
            return extra + (f"UsbFfs {mobile.REMOTE} {self.target}" if self.target else "")
        if args == ("reverse", "--no-rebind", mobile.REMOTE, mobile.LOCAL):
            if self.refuse:
                raise RuntimeError("no-rebind refused")
            self.target = mobile.LOCAL
            return ""
        self.assertEqual(args, ("reverse", "--remove", mobile.REMOTE))
        self.target = None
        return ""

    def log(self, action, **data):
        self.events.append(action)

    def test_device_and_port_lease(self):
        resources = ["device:sample123", "device:redmi-22041216c", "web-devices"]
        leases = [dict(task="RFPORT-REDMI-SLOT", resources=resources, state="Active", owner="tester"),
                  dict(task="RFPORT-REDMI-PORTS", resources=["adb:reverse:48628", "tcp:127.0.0.1:48627"],
                       state="Active", owner="tester")]
        mobile.shell_apk.authorize("SAMPLE123", leases)
        for value in ("OTHER123", "emulator-5554", "", "sample123 -s X"):
            with self.assertRaises(ValueError):
                mobile.shell_apk.authorize(value, leases)
        leases[-1]["owner"] = "elsewhere"
        with self.assertRaises(ValueError):
            mobile.shell_apk.authorize("SAMPLE123", leases)

    def test_failure_after_install(self):
        with self.assertRaisesRegex(RuntimeError, "test interruption"):
            with mobile.reverse(self.adb, self.log):
                raise RuntimeError("test interruption")
        self.assertIsNone(self.target)
        self.assertEqual(self.events, ["vacant", "mapped", "owned", "removed"])

    def test_keep_existing_mapping(self):
        self.target = mobile.LOCAL
        with self.assertRaisesRegex(ValueError, "already mapped"):
            with mobile.reverse(self.adb, self.log):
                self.fail("occupied")
        self.assertEqual(self.calls, [("reverse", "--list")])

    def test_no_rebind_race(self):
        self.refuse = True
        with self.assertRaisesRegex(RuntimeError, "no-rebind"):
            with mobile.reverse(self.adb, self.log):
                self.fail("unavailable")
        self.assertFalse(any("--remove" in cmd for cmd in self.calls))
        self.assertIn("reservationFailure", self.events)

    def test_missing_ack_does_not_confer_ownership(self):
        def disconnected(*args):
            result = self.adb(*args)
            if "--no-rebind" in args:
                raise TimeoutError("no response")
            return result
        with self.assertRaisesRegex(TimeoutError, "no response"):
            with mobile.reverse(disconnected, self.log):
                self.fail("unconfirmed")
        self.assertEqual(self.target, mobile.LOCAL)
        self.assertEqual(self.events, ["vacant", "reservationFailure"])
        self.assertFalse(any("--remove" in cmd for cmd in self.calls))

    def test_remapped_during_run(self):
        with self.assertRaisesRegex(RuntimeError, "reverse changed"):
            with mobile.reverse(self.adb, self.log):
                self.target = "tcp:5555"
        self.assertEqual(self.target, "tcp:5555")
        self.assertFalse(any("--remove" in cmd for cmd in self.calls))
        self.assertIn("cleanupRefused", self.events)

    def test_denied_content(self):
        run = mobile.Run(Path("."), {"/index.html": ("a", b"host"), "/packages/B/Rule.dll": ("b", b"rule")},
                         "a" * 32)
        run.log = self.log
        self.assertEqual(run.get("/index.html")[1], b"host")
        for path in ("/index.html?unsealed", "/worker.js?pin=bad", "/../index.html", "/other",
                     "/packages/B/Rule.dll", "/control/bad?probe=fake"):
            with self.assertRaises(ValueError):
                run.get(path)
        run.phase = 1
        self.assertEqual(run.get("/packages/B/Rule.dll")[1], b"rule")

    def test_duplicate_keys(self):
        with self.assertRaisesRegex(ValueError, "duplicate JSON"):
            check.document(b'{"phase":"first","phase":"lost"}')


class Replay(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        _, cls.files, cls.reference = check.desktop_record(cls.desktop, cls.desktop_pin)

    def setUp(self):
        # Adapt volatile fields in RAM only to exercise the verifier. These
        # records never reach the phone or the measured-run output directory.
        self.reports = copy.deepcopy(self.reference)
        self.reports[0].update(browser="TEST Android; wv) Chrome/1", platform="Linux TEST")
        for row in self.reports:
            for field in ("receipt", "rival"):
                if field in row:
                    launch = row[field]
                    launch["result"]["instance"] = str(uuid4())
                    if launch["attempt"] is not None:
                        launch["attempt"] = str(uuid4())
        self.reports[1]["second"]["instance"] = self.reports[0]["receipt"]["result"]["instance"]
        nav = int(self.reports[4]["receipt"]["navigationMs"] * 1e6)
        start = nav - 1_000_000_000
        self.stop = dict(timeNs=start, tickNs=0)
        self.resume = dict(timeNs=start + 20_000_000_000, tickNs=20_000_000_000)

    def test_static_contract(self):
        result = check.check_reports(self.reports, self.reference)
        self.assertEqual((result["instances"], result["frames"]), (9, 10))
        self.assertEqual(result["versions"], ["A", "A", "B2", "B2", "A", "B3", "A", "A", "B4"])

    def test_desktop_not_accepted(self):
        with self.assertRaisesRegex(ValueError, "WebView"):
            check.check_reports(self.reference, self.reference)
        disguised = copy.deepcopy(self.reference)
        disguised[0].update(browser=self.reports[0]["browser"], platform=self.reports[0]["platform"])
        with self.assertRaisesRegex(ValueError, "execution identity"):
            check.check_reports(disguised, self.reference)

    def test_mutated_records(self):
        changes = (lambda r: r[0]["receipt"].update(site="bad"),
                   lambda r: r[1]["faults"].update(signature="accepted"),
                   lambda r: r[1]["second"].update(instance=str(uuid4())),
                   lambda r: r[2]["receipt"].update(reason=None),
                   lambda r: r[3]["receipt"]["result"]["points"].clear(),
                   lambda r: r[4]["receipt"]["result"].update(dependency=""),
                   lambda r: r[5]["receipt"].update(version="B2"),
                   lambda r: r[6]["rival"].update(reason=None),
                   lambda r: r[6].update(rejection="accepted"),
                   lambda r: r[7]["stage"].update(generation=11),
                   lambda r: r[8]["receipt"]["result"].update(allowed=[False, True, True, True]),
                   lambda r: r[8]["receipt"].update(attempt=r[3]["receipt"]["attempt"]),
                   lambda r: r[8]["receipt"]["result"].update(instance=r[3]["receipt"]["result"]["instance"]))
        for index, mutate in enumerate(changes):
            with self.subTest(change=index), self.assertRaises(ValueError):
                altered = copy.deepcopy(self.reports)
                mutate(altered)
                check.check_reports(altered, self.reference)

    def test_outage_and_calibration(self):
        sample = [[1_000_000_000, 1_040_000_000, 1_080_000_000]] * 3
        bounds = check.clock_bounds(sample, sample)
        report = self.reports[4]
        check.check_gap(self.stop, self.resume, report, bounds)
        with self.assertRaisesRegex(ValueError, "drift"):
            check.clock_bounds(sample, [[1_000_000_000, 9_040_000_000, 1_080_000_000]] * 3)
        with self.assertRaisesRegex(ValueError, "calibrated"):
            check.check_gap(self.stop, self.resume, report, (0, 2_000_000_000))
        with self.assertRaisesRegex(ValueError, "short outage"):
            check.check_gap(self.stop, dict(self.resume, tickNs=19_999_999_999), report, bounds)
        report["receipt"]["transfer"] = 1
        with self.assertRaisesRegex(ValueError, "offline network"):
            check.check_gap(self.stop, self.resume, report, bounds)

    def test_response_inventory(self):
        rows = [dict(action=a) for a in ("frozen", "device", "bound", "vacant", "mapped", "clockBefore", "launch")]
        for n in range(9):
            if n == 4:
                rows.extend(dict(action=a) for a in ("closed", "reopen", "bound", "ping"))
            for path, digest in self.files.items():
                offered = check.offered(path, n) if path.startswith("/packages/") else n == 0
                if offered:
                    rows.append(dict(action="get", path=path, sha256=digest))
            rows.append(dict(action="report"))
        rows.extend(dict(action=a) for a in ("clockAfter", "owned", "removed", "released"))
        check.check_http(rows, self.files)
        for missing in ("get", "closed", "ping", "removed"):
            damaged = rows.copy()
            damaged.remove(next(r for r in rows if r["action"] == missing))
            with self.assertRaises(ValueError):
                check.check_http(damaged, self.files)
        rows[7]["sha256"] = "0" * 64
        with self.assertRaisesRegex(ValueError, "unexpected response"):
            check.check_http(rows, self.files)


def local_listener():
    """Test the actual Windows socket lifecycle on an OS-assigned port."""
    events = []
    run = mobile.Run(Path("."), {"/index.html": ("a", b"fixture")}, "a" * 32)
    run.log = lambda action, **data: events.append(action)
    run.active = True

    def request(port, origin, status, body):
        client = HTTPConnection(mobile.LOOPBACK, port, timeout=3)
        try:
            client.request("GET", "/index.html", headers={"Host": check.AUTHORITY, "Origin": origin})
            reply = client.getresponse()
            check.require(reply.status == status and reply.read() == body, "unexpected loopback reply")
            return client
        except BaseException:
            client.close()
            raise

    with patch.object(mobile, "HOST", 0), mobile.Site(run) as first:
        first.server_bind()
        port = first.server_port
        first.listen()
        with patch.object(mobile, "HOST", port), mobile.Site(run) as next_site:
            idle = request(port, check.ORIGIN, 200, b"fixture")
            try:
                start = time.monotonic()
                first.drain()
                first.server_close()
                next_site.server_bind()
                cost = time.monotonic() - start
                check.require(cost < 2 and next_site.socket.getsockopt(socket.SOL_SOCKET, socket.SO_ACCEPTCONN) == 0,
                              "did not drain and reserve within the two-second grace period")
            finally:
                idle.close()
            with socket.socket() as other:
                try:
                    other.bind((mobile.LOOPBACK, port))
                except OSError:
                    pass
                else:
                    raise ValueError("occupied port was not exclusive")
            next_site.listen()
            request(port, check.ORIGIN, 200, b"fixture").close()
            request(port, "http://example.invalid", 400, b"").close()
    check.require(events == ["bound", "get", "bound", "get", "rejected", "released"], "listener lifecycle")
    print(f"Host-only drain and exclusive rebind in {cost:.3f}s")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--desktop", type=Path, required=True)
    parser.add_argument("--desktop-pin", required=True)
    parser.add_argument("--loopback", action="store_true", help="also check a temporary host-only port")
    args, extra = parser.parse_known_args()
    Replay.desktop, Replay.desktop_pin = args.desktop, args.desktop_pin
    if args.loopback:
        local_listener()
    unittest.main(argv=[__file__, *extra])
