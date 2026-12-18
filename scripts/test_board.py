"""Board CLI tests. Never read or modify the workspace reservation database."""
from contextlib import redirect_stderr, redirect_stdout
from io import BytesIO, StringIO, TextIOWrapper
import json
import subprocess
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
