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
        int CURSOR_UPDATE_IMMEDIATE = 1, CURSOR_UPDATE_MONITOR = 2, CURSOR_UPDATE_FILTER_INSERTION_MARKER = 16;
        boolean requestCursorUpdates(int mode);
        boolean requestCursorUpdates(int mode, int filter);
        boolean setComposingText(CharSequence text, int cursor);
        boolean commitText(CharSequence text, int cursor);
        boolean finishComposingText();
        boolean deleteSurroundingText(int before, int after);
        boolean sendKeyEvent(KeyEvent event);
        boolean performEditorAction(int action);
        void closeConnection();
    }
    abstract static class BaseInputConnection implements InputConnection {
        BaseInputConnection(GameView view, boolean fullEditor) {}
        public void closeConnection() { finishComposingText(); }
    }
    static class KeyEvent {}
    abstract static class SurfaceView {
        SurfaceView(GameActivity owner) {}
        void setFocusableInTouchMode(boolean focus) {}
        Object getWindowToken() { return this; }
        boolean dispatchKeyEvent(KeyEvent event) { throw new AssertionError("unexpected key event"); }
        int offset = 15;
        void getLocationOnScreen(int[] v) { v[0] = offset; v[1] = 42; }
        int getWidth() { return 640; }
        int getHeight() { return 384; }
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
    static class Matrix {
        int dx, dy;
        void setTranslate(int x, int y) { dx = x; dy = y; }
    }
    static class CursorAnchorInfo {
        static final int FLAG_HAS_INVISIBLE_REGION = 2, FLAG_HAS_VISIBLE_REGION = 1;
        float screenX, screenY, height;
        int flags;
        static class Builder {
            Matrix matrix;
            CursorAnchorInfo anchor = new CursorAnchorInfo();
            Builder setMatrix(Matrix m) { matrix = m; return this; }
            Builder setInsertionMarkerLocation(float x, float y, float baseline, float bottom, int flags) {
                anchor.screenX = x + matrix.dx;
                anchor.screenY = y + matrix.dy;
                anchor.height = bottom - y;
                anchor.flags = flags;
                return this;
            }
            CursorAnchorInfo build() { return anchor; }
        }
    }
    static class InputMethodManager {
        static final int SHOW_IMPLICIT = 1;
        int restarts, updates;
        CursorAnchorInfo anchor;
        void restartInput(GameView view) { ++restarts; }
        void updateCursorAnchorInfo(GameView view, CursorAnchorInfo a) { ++updates; anchor = a; }
        void showSoftInput(GameView view, int flags) {}
        void hideSoftInputFromWindow(Object token, int flags) {}
    }
    final InputMethodManager ime = new InputMethodManager();
    InputMethodManager getSystemService(Class<?> type) { return ime; }

    // FIELDS
    // CONNECTION
        private boolean press(int code) { throw new AssertionError("stale key " + code); }
    }

    private boolean accept = true;
    private int calls, op;
    private String sent;
    private long generation = 44;
    private boolean stale;
    private float height = 17;
    private long textGeneration(long session) { return generation; }
    private boolean textCaret(long session, long target, float[] rect) {
        check(target == generation, "no stale caret");
        rect[0] = 6; rect[1] = 19; rect[2] = height;
        return true;
    }
    private int editOperation(long session, long target, int operation, byte[] payload) {
        check(target == generation, "wrong target");
        ++calls;
        op = operation;
        sent = new String(payload, StandardCharsets.UTF_8);
        return stale && operation != 0 ? 2 : accept ? 1 : 0;
    }
    private InputConnection open() { return view.onCreateInputConnection(new EditorInfo()); }
    private static void check(boolean ok, String step) {
        if (!ok) throw new AssertionError(step);
    }

    private void exercise() {
        view = new GameView();
        keyboard(generation);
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

        keyboard(0);
        check(op == 0 && open() == null, "focus loss");
        keyboard(generation);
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

        InputConnection fourth = open();
        check(fourth.setComposingText("accepted", 1), "fourth preedit");
        before = calls;
        check(!fourth.setComposingText("\ud800", 1) && calls == before, "unpaired surrogate");
        check(fourth.finishComposingText() && sent.equals("accepted"), "failed conversion keeps preedit");
        check(fourth.setComposingText("obsolete", 1), "compose before editor switch");
        ++generation;
        before = calls;
        check(!fourth.finishComposingText() && !fourth.commitText("late", 1) &&
              !fourth.setComposingText("late", 1) && !fourth.deleteSurroundingText(1, 0) &&
              !fourth.requestCursorUpdates(1) && !fourth.sendKeyEvent(new KeyEvent()) &&
              open() == null, "switch before next frame");
        int restarts = ime.restarts;
        keyboard(generation);
        check(ime.restarts == restarts + 1 && calls == before, "editor switch, no cancel to new target");
        InputConnection fifth = open();
        fourth.closeConnection();
        check(calls == before && fifth.commitText("fresh", 1) && op == 3, "new editor");
        check(fifth.setComposingText("old", 1), "submit stale");
        stale = true;
        check(!fifth.commitText("old", 1) && op == 0, "stale lease explicitly canceled");
        stale = false;
        before = calls;
        check(!fifth.finishComposingText() && !fifth.commitText("retry", 1) &&
              open() == null && calls == before, "no stale retry");
        keyboard(generation);
        InputConnection sixth = open();
        check(sixth.commitText("new", 1) && op == 3, "replacement on same editor");
        check(!sixth.requestCursorUpdates(1, 1024) && !sixth.requestCursorUpdates(1024), "unsupported mode");
        check(sixth.requestCursorUpdates(3, 16) && ime.updates == 1, "immediate and monitor");
        check(ime.anchor.screenX == 21 && ime.anchor.screenY == 61 && ime.anchor.height == 17 &&
              ime.anchor.flags == 1, "physical coordinates, including surface origin");
        keyboard(generation);
        check(ime.updates == 1, "unchanged anchor suppressed");
        view.offset = 31;
        keyboard(generation);
        check(ime.updates == 2 && ime.anchor.screenX == 37, "surface moved");
        height = Float.NaN;
        keyboard(generation);
        check(ime.updates == 2, "no invalid anchor");
        height = 17;
        keyboard(generation);
        check(ime.updates == 3, "republish after missing anchor");
        check(sixth.requestCursorUpdates(0), "stop monitoring");
        ++view.offset;
        keyboard(generation);
        check(ime.updates == 3, "monitor stopped");
    }
    public static void main(String[] args) { new GameActivity().exercise(); }
}
"""


NATIVE_HOST = r"""
#include <assert.h>
#include <stdint.h>
#include <stddef.h>

