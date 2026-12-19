"""Replay the actual Activity surface, scheduling and frame callbacks on a host JVM."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


HOST = """
class Replay {
    static class SurfaceHolder {
        boolean valid = true;
        Rect rect = new Rect();
        Rect getSurfaceFrame() { return rect; }
        SurfaceHolder getSurface() { return this; }
        boolean isValid() { return valid; }
    }
    static class Rect { int w = 1; int width() { return w; } int height() { return 1; } }
    static class WindowInsets {
        WindowInsets getDisplayCutout() { return null; }
        int getSafeInsetTop() { return 0; }
        int getSafeInsetBottom() { return 0; }
        int getSafeInsetLeft() { return 0; }
        int getSafeInsetRight() { return 0; }
    }
    static class GameView {
        SurfaceHolder holder = new SurfaceHolder();
        SurfaceHolder getHolder() { return holder; }
        WindowInsets getRootWindowInsets() { return null; }
        void getLocationInWindow(int[] pos) {}
        GameView getRootView() { return this; }
        int getWidth() { return 1; }
        int getHeight() { return 1; }
    }
    static class InputConnection {}
    static class Choreographer {
        static final Choreographer INSTANCE = new Choreographer();
        static Choreographer getInstance() { return INSTANCE; }
        void postFrameCallback(Replay target) {
            if (target.queued) throw new AssertionError("duplicate callback");
            target.queued = true;
        }
        void removeFrameCallback(Replay target) { target.queued = false; }
    }
    Replay getResources() { return this; }
    Replay getDisplayMetrics() { return this; }
    float density = 1;
    boolean queued;
    int attempts, code, response = 1, width, stops;
    int attachSurface(long session, SurfaceHolder s, int w, int h, float d, int t, int b, int l, int r) {
        ++attempts;
        width = w;
        return response;
    }
    void detach(long session) {}
    void shutdown(long session) { ++stops; }
    boolean lifecycle(long session, boolean paused, boolean focus) { return true; }
    int frame(long session, long now) { return code; }
    boolean editing(long session) { return false; }
    void keyboard(boolean on) {}
    void fail() { failed = true; stop(); }
    // FIELDS
    // CALLBACK
    void tick(int result) {
        if (!queued) throw new AssertionError("no callback");
        queued = false;
        code = result;
        doFrame(0);
    }
    void resize(int w) {
        view.holder.rect.w = w;
        surfaceChanged(view.holder, 0, w, 1);
    }
    static void runSteady(Replay target, int count) {
        for (int i = 0; i < count; ++i) target.tick(1);
    }
    Replay() { session = 1; view = new GameView(); attached = resumed = focused = true; sync(); }
    public static void main(String[] args) {
        Replay broken = new Replay();
        for (int i = 0; i < 3; ++i) {
            for (int j = 0; j < 59; ++j) broken.tick(1);
            broken.tick(2);
            broken.tick(0);
            if (i < 2) broken.tick(1); // reattach
        }
        if (!broken.failed || broken.attempts != 2 || broken.queued) throw new AssertionError("unbounded recreation");
        Replay healthy = new Replay();
        for (int i = 0; i < 4; ++i) {
            healthy.tick(0);
            healthy.tick(1);
            for (int j = 0; j < 60; ++j) healthy.tick(1);
        }
        if (healthy.failed || healthy.attempts != 4) throw new AssertionError("recovery budget not restored");

        Replay retry = new Replay();
        retry.tick(0);
        retry.response = 2;
        retry.tick(1);
        retry.resumed = false;
        retry.sync();
        retry.doFrame(0);
        retry.resize(800);
        retry.focused = false;
        retry.resumed = true;
        retry.sync();
        retry.doFrame(0);
        if (retry.queued || retry.attempts != 1) throw new AssertionError("reattach while inactive");
        retry.focused = true;
        retry.sync();
        retry.resize(900);
        retry.resize(1000);
        retry.response = 1;
        retry.tick(1);
        if (!retry.attached || retry.width != 1000 || retry.attempts != 2) throw new AssertionError("stale size");
        retry.tick(0);
        if (!retry.failed) throw new AssertionError("resize reset retry budget");

        for (int fatal : new int[]{0, -1, 3}) {
            Replay rejected = new Replay();
            rejected.resize(300);
            rejected.response = fatal;
            rejected.tick(1);
            rejected.resize(500);
            rejected.doFrame(0);
            if (!rejected.failed || rejected.stops != 1 || rejected.queued || rejected.attempts != 1)
                throw new AssertionError("fatal attach retried");
        }
        Replay obsolete = new Replay();
        obsolete.resize(700);
        obsolete.view.holder.valid = false;
        obsolete.tick(1);
        obsolete.surfaceDestroyed(obsolete.view.holder);
        obsolete.view.holder.valid = true;
        obsolete.doFrame(0);
        if (obsolete.queued || obsolete.attempts != 0) throw new AssertionError("resurrected destroyed surface");
        obsolete.resize(701);
        obsolete.tick(1);
        if (!obsolete.attached || obsolete.width != 701) throw new AssertionError("new surface ignored");
        Replay stale = new Replay();
        stale.resize(300);
        stale.response = 2;
        for (int i = 0; i < 3; ++i) stale.tick(1);
        if (!stale.failed || stale.attempts != 3 || stale.queued) throw new AssertionError("endless resize");

        // Dimension 1 (Normal) & Dimension 2 (Boundary): rapid resize storm coalesces to latest size.
        Replay burst = new Replay();
        for (int w = 400; w <= 890; w += 10) burst.resize(w);
        burst.tick(1);
        if (!burst.attached || burst.width != 890 || burst.attempts != 1)
            throw new AssertionError("rapid resize storm did not coalesce to single latest attach");
        // Verify FrameSlotBusy (code=2) neither triggers retry nor advances 60-frame quota restore.
        burst.tick(0); // retries=1, pendingSurface=true
        burst.tick(1); // reattach -> attached=true, retries=1
        for (int j = 0; j < 59; ++j) burst.tick(1);
        for (int j = 0; j < 10; ++j) burst.tick(2); // Busy must not restore quota
        if (burst.retries != 1) throw new AssertionError("FrameSlotBusy restored retry budget early");
        burst.tick(1); // 60th presented frame restores quota
        if (burst.retries != 0 || burst.recoveryFrames != 0)
            throw new AssertionError("60th presented frame failed to restore retry budget");

        // Dimension 4 (Recovery): transient failure -> recreate -> first valid frame -> sustained recovery.
        Replay recover = new Replay();
        recover.resize(1080);
        recover.response = 2; // transient attach failure
        recover.tick(1);      // attempt 1 -> retries=1, pendingSurface=true
        if (recover.attached || recover.failed || recover.retries != 1)
            throw new AssertionError("transient attach should schedule retry");
        recover.resize(1920);
        recover.response = 1; // surface valid again
        recover.tick(1);      // attempt 2 -> attached at 1920
        if (!recover.attached || recover.width != 1920 || recover.attempts != 2)
            throw new AssertionError("recovery attach failed");
        recover.tick(1);      // first valid presented frame
        if (recover.failed || recover.recoveryFrames != 1)
            throw new AssertionError("first post-recovery presented frame not counted");

        // Dimension 5 (Real perf): zero per-frame Java heap allocations across steady doFrame ticks.
        Replay steady = new Replay();
        steady.resize(1080);
        steady.tick(1); // attach
        com.sun.management.ThreadMXBean tmx =
            (com.sun.management.ThreadMXBean) java.lang.management.ManagementFactory.getThreadMXBean();
        boolean trackAlloc = tmx.isThreadAllocatedMemorySupported();
        if (trackAlloc) {
            for (int i = 0; i < 16; ++i) tmx.getCurrentThreadAllocatedBytes();
        }
        System.nanoTime();
        for (int w = 0; w < 4; ++w) runSteady(steady, 10000); // finish tiered JIT warmup
        long allocBefore = trackAlloc ? tmx.getCurrentThreadAllocatedBytes() : -1L;
        long startNs = System.nanoTime();
        final int steadyFrames = 20000;
        runSteady(steady, steadyFrames);
        long elapsedNs = System.nanoTime() - startNs;
        long allocAfter = trackAlloc ? tmx.getCurrentThreadAllocatedBytes() : -1L;
        long allocDelta = (allocBefore >= 0 && allocAfter >= 0) ? (allocAfter - allocBefore) : 0L;
        if (allocDelta != 0L)
            throw new AssertionError("steady-state doFrame allocated Java bytes: " + allocDelta);
        System.out.println("REPLAY_PERF frames=" + steadyFrames + " alloc_bytes=" + allocDelta
            + " elapsed_ns=" + elapsedNs + " ns_per_frame=" + (elapsedNs / steadyFrames));
    }
}
"""


class RecoveryTests(unittest.TestCase):
    def test_tristate_attach_uses_distinct_jni_symbol(self):
        root = Path(__file__).resolve().parents[2]
        java = (root / "templates/android/GameActivity.java.tmpl").read_text(encoding="utf8")
        cpp = (root / "shells/android/game/game_bridge.cpp").read_text(encoding="utf8")
        self.assertIn("native int attachSurface(", java)
        self.assertIn("JNIEXPORT jint JNICALL Java_com_novaengine_game_GameActivity_attachSurface(", cpp)
        self.assertNotIn("GameActivity_attach(", cpp)
        self.assertNotIn("native boolean attach(", java)

    def test_success_then_failure(self):
        javac = os.environ.get("JAVAC") or shutil.which("javac")
        java = os.environ.get("JAVA") or shutil.which("java")
        if not javac or not java:
            self.skipTest("JDK unavailable for frame recovery")
        root = Path(__file__).resolve().parents[2]
        tmpl = (root / "templates/android/GameActivity.java.tmpl").read_text(encoding="utf8")
        constants = tmpl[tmpl.index("    private static final int ATTACHED"):tmpl.index("    private static native int attach")]
        fields = constants + tmpl[tmpl.index("    private long session;"):tmpl.index("    @Override public void onCreate(")]
        stop = tmpl[tmpl.index("    private void stop()"):tmpl.index("    @Override protected void onDestroy()")]
        callbacks = tmpl[tmpl.index("    @Override public void surfaceChanged("):tmpl.index("    private void keyboard(")]
        callback = stop + callbacks.replace("@Override ", "").replace("android.view.DisplayCutout", "WindowInsets")
        with tempfile.TemporaryDirectory() as temp:
            source = HOST.replace("// FIELDS", fields).replace("// CALLBACK", callback)
            Path(temp, "Replay.java").write_text(source, encoding="utf8")
            subprocess.run([javac, "Replay.java"], check=True, cwd=temp)
            subprocess.run([java, "-cp", ".", "Replay"], check=True, cwd=temp)


if __name__ == "__main__":
    unittest.main()
