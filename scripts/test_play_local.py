"""Local play, receipt tracing and freezing must not consume the offline acceptance."""
import unittest

from check_docs import ROOT, check


class PlayPrerequisites(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        board = {}
        errors, _ = check(ROOT, board=board)
        if errors:
            raise AssertionError("\n".join(errors))
        # A package consumes all its children. A child inherits the direct
        # prerequisites of its parent, never its siblings automatically.
        cls.graph = {name: set(item["deps"]) for name, item in board["packages"].items()}
        for unit in board["units"]:
            cls.graph[unit["id"]] = set(unit["deps"])
            cls.graph[unit["parent"]].add(unit["id"])

    def closure(self, name):
        seen = set()
        pending = [name]
        while pending:
            for dependency in self.graph[pending.pop()] - seen:
                seen.add(dependency)
                pending.append(dependency)
        return seen

    def test_local_installation_before_both_games(self):
        for name in ("PLRACE-01", "PLRACE-02", "PLRACE-03", "PLTRACE-03", "PLROUND-01"):
            with self.subTest(name=name):
                deps = self.closure(name)
                self.assertLessEqual({"PLFIRST-01", "PLFIRST-02", "TASK-012-05",
                                      "TASK-012-06", "TASK-012-07"}, deps)
                self.assertTrue({"TASK-012-04", "PLFIRST-03"}.isdisjoint(deps))

    def test_trace_needs_the_actual_games_and_freeze_needs_the_trace(self):
        self.assertLessEqual({"PLRACE-02", "PLRACE-03", "PLTRACE-02", "TASK-012-10"},
                             self.closure("PLTRACE-03"))
        self.assertLessEqual({"TASK-012-08", "TASK-012-09", "PLRISK-01", "PLTRACE-03"},
                             self.closure("PLROUND-01"))
        self.assertIn("PLROUND-01", self.closure("PLROUND-02"))

    def test_desktop_signoff_keeps_the_offline_installation(self):
        for name in ("PLROUND-03", "TASK-012-12"):
            with self.subTest(name=name):
                self.assertLessEqual({"PLROUND-02", "PLFIRST-03", "TASK-012-04"}, self.closure(name))