#define JNIEXPORT
#define JNICALL
using jlong = int64_t;
using jint = int;
using jboolean = bool;
using jclass = void*;
using jfloat = float;
using jfloatArray = float*;
using jbyteArray = char*;
constexpr jint JNI_ABORT = 2;
struct JNIEnv {
    int releases{};
    int GetArrayLength(float*) { return 3; }
    int GetArrayLength(char*) { return 1; }
    char* GetByteArrayElements(char* p, void*) { return p; }
    void ReleaseByteArrayElements(char*, char*, jint mode) { assert(mode == JNI_ABORT); ++releases; }
    void SetFloatArrayRegion(float* a, int start, int n, float* src) {
        assert(start == 0 && n == 3);
        for (int i = 0; i < n; ++i) a[i] = src[i];
    }
    bool ExceptionCheck() const { return false; }
    void ExceptionClear() {}
};
struct StringView { StringView(const char* p, size_t n) { assert(*p == 'a' && n == 1u); } };
enum class ErrorCode { Ok, StaleLease, InvalidState, OutOfCapacity, InvalidArgument, Other };
struct Error { ErrorCode code; };
template<class T> struct Result {
    Error error;
    bool IsOk() const { return error.code == ErrorCode::Ok; }
    const Error& GetError() const { return error; }
};
static int errors;
void Report(const Error&) { ++errors; }
struct App {
    uint64_t generation = 42;
    int calls = 0;
    ErrorCode status = ErrorCode::Ok;
    uint64_t TextInputGeneration() const { return generation; }
    bool QueryTextCaret(float& x, float& y, float& h) { x=1; y=2; h=3; return true; }
    Result<void> ImeSetComposition(StringView) { ++calls; return {{status}}; }
    Result<void> ImeCommitComposition(StringView) { ++calls; return {{status}}; }
    Result<void> FeedTextInput(StringView) { ++calls; return {{status}}; }
    Result<void> ImeCancelComposition() { ++calls; return {{status}}; }
};
struct Session { App app; } session;
static Session* current = &session;
bool Live(jlong id) { return id == 1; }
bool Active(jlong id) { return Live(id); }
// BRIDGE
int main() {
    JNIEnv env{};
    auto& app = current->app;
    auto edit = Java_com_novaengine_game_GameActivity_editOperation;
    auto get = Java_com_novaengine_game_GameActivity_textGeneration;
    auto caret = Java_com_novaengine_game_GameActivity_textCaret;
    char text[] = "a";
    float xyz[3]{};
    assert(get(&env, nullptr, 1) == 42 && get(&env, nullptr, 2) == 0);
    assert(caret(&env, nullptr, 1, 42, xyz) && xyz[0] == 1 && xyz[1] == 2 && xyz[2] == 3);
    assert(edit(&env, nullptr, 1, 42, 1, text) == 1);
    app.generation = 43;
    assert(!caret(&env, nullptr, 1, 42, xyz));
    for (int op = 0; op <= 3; ++op)
        assert(edit(&env, nullptr, 1, 42, op, text) == 2);
    assert(app.calls == 1 && env.releases == 1);
    app.status = ErrorCode::OutOfCapacity;
    assert(edit(&env, nullptr, 1, 43, 2, text) == 0);
    app.status = ErrorCode::InvalidArgument;
    assert(edit(&env, nullptr, 1, 43, 1, text) == 0);
    app.status = ErrorCode::StaleLease;
    assert(edit(&env, nullptr, 1, 43, 2, text) == 2 && errors == 0);
    app.status = ErrorCode::Ok;
    assert(edit(&env, nullptr, 1, 43, 0, nullptr) == 1);
    app.status = ErrorCode::Other;
    assert(edit(&env, nullptr, 1, 43, 3, text) == 2 && errors == 1);
    assert(app.calls == 6 && env.releases == 5);
}
"""


class GameImeTests(unittest.TestCase):
    def test_native_generation_and_retry(self):
        compiler = next((path for c in ("cl", "g++", "clang++")
                         if (path := shutil.which(c)) and "emsdk" not in path.lower()), None)
        if not compiler:
            self.skipTest("Host C++ compiler unavailable")
        source = (TEMPLATE.parents[2] / "shells/android/game/game_bridge.cpp").read_text(encoding="utf8")
        fragment = source[source.index('extern "C" JNIEXPORT jlong JNICALL Java_com_novaengine_game_GameActivity_textGeneration'):
                          source.index("} // namespace nova::android_game")]
        with tempfile.TemporaryDirectory() as work:
            path = Path(work, "ime.cpp")
            path.write_text(NATIVE_HOST.replace("// BRIDGE", fragment), encoding="utf8")
            exe = path.with_name("ime.exe" if os.name == "nt" else "ime")
            if Path(compiler).stem.lower() == "cl":
                args = ["/nologo", "/std:c++20", "/W4", "/WX", "/GR-", str(path), f"/Fe:{exe}"]
            else:
                args = ["-std=c++20", "-Wall", "-Wextra", "-Werror", "-fno-exceptions", "-fno-rtti",
                        str(path), "-o", str(exe)]
            subprocess.run([compiler, *args], cwd=work, check=True)
            subprocess.run([str(exe)], cwd=work, check=True, timeout=10)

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
