"""Windows profile cleanup must retain real failures, never mask a failed capture."""
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parent))
import capture


def failure(code):
    error = PermissionError("busy")
    error.winerror = code
    return error


class Cleanup(unittest.TestCase):
    def test_isolated_profile_is_removed_on_capture_error(self):
        with tempfile.TemporaryDirectory() as base:
            marker = Path(base) / "keep"
            marker.write_bytes(b"untouched")
            with self.assertRaisesRegex(RuntimeError, "capture"):
                with capture.private_profile(base) as path:
                    self.assertTrue(Path(path).is_dir())
                    (Path(path) / "owner").write_bytes(b"profile")
                    raise RuntimeError("capture")
            self.assertFalse(Path(path).exists())
            self.assertEqual(marker.read_bytes(), b"untouched")

    def test_only_transient_windows_locks_are_retried(self):
        with patch("capture.tempfile.TemporaryDirectory") as temp, patch("capture.time.sleep") as sleep:
            cleanup = temp.return_value.cleanup
            cleanup.side_effect = [failure(5), failure(32), failure(145), None]
            with capture.private_profile("isolated"):
                pass
            self.assertEqual(cleanup.call_count, 4)
            self.assertEqual(sleep.call_count, 3)
            cleanup.side_effect = failure(112)
            with self.assertRaises(PermissionError):
                with capture.private_profile("isolated"):
                    pass
            self.assertEqual(cleanup.call_count, 5)

    def test_persistent_lock_is_an_error(self):
        with patch("capture.tempfile.TemporaryDirectory") as temp, \
                patch("capture.time.monotonic", side_effect=[10, 26]):
            temp.return_value.cleanup.side_effect = failure(5)
            with self.assertRaises(PermissionError):
                with capture.private_profile("isolated"):
                    pass
            temp.return_value.cleanup.assert_called_once()


if __name__ == "__main__":
    unittest.main()
