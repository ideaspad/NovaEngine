"""Read-only PLFIRST report checks. The masks are unit fixtures, never acceptance records."""

from base64 import b64decode
from copy import deepcopy
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
import zlib

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import report
from test_frames import record


class ReportTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.folder = Path(tmp.name) / "测试记录"

    def test_original_ppm_and_two_clicks_before_one_frame(self):
        fixture = record(self.folder, "Starfall")
        pixels = report.frames.verify(self.folder)["frames"]
        for i, click in enumerate(fixture["inputs"]):
            click.update(capture={"serial": i*2+1}, uncapture={"serial": i*2+2})
        files = {}
        shots = report.snapshots(self.folder, fixture, pixels, files)
        self.assertEqual([i["name"] for i in shots["left"]["clicks"]], ["launch", "lane1"])
        self.assertEqual(shots["left"]["clicks"][1]["uncapture"]["serial"], 4)
        self.assertFalse(shots["frozen"]["clicks"])
        for name, shot in shots.items():
            self.assertEqual(zlib.decompress(b64decode(files[shot["sha256"]])),
                             (self.folder / (name + ".ppm")).read_bytes())
        (self.folder / "title.ppm").write_bytes(b"changed after verification")
        with self.assertRaisesRegex(ValueError, "changed PPM"):
            report.snapshots(self.folder, fixture, pixels, files)

    def test_shipping_query_must_match_trace_and_refuse_development(self):
        replies = [0, 0, 0, 0]
        trace = {"steps": [{"action": "query", "replies": replies} for _ in range(2)]}
        run = dict(profile="shipping", query=replies, queryAgain=replies)
        report.check_queries(run, trace)
        run["queryAgain"] = [1, 0, 0, 0]
        with self.assertRaisesRegex(ValueError, "trace mismatch"):
            report.check_queries(run, trace)
        trace["steps"][1]["replies"] = run["queryAgain"]
        with self.assertRaisesRegex(ValueError, "shipping query accepted"):
            report.check_queries(run, trace)

    def test_shipping_failures_belong_to_the_recovered_package(self):
        run = dict(game="Starport", variant="changed", pid=1, query=[0]*4, queryAgain=[0]*4,
                   pin="receipt", package="recovered", identity={"licenses": {"notice": "sha"}},
                   inputs=[{}], frames={"one": {}})
        attempt = dict(sha256="play", pid=1, query=[0]*4, queryAgain=[0]*4, driverExit=0,
                       returncode=0, inputs=1, frames=1)
        identity = dict(licenses={"licenses/notice": "sha"}, game="Starport", variant="changed")
        item = dict(originalVerified=True, recovered="recovered", play=attempt, pin="receipt",
                    identity=identity, rejections=[])
        offline = ({"Starport": item}, "offline")
        for case in report.CASES:
            reason = "receipt pin" if case == "swappedReceipt" else "deployed files"
            item["rejections"].append(dict(case=case, expected=reason, reason=reason))
        self.assertEqual(set(report.check_player(offline, run, "play")["rejected"]), report.CASES)
        with self.assertRaisesRegex(ValueError, "recovery"):
            report.check_player(offline, run, "another run")
        item["rejections"].pop()
        with self.assertRaisesRegex(ValueError, "incomplete rejection"):
            report.check_player(offline, run, "play")

    def test_cannot_mix_sdk_sources_or_references(self):
        group = []
        for i in range(4):
            group.append(dict(pin=i, playSha256=str(i), comparison={"playSha256": "0"},
                              project={report.play.TRIAL: "edit"} if i % 2 else {},
                              identity=dict(kit="common", sdkSha256="shared", gameDll=str(i),
                                            contentBuild="same"), frames={}, host={"edges": 0}, player=None))
        self.assertEqual(report.check_matrix({"test": group})["runs"], 4)
        for key, field, reason in (("identity", "sdkSha256", "mixed sdk"),
                                   ("project", report.play.TRIAL, "sources differ"),
                                   ("comparison", "playSha256", "reference changed")):
            broken = deepcopy(group)
            broken[3][key][field] = "other"
            with self.assertRaisesRegex(ValueError, reason):
                report.check_matrix({"test": broken})

    def test_boundaries_and_embedded_text(self):
        self.folder.mkdir()
        path = self.folder / "offline.json"
        scope = dict(scope="same-machine", ok=True, pairVerified=True, playRequested=True, quick=False,
                     independentMachineVerified=False, networkDisconnectionVerified=False,
                     games={"Starfall": {}, "Starport": {}})
        path.write_text(json.dumps(scope), encoding="utf-8")
        self.assertEqual(report.read_offline(self.folder)[0], scope["games"])
        for field in ("quick", "independentMachineVerified", "networkDisconnectionVerified"):
            path.write_text(json.dumps(dict(scope, **{field: True})), encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "same-machine"):
                report.read_offline(self.folder)
        data = {"reason": "失败</script><script>test</script>"}
        page = report.render(data).decode("utf-8")
        raw = page.split('id="evidence">', 1)[1].split("</script>", 1)[0]
        self.assertEqual(json.loads(raw), data)
        self.assertNotIn("http://", page)
        self.assertNotIn("https://", page)

    def test_cli_never_writes_in_evidence_or_over_an_existing_report(self):
        self.folder.mkdir()
        old = self.folder.parent / "old.html"
        old.write_bytes(b"keep")
        command = [sys.executable, "-I", "-B", "-S", "-X", "utf8", str(HERE/"report.py")]
        for key in ("reference", "starfall", "starport", "original-player", "changed-player"):
            command += ["--" + key, str(self.folder)]
        for output, reason in ((old, "new .html"), (self.folder/"in.html", "outside evidence")):
            result = subprocess.run(command + ["--out", str(output)], capture_output=True)
            self.assertEqual(result.returncode, 2, result.stderr)
            self.assertIn(reason, json.loads(result.stdout)["error"])
        self.assertEqual(old.read_bytes(), b"keep")
        self.assertFalse(list(self.folder.iterdir()))


if __name__ == "__main__":
    unittest.main()
