package com.novaengine.android;

import android.app.Activity;
import android.content.res.AssetManager;
import android.os.Bundle;
import android.util.Log;
import android.view.Choreographer;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.Surface;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import android.widget.FrameLayout;

public final class NovaActivity extends Activity implements SurfaceHolder.Callback, Choreographer.FrameCallback {
    static { System.loadLibrary("nova_android_shell"); }
    private static final String TAG = "NovaShell";
    private static native boolean nativeAssets(AssetManager manager);
    private static native long nativeCreate();
    private static native boolean nativeStart(long id);
    private static native boolean nativeResume(long id);
    private static native boolean nativePause(long id);
    private static native boolean nativeStop(long id);
    private static native void nativeDestroy(long id);
    private static native void nativeTrim(long id);
    private static native void nativeFocus(long id, boolean focused);
    private static native boolean nativeSurface(long id, Surface surface, float density);
    private static native boolean nativeFrame(long id, long timeNs);
    private static native boolean nativeTouch(long id, int action, int pointer, float x, float y);
    private static native boolean nativeKey(long id, int key, boolean down);
    private static native String nativeDiagnostics(long id);

    // The handle, GL context and all probe callbacks stay on the main Looper.
    private long session;
    private boolean resumed;
    private boolean attached;
    private SurfaceView view;
    private Surface surface;
    private int pointer = -1;
    private int failures;

    @Override public void onCreate(Bundle state) {
        super.onCreate(state);
        session = nativeCreate();
        if (session == 0) {
            finish();
            return;
        }
        String diag = nativeDiagnostics(session);
        if (diag != null) {
            Log.i(TAG, "subsystem_diag " + diag);
        }
        AssetManager resources = getAssets();
        new Thread(() -> {
            boolean ready = nativeAssets(resources);
            runOnUiThread(() -> {
                if (session == 0 || isFinishing()) return;
                if (!ready) {
                    finish();
                    return;
                }
                view = new SurfaceView(this);
                view.getHolder().addCallback(this);
                view.setOnTouchListener((v, e) -> onTouchEvent(e));
                FrameLayout frame = new FrameLayout(this);
                frame.addView(view);
                frame.setOnApplyWindowInsetsListener((v, insets) -> {
                    v.setPadding(insets.getSystemWindowInsetLeft(), insets.getSystemWindowInsetTop(),
                                 insets.getSystemWindowInsetRight(), insets.getSystemWindowInsetBottom());
                    return insets;
                });
                setContentView(frame);
            });
        }, "NovaAssets").start();
    }

    @Override protected void onStart() {
        super.onStart();
        if (session != 0 && !nativeStart(session)) finish();
    }

    @Override protected void onResume() {
        super.onResume();
        if (session == 0 || !nativeResume(session)) return;
        resumed = true;
        nativeFocus(session, hasWindowFocus());
        schedule();
    }

    private void schedule() {
        Choreographer clock = Choreographer.getInstance();
        clock.removeFrameCallback(this);
        if (session != 0 && resumed && hasWindowFocus() && surface != null && surface.isValid()) {
            clock.postFrameCallback(this);
        }
    }

    @Override public void doFrame(long timeNs) {
        if (!resumed || session == 0 || surface == null) return;
        if (!attached) {
            attached = nativeSurface(session, surface, getResources().getDisplayMetrics().density);
            if (attached && view != null) {
                int[] loc = new int[2];
                view.getLocationOnScreen(loc);
                Log.i(TAG, "surface_layout origin=" + loc[0] + "," + loc[1]
                        + " view=" + view.getWidth() + "x" + view.getHeight()
                        + " density=" + getResources().getDisplayMetrics().density);
            }
        }
        if (!attached || !nativeFrame(session, timeNs)) {
            attached = false;
            pointer = -1;
            if (++failures >= 3) {
                Log.e(TAG, "presentation unavailable");
                finish();
                return;
            }
        } else {
            failures = 0;
        }
        schedule();
    }

    @Override public void surfaceCreated(SurfaceHolder holder) {
        surface = holder.getSurface();
        schedule();
    }

