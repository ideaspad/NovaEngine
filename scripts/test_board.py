"""Board CLI tests. Never read or modify the workspace reservation database."""
from contextlib import redirect_stderr, redirect_stdout
from io import BytesIO, StringIO, TextIOWrapper
import json
from pathlib import Path
import subprocess
import tempfile
import unittest
from unittest.mock import patch

import board


class BoardTests(unittest.TestCase):
    def setUp(self):
        self.run = self.enterContext(patch("board.subprocess.run"))
        self.check = self.enterContext(patch("board.check"))
        self.out = self.enterContext(redirect_stdout(StringIO()))
        self.err = self.enterContext(redirect_stderr(StringIO()))

    def invoke(self, *options):
        with patch("sys.argv", ["board.py", *options]):
            return board.main()

    def test_claims_show_both_sources_without_reading_the_phase_board(self):
        records = [
            dict(task="QA", state="Blocked", owner="验证人", paths=[], resources=["port:9999"]),
            dict(task="R-1", state="Review", owner="dev", paths=["a,b", "src/tool"],
                 resources=[], source="rendering-work.md"),
        ]
        self.run.return_value = subprocess.CompletedProcess([], 0, json.dumps(records))
        self.assertEqual(self.invoke("--claims"), 0)
        self.check.assert_not_called()
        self.run.assert_called_once()
        self.assertEqual(self.run.call_args.args[0][-2:], ["list", "--legacy"])
        self.assertEqual(self.run.call_args.kwargs["cwd"], board.ROOT)
        for text in ("QA [Blocked]", "验证人", "port:9999", "R-1 [Review]", "dev",
                     '["a,b", "src/tool"]', "rendering-work.md"):
            self.assertIn(text, self.out.getvalue())

    def test_failed_or_malformed_query_cannot_display_a_partial_snapshot(self):
        for status, body, error in ((2, "[]", "database locked"), (0, "{", ""),
                                    (0, "{}", ""), (0, '[{"task":"incomplete"}]', "")):
            with self.subTest(body=body):
                self.run.return_value = subprocess.CompletedProcess([], status, body, error)
                self.assertEqual(self.invoke("--claims"), 1)
                self.assertEqual(self.out.getvalue(), "")
                self.assertIn("agent_claims.py list --legacy", self.err.getvalue())
                if error:
                    self.assertIn(error, self.err.getvalue())

    def test_redirected_output_preserves_unencodable_owner(self):
        records = [dict(task="QA", state="Active", owner="dev🚀", paths=["a"], resources=[])]
        self.run.return_value = subprocess.CompletedProcess([], 0, json.dumps(records))
        target = BytesIO()
        with TextIOWrapper(target, encoding="gbk", write_through=True) as stream:
            with redirect_stdout(stream):
                self.assertEqual(self.invoke("--claims"), 0)
            self.assertIn(r"dev\U0001f680", target.getvalue().decode("gbk"))

    def test_claims_reject_snapshot_options(self):
        for options in (("--html", "unused.html"), ("--phase", "M0")):
            with self.assertRaises(SystemExit):
                self.invoke("--claims", *options)
        self.run.assert_not_called()
        self.check.assert_not_called()

    def test_default_view_never_queries_claims(self):
        def registry(root, *, board):
            board.update(units=[], readiness=[])
            return [], "validated"

        self.check.side_effect = registry
        self.assertEqual(self.invoke(), 0)
        self.assertTrue(self.out.getvalue().startswith("validated\n"))
        self.run.assert_not_called()

    def _unit(self, uid, *, phase="M0", status="Planned", gate="Blocked",
              title="task", resource="-", owner="alice"):
        return dict(id=uid, phase=phase, status=status, gate=gate,
                    title=title, resource=resource, owner=owner)

    def _domain(self, did, *, level="L3", integration="正式接入", release="待验"):
        return dict(id=did, name="Domain", level=level,
                    integration=integration, release=release)

    def test_library_view_separates_historical_ratings_and_write_access(self):
        unit = self._unit("LBBASE-01", phase="LIB", gate="可准备", owner="-")

        def registry(root, *, board):
            board.update(units=[unit], readiness=[self._domain("22")])
            return [], "validated"

        self.check.side_effect = registry
        self.assertEqual(self.invoke("--phase", "LIB"), 0)
        report = self.out.getvalue()
        self.assertIn("LIB 研发交付 0/1", report)
        self.assertIn("LBBASE-01 可准备", report)
        self.assertLess(report.index("原实施基线"), report.index("正式接入"))
        html = board.render({"units": [unit], "packages": {}, "phase": "LIB"})
        for output in (html, report):
            self.assertIn("另查预约和工作区", output)
            self.assertIn("specs/010-library/plan.md", output)
        self.run.assert_not_called()

    def test_corrupt_or_truncated_task_files_fail_closed_without_traceback(self):
        for exc in (UnicodeDecodeError("utf-8", b"\xff", 0, 1, "invalid byte"),
                    OSError("truncated file"), ValueError("corrupt markdown")):
            with self.subTest(exc=type(exc).__name__):
                self.out.seek(0)
                self.out.truncate(0)
                self.err.seek(0)
                self.err.truncate(0)
                self.check.side_effect = exc
                self.assertEqual(self.invoke(), 1)
                self.assertEqual(self.out.getvalue(), "")
                self.assertTrue(self.err.getvalue().strip())

    def test_corrupt_or_incomplete_board_payload_rejected_without_crash(self):
        bad_payloads = [
            {},
            {"units": "not-a-list", "readiness": []},
            {"units": [{}], "readiness": []},
            {"units": [self._unit("A-01", phase="M99")], "readiness": []},
            {"units": [], "readiness": "not-a-list"},
            {"units": [], "readiness": [{"id": "01"}]},
            {"units": [self._unit("A-01"), self._unit("A-01")], "readiness": []},
            {"units": [], "readiness": [self._domain("01"), self._domain("01")]},
        ]
        for payload in bad_payloads:
            with self.subTest(payload=payload):
                self.out.seek(0)
                self.out.truncate(0)
                self.err.seek(0)
                self.err.truncate(0)

                def registry(root, *, board, data=payload):
                    board.update(data)
                    return [], "validated"

                self.check.side_effect = registry
                self.assertEqual(self.invoke(), 1)
                self.assertEqual(self.out.getvalue(), "")
                self.assertTrue(self.err.getvalue().strip())

    def test_cli_output_is_deterministic_regardless_of_unit_order(self):
        units_a = [
            self._unit("Z-02", phase="M0", gate="Ready", title="zeta"),
            self._unit("A-01", phase="M0", gate="Blocked", title="alpha"),
            self._unit("M-01", phase="M0", status="Done", gate="Done", title="mid"),
        ]
        units_b = list(reversed(units_a))
        outputs = []
        for units in (units_a, units_b):
            self.out.seek(0)
            self.out.truncate(0)

            def registry(root, *, board, items=units):
                board.update(units=list(items), readiness=[self._domain("01")])
                return [], "validated"

            self.check.side_effect = registry
            self.assertEqual(self.invoke("--phase", "M0"), 0)
            outputs.append(self.out.getvalue())
        self.assertEqual(outputs[0], outputs[1])
        self.assertIn("M0 3 Blocked 1 / Done 1 / Ready 1", outputs[0])
        self.assertLess(outputs[0].index("  A-01 Blocked"), outputs[0].index("  Z-02 Ready"))

    def test_render_is_deterministic_escapes_html_and_rejects_nan_or_duplicates(self):
        u1 = self._unit("A-01", title="</script>&>@BUILD@\u2028\u2029")
        u1_reordered = {k: u1[k] for k in reversed(list(u1))}
        html1 = board.render({"units": [u1], "packages": {}, "phase": ""}, built_at="2026-12-24T00:00+00:00")
        html2 = board.render({"phase": "", "packages": {}, "units": [u1_reordered]}, built_at="2026-12-24T00:00+00:00")
        self.assertEqual(html1, html2)
        payload = html1.split('id="data">', 1)[1].split("</script>", 1)[0]
        self.assertNotIn("<", payload)
        self.assertNotIn(">", payload)
        self.assertNotIn("&", payload)
        self.assertNotIn("\u2028", payload)
        self.assertNotIn("\u2029", payload)
        self.assertEqual(json.loads(payload)["units"][0]["title"], u1["title"])

        bad_nan = self._unit("A-01")
        bad_nan["score"] = float("nan")
        with self.assertRaises(ValueError):
            board.render({"units": [bad_nan], "packages": {}, "phase": ""}, built_at="2026-12-24T00:00+00:00")
        with self.assertRaises(ValueError):
            board.render({"units": [u1, dict(u1)], "packages": {}, "phase": ""}, built_at="2026-12-24T00:00+00:00")

        with patch.object(Path, "read_text", return_value="<html>truncated"):
            with self.assertRaises(ValueError):
                board.render({"units": [u1], "packages": {}, "phase": ""}, built_at="2026-12-24T00:00+00:00")

    def test_html_snapshot_preserved_on_error(self):
        with tempfile.TemporaryDirectory() as tmp:
            target = Path(tmp) / "snap.html"
            target.write_text("previous-good-snapshot", encoding="utf-8")
            bad = self._unit("A-01")
            bad["metric"] = float("nan")

            def registry(root, *, board):
                board.update(units=[bad], packages={}, readiness=[])
                return [], "validated"

            self.check.side_effect = registry
            self.assertEqual(self.invoke("--html", str(target)), 1)
            self.assertEqual(target.read_text(encoding="utf-8"), "previous-good-snapshot")

    def test_claims_reject_duplicate_keys_duplicate_tasks_nan_and_sort_deterministically(self):
        bad_bodies = [
            '[{"task":"T1","task":"T2","state":"Active","owner":"a","paths":[],"resources":[]}]',
            '[{"task":"T1","state":"Active","owner":"a","paths":[],"resources":[],"extra":NaN}]',
            json.dumps([
                dict(task="T1", state="Active", owner="a", paths=[], resources=[]),
                dict(task="t1", state="Review", owner="b", paths=[], resources=[]),
            ]),
            json.dumps([dict(task="T1", state="Active", owner="   ", paths=[], resources=[])]),
            json.dumps([dict(task="T1", state="Active", owner="a", paths=[""], resources=[])]),
            json.dumps([dict(task="T1", state="Active", owner="a", paths=[], resources=[], source=123)]),
        ]
        for body in bad_bodies:
            with self.subTest(body=body):
                self.out.seek(0)
                self.out.truncate(0)
                self.err.seek(0)
                self.err.truncate(0)
                self.run.return_value = subprocess.CompletedProcess([], 0, body, "")
                self.assertEqual(self.invoke("--claims"), 1)
                self.assertEqual(self.out.getvalue(), "")

        rec_a = dict(task="B-2", state="Active", owner="bob", paths=["z", "a"], resources=[])
        rec_b = dict(task="A-1", state="Review", owner="amy", paths=[], resources=["r2", "r1"])
        outputs = []
        for recs in ([rec_a, rec_b], [rec_b, rec_a]):
            self.out.seek(0)
            self.out.truncate(0)
            self.run.return_value = subprocess.CompletedProcess([], 0, json.dumps(recs), "")
            self.assertEqual(self.invoke("--claims"), 0)
            outputs.append(self.out.getvalue())
        self.assertEqual(outputs[0], outputs[1])
        self.assertIn('["a", "z"]', outputs[0])
        self.assertLess(outputs[0].index("A-1 [Review]"), outputs[0].index("B-2 [Active]"))

    def test_default_view_preserves_unencodable_characters_on_gbk_stdout(self):
        def registry(root, *, board):
            board.update(units=[self._unit("A-01", title="rocket🚀", owner="dev🚀")], readiness=[])
            return [], "validated"

        self.check.side_effect = registry
        target = BytesIO()
        with TextIOWrapper(target, encoding="gbk", write_through=True) as stream:
            with redirect_stdout(stream):
                self.assertEqual(self.invoke("--phase", "M0"), 0)
            decoded = target.getvalue().decode("gbk")
            self.assertIn(r"rocket\U0001f680", decoded)

    def test_real_check_on_corrupt_utf8_markdown_fails_closed(self):
        import check_docs

        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "docs").mkdir()
            (root / "specs").mkdir()
            (root / "docs" / "corrupt.md").write_bytes(b"\xff\xfe\x00truncated")
            self.check.side_effect = check_docs.check
            with patch.object(board, "ROOT", root):
                self.assertEqual(self.invoke(), 1)
            self.assertEqual(self.out.getvalue(), "")
            self.assertIn("registry check failed", self.err.getvalue())
