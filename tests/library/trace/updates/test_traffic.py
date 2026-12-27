"""V07 publishes HTTP entries in order even when response digests finish out of order."""
from concurrent.futures import ThreadPoolExecutor
import threading
from types import SimpleNamespace
import unittest
from unittest.mock import patch

import deployment
import verify


browser = verify.module(verify.TRACE / "browser.py", "nova_trace_test_browser")


class Traffic(unittest.TestCase):
    def publish(self, capture=True):
        rows = []
        channel = SimpleNamespace(capture=capture, done=threading.Event())
        with patch.object(browser.desktop, "handler", return_value=object) as desktop:
            browser.handler(None, {}, rows, channel, None)
        return desktop.call_args.args[3], rows

    def test_concurrent_icon_and_script(self):
        requests, rows = self.publish()
        data, raw = b"script", b"{}"
        script = dict(method="GET", url="/sample.js", status=200, bytes=len(data), at=10,
                      sha256=deployment.sha(data))
        icon = dict(method="GET", url="/favicon.ico", status=204, bytes=0, at=10.1,
                    sha256=deployment.sha(b""))
        # The icon has the later start but finishes hashing first.
        with patch.object(browser, "time") as clock:
            clock.time.side_effect = (10.2, 10.3, 10.5)
            requests.append(icon)
            requests.append(script)
            requests.body = raw
            requests.append(dict(method="POST", url="/complete", status=204, bytes=0, at=10.4,
                                 sha256=deployment.sha(b"")))
        summary = dict(started=10, durationMs=700, start=10200, end=10400, replies=0)
        self.assertEqual([row["at"] for row in rows], [10.2, 10.3, 10.5])
        deployment.traffic(summary, rows, {"sample.js": data}, [], raw)
        with self.assertRaisesRegex(ValueError, "chronology"):
            deployment.traffic(summary, [rows[1], rows[0], rows[2]], {"sample.js": data}, [], raw)
        deployment.traffic(summary, rows, {"sample.js": data}, [], raw)

    def test_request_bodies_stay_on_their_own_workers(self):
        requests, rows = self.publish()
        ready = threading.Barrier(2, timeout=10)

        def submit(value):
            requests.body = value
            ready.wait()
            requests.append(dict(method="POST", url=value.decode(), at=0))
            self.assertEqual(requests.body, b"")

        with ThreadPoolExecutor(max_workers=2) as pool:
            list(pool.map(submit, (b"/reply/1", b"/reply/123")))
        self.assertEqual(len(rows), 2)
        self.assertLessEqual(rows[0]["at"], rows[1]["at"])
        for row in rows:
            expected = row["url"].encode()
            self.assertEqual(row["bodyBytes"], len(expected))
            self.assertEqual(row["bodySha256"], deployment.sha(expected))

    def test_without_body_capture(self):
        requests, rows = self.publish(capture=False)
        requests.append(dict(method="POST", url="/receive", at=0))
        self.assertGreater(rows[0]["at"], 0)
        self.assertNotIn("bodySha256", rows[0])
        self.assertNotIn("bodyBytes", rows[0])


if __name__ == "__main__":
    unittest.main()

