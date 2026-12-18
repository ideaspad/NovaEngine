"""Host regression for the game shell's Java connection state. No device or Android SDK."""

import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


TEMPLATE = Path(__file__).resolve().parents[2] / "templates/android/GameActivity.java.tmpl"

# Only framework entry points, key dispatch and JNI are stand-ins. FONT-06 covers
# the native capacity rejection that must leave the accepted preedit intact.
HOST = r"""
import java.nio.charset.StandardCharsets;

public final class GameActivity {
    interface InputConnection {
        boolean setComposingText(CharSequence text, int cursor);
        boolean commitText(CharSequence text, int cursor);
        boolean finishComposingText();
        boolean deleteSurroundingText(int before, int after);
        boolean performEditorAction(int action);
        void closeConnection();
    }
    abstract static class BaseInputConnection implements InputConnection {
        BaseInputConnection(GameView view, boolean fullEditor) {}
        public void closeConnection() { finishComposingText(); }
    }
    abstract static class SurfaceView {
        SurfaceView(GameActivity owner) {}
        void setFocusableInTouchMode(boolean focus) {}
        Object getWindowToken() { return this; }
        abstract boolean onCheckIsTextEditor();
        abstract InputConnection onCreateInputConnection(EditorInfo info);
    }
    static class InputType {
        static final int TYPE_CLASS_TEXT = 1, TYPE_TEXT_FLAG_NO_SUGGESTIONS = 2;
    }
    static class EditorInfo {
        int inputType, imeOptions;
        static final int IME_FLAG_NO_EXTRACT_UI = 1, IME_ACTION_DONE = 2;
    }
    static class InputMethodManager {
        static final int SHOW_IMPLICIT = 1;
        void restartInput(GameView view) {}
        void showSoftInput(GameView view, int flags) {}
        void hideSoftInputFromWindow(Object token, int flags) {}
    }
    InputMethodManager getSystemService(Class<?> type) { return new InputMethodManager(); }

    // FIELDS
    // CONNECTION
        private boolean press(int code) { throw new AssertionError("stale key " + code); }
    }

    private boolean accept = true;
    private int calls, op;
    private String sent;
    private boolean text(long session, int operation, byte[] payload) {
        ++calls;
        op = operation;
        sent = new String(payload, StandardCharsets.UTF_8);
        return accept;
    }
    private InputConnection open() { return view.onCreateInputConnection(new EditorInfo()); }
    private static void check(boolean ok, String step) {
        if (!ok) throw new AssertionError(step);
    }

    private void exercise() {
        view = new GameView();
        keyboard(true);
        InputConnection first = open();
        check(first.setComposingText("ni", 1), "begin");
        accept = false;
        check(!first.setComposingText("rejected", 1), "preedit refusal");
        check(!first.finishComposingText() && op == 2 && sent.equals("ni"), "finish accepted preedit");
        int before = calls;
        check(!first.finishComposingText() && calls == before + 1 && op == 2, "repeat failed finish");
        check(!first.commitText("no", 1), "commit refusal");
        check(!first.performEditorAction(0), "no Enter while finish fails");
        accept = true;
        check(first.finishComposingText() && op == 2 && sent.equals("ni"), "retry accepted preedit");
        check(first.commitText("7", 1) && op == 3, "direct after commit");

        check(first.setComposingText("old", 1), "start old");
        InputConnection second = open();
        check(op == 0, "restart cancels previous preedit");
        check(second.setComposingText("hao", 1), "replacement");
        before = calls;
        first.closeConnection();
        check(!first.setComposingText("late", 1) && !first.commitText("late", 1), "stale edits");
        check(!first.deleteSurroundingText(1, 0) && !first.performEditorAction(0), "stale keys");
        check(calls == before, "stale close must not cancel replacement");

        keyboard(false);
        check(op == 0 && open() == null, "focus loss");
        keyboard(true);
        before = calls;
        check(!second.commitText("late", 1) && calls == before, "focus regained before reconnect");
        InputConnection third = open();
        check(third.setComposingText("xin", 1), "new focus");
        before = calls;
        second.closeConnection();
        check(calls == before, "delayed close after focus loss");
        check(third.commitText("新", 1) && op == 2 && sent.equals("新"), "UTF-8 commit");
        check(third.setComposingText("cancel", 1) && third.commitText("", 1) && op == 0, "cancel");
        third.closeConnection();
        before = calls;
        third.closeConnection();
        check(!third.finishComposingText() && calls == before, "closed connection");
    }
    public static void main(String[] args) { new GameActivity().exercise(); }
}
"""


class GameImeTests(unittest.TestCase):
    def test_connection_callbacks(self):
        home = os.environ.get("JAVA_HOME")
        search = str(Path(home) / "bin") if home else None
        javac = shutil.which("javac", path=search) or shutil.which("javac")
        java = shutil.which("java", path=search) or shutil.which("java")
        if not javac or not java:
            self.skipTest("JDK unavailable for the host InputConnection regression")
        template = TEMPLATE.read_text(encoding="utf-8")
        fields = template[template.index("    private long session;"):
                          template.index("    @Override public void onCreate(")]
        connection = template[template.index("    private void keyboard("):
                              template.index("        private boolean press(")]
        host = HOST.replace("// FIELDS", fields).replace("// CONNECTION", connection)
        with tempfile.TemporaryDirectory() as work:
            Path(work, "GameActivity.java").write_text(host, encoding="utf-8")
            subprocess.run([javac, "-encoding", "UTF-8", "GameActivity.java"], cwd=work, check=True)
            subprocess.run([java, "-cp", ".", "GameActivity"], cwd=work, check=True)


if __name__ == "__main__":
    unittest.main()
