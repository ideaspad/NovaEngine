"""Validator regressions only. Actual target acceptance requires run_web.py."""
import json
import unittest
from unittest.mock import call, patch

import run_web
from run_web import validate


def sample():
    prefix = "V04 OK vectors=22 staleCallbacks=0 callbacks=1 pointerBits=32 batch=40 result=12 instance="
    return dict(ok=True, frames=[101.5, 120.0], browser="Chrome/159", before=33554432,
                after=56950784, detached=True, readback=90,
                results=[prefix + "1/1->1/2\n", prefix + "1/3->1/4\n"])


class TestReceipt(unittest.TestCase):
    def test_reject_then_recover(self):
        for change in [
                dict(ok=1), dict(before=-2, after=-1), dict(after=33554432),
                dict(after=56950785), dict(after=2**33), dict(detached="false"),
                dict(detached=False), dict(readback=0), dict(frames=[0, 0]),
                dict(frames=[0, float("inf")]), dict(frames=[1]), dict(results=[]),
                dict(browser="Android Chrome/151")]:
            with self.subTest(change=change):
                with self.assertRaises(RuntimeError):
                    validate({**sample(), **change}, android=False)
                validate(sample(), android=False)
        validate({**sample(), "browser": "Android Chrome/151"}, android=True)

    def test_transport(self):
        for original, replacement in [
                ("callbacks=1", "callbacks=10"), ("pointerBits=32", "pointerBits=64"),
                ("batch=40", "batch=48"), ("result=12", "result=11"), ("vectors=22", "vectors=1"),
                ("staleCallbacks=0", "staleCallbacks=1"), ("V04 OK", "failed V04 OK"),
                ("1/4", "1/0"), ("1/4", "1/1"), ("1/4", "1/4294967296")]:
            with self.subTest(replacement=replacement):
                bad = sample()
                bad["results"][1] = bad["results"][1].replace(original, replacement)
                with self.assertRaises(RuntimeError):
                    validate(bad, android=False)
                validate(sample(), android=False)


class TestAndroidTab(unittest.TestCase):
    url = "http://127.0.0.1:1234/index.html#probe"
    tab = {"id": "own", "type": "page", "url": url}

    def test_navigated_or_unconfirmed(self):
        for snapshot in [
                [], [{"id": "own", "type": "page", "url": "about:blank"}],
                [{**self.tab, "url": self.url + "-other"}],
                [{**self.tab, "id": "replacement"}], [{**self.tab, "type": "worker"}],
                [self.tab, {**self.tab, "id": "duplicate"}],
                [self.tab, {**self.tab, "url": "about:blank"}], [None]]:
            with self.subTest(snapshot=snapshot), patch.object(run_web, "chrome_request") as request:
                request.return_value = json.dumps(snapshot)
                with self.assertRaisesRegex(RuntimeError, "No close attempted"):
                    run_web.close_probe_tab(123, "own", self.url)
                request.assert_called_once_with(123, "GET", "list")

    def test_recheck_lost_then_fresh_match(self):
        with patch.object(run_web, "chrome_request") as request:
            request.side_effect = [OSError(), json.dumps([self.tab]), b"Target is closing"]
            with self.assertRaisesRegex(RuntimeError, "No close attempted"):
                run_web.close_probe_tab(123, "own", self.url)
            run_web.close_probe_tab(123, "own", self.url)
            self.assertEqual(request.call_args_list, [
                call(123, "GET", "list"), call(123, "GET", "list"), call(123, "GET", "close/own")])


if __name__ == "__main__":
    unittest.main()
