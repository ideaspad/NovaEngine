"""GPU-free checks for WebGL2 capture validation."""

import runpy
import unittest
from pathlib import Path


verify_indexed_draws = runpy.run_path(str(Path(__file__).with_name("verify.py")))["verify_indexed_draws"]


class IndexedRibbonTest(unittest.TestCase):
    def setUp(self):
        self.mesh = dict(inputs=[[0, 0x8B52, 1], [1, 0x8B52, 1]], count=66, instances=1)
        self.first = dict(self.mesh, kind="indexed", indexBound=True, indexOffset=0, indexType=0x1403,
                          restored=False)
        self.restored = dict(self.first, restored=True)

    def test_indexed_before_and_after_restore(self):
        verify_indexed_draws([self.first, self.restored])

    def test_expanded_arrays_rejected(self):
        # run-hp5y1r4q used this 66-vertex draw signature in both phases.
        expanded = dict(self.mesh, kind="instanced")
        with self.assertRaises(RuntimeError):
            verify_indexed_draws([expanded, expanded])

    def test_bad_second_draw_rejected(self):
        for field, value in dict(kind="instanced", indexBound=False, indexOffset=2, indexType=0x1405,
                                 restored=False, count=24, instances=2).items():
            with self.subTest(field=field), self.assertRaises(RuntimeError):
                verify_indexed_draws([self.first, {**self.restored, field: value}])

    def test_missing_restore_rejected(self):
        with self.assertRaises(RuntimeError):
            verify_indexed_draws([self.first])
