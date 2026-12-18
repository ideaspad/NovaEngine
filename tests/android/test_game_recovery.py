"""Run the actual frame callback against a host Choreographer and surface."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


HOST = """
class Replay {
    static class SurfaceHolder {
        Rect getSurfaceFrame() { return new Rect(); }
        SurfaceHolder getSurface() { return this; }
        boolean isValid() { return true; }
    }
    static class Rect { int width() { return 1; } int height() { return 1; } }
    static class GameView { SurfaceHolder getHolder() { return new SurfaceHolder(); } }
    static class InputConnection {}
    static class Choreographer {
        static Choreographer getInstance() { return new Choreographer(); }
        void postFrameCallback(Replay target) {}
    }
    int attempts, code;
    int frame(long session, long now) { return code; }
    void surfaceDestroyed(SurfaceHolder holder) { attached = false; }
    void surfaceChanged(SurfaceHolder holder, int format, int w, int h) { ++attempts; attached = true; }
    boolean editing(long session) { return false; }
    void keyboard(boolean on) {}
    void fail() { failed = true; attached = false; }
    // FIELDS
    // CALLBACK
    void tick(int result) { code = result; doFrame(0); }
    Replay() { view = new GameView(); attached = resumed = focused = true; }
    public static void main(String[] args) {
        Replay broken = new Replay();
        for (int i = 0; i < 6; ++i) {
            broken.tick(1);
            broken.tick(2); // busy must not count as a successful frame
            broken.tick(0);
        }
        if (!broken.failed || broken.attempts != 2) throw new AssertionError("unbounded recreation");
        Replay healthy = new Replay();
        for (int i = 0; i < 4; ++i) {
            healthy.tick(0);
            for (int j = 0; j < 60; ++j) healthy.tick(1);
        }
        if (healthy.failed || healthy.attempts != 4) throw new AssertionError("recovery budget not restored");
    }
}
"""


class RecoveryTests(unittest.TestCase):
    def test_success_then_failure(self):
        javac = os.environ.get("JAVAC") or shutil.which("javac")
        java = os.environ.get("JAVA") or shutil.which("java")
        if not javac or not java:
            self.skipTest("JDK unavailable for frame recovery")
        root = Path(__file__).resolve().parents[2]
        tmpl = (root / "templates/android/GameActivity.java.tmpl").read_text(encoding="utf8")
        fields = tmpl[tmpl.index("    private long session;"):tmpl.index("    @Override public void onCreate(")]
        callback = tmpl[tmpl.index("public void doFrame("):tmpl.index("    private void keyboard(")]
        with tempfile.TemporaryDirectory() as temp:
            source = HOST.replace("// FIELDS", fields).replace("// CALLBACK", callback)
            Path(temp, "Replay.java").write_text(source, encoding="utf8")
            subprocess.run([javac, "Replay.java"], check=True, cwd=temp)
            subprocess.run([java, "-cp", ".", "Replay"], check=True, cwd=temp)


if __name__ == "__main__":
    unittest.main()