    @Override public void surfaceChanged(SurfaceHolder holder, int format, int width, int height) {
        if (session != 0 && attached) nativeSurface(session, null, 0);
        pointer = -1;
        attached = false;
        surface = holder.getSurface();
        schedule();
    }

    @Override public void surfaceDestroyed(SurfaceHolder holder) {
        surface = null;
        attached = false;
        pointer = -1;
        if (session != 0) nativeSurface(session, null, 0);
        schedule();
    }

    @Override public void onWindowFocusChanged(boolean focused) {
        super.onWindowFocusChanged(focused);
        if (!focused) pointer = -1;
        if (session != 0) nativeFocus(session, focused);
        schedule();
    }

    @Override public boolean onTouchEvent(MotionEvent event) {
        if (!attached || session == 0 || view == null) return false;
        int action = event.getActionMasked();
        int index = event.getActionIndex();
        if (action == MotionEvent.ACTION_DOWN) {
            pointer = event.getPointerId(index);
        } else if (action == MotionEvent.ACTION_CANCEL) {
            if (pointer >= 0) nativeTouch(session, 3, pointer, 0, 0);
            pointer = -1;
            return true;
        } else if (action == MotionEvent.ACTION_MOVE) {
            index = event.findPointerIndex(pointer);
        } else if (action != MotionEvent.ACTION_UP && action != MotionEvent.ACTION_POINTER_UP) {
            return true;
        }
        if (index < 0) return true;
        int eventPointer = event.getPointerId(index);
        if (pointer != eventPointer) {
            if (action == MotionEvent.ACTION_UP || action == MotionEvent.ACTION_POINTER_UP) {
                nativeTouch(session, 2, eventPointer, event.getX(index), event.getY(index));
            }
            return true;
        }
        int kind = action == MotionEvent.ACTION_DOWN ? 0 : action == MotionEvent.ACTION_MOVE ? 1 : 2;
        nativeTouch(session, kind, pointer, event.getX(index), event.getY(index));
        if (kind == 2) pointer = -1;
        return true;
    }

    private static int control(int key) {
        switch (key) {
            case KeyEvent.KEYCODE_A: case KeyEvent.KEYCODE_DPAD_LEFT: return 'A';
            case KeyEvent.KEYCODE_D: case KeyEvent.KEYCODE_DPAD_RIGHT: return 'D';
            case KeyEvent.KEYCODE_W: case KeyEvent.KEYCODE_DPAD_UP: return 'W';
            case KeyEvent.KEYCODE_S: case KeyEvent.KEYCODE_DPAD_DOWN: return 'S';
            case KeyEvent.KEYCODE_R: case KeyEvent.KEYCODE_ENTER: return 'R';
            default: return 0;
        }
    }

    @Override public boolean onKeyDown(int key, KeyEvent event) {
        int code = control(key);
        if (session == 0 || code == 0) return super.onKeyDown(key, event);
        if (event.getRepeatCount() == 0) nativeKey(session, code, true);
        return true;
    }

    @Override public boolean onKeyUp(int key, KeyEvent event) {
        int code = control(key);
        if (session == 0 || code == 0) return super.onKeyUp(key, event);
        nativeKey(session, code, false);
        return true;
    }

    @Override protected void onPause() {
        resumed = false;
        attached = false;
        pointer = -1;
        schedule();
        if (session != 0 && !nativePause(session)) {
            Log.e(TAG, "invalid pause");
        }
        super.onPause();
    }

    @Override protected void onStop() {
        if (session != 0 && !nativeStop(session)) Log.e(TAG, "invalid stop");
        super.onStop();
    }

    @Override public void onTrimMemory(int level) {
        if (session != 0) nativeTrim(session);
        super.onTrimMemory(level);
    }

    @Override public void onLowMemory() {
        if (session != 0) nativeTrim(session);
        super.onLowMemory();
    }

    @Override protected void onDestroy() {
        Choreographer.getInstance().removeFrameCallback(this);
        if (view != null) view.getHolder().removeCallback(this);
        if (session != 0) nativeDestroy(session);
        session = 0;
        super.onDestroy();
    }
}
