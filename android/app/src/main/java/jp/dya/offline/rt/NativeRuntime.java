// SPDX-License-Identifier: GPL-3.0-or-later
package jp.dya.offline.rt;

import android.app.Activity;
import android.content.res.AssetManager;
import android.os.Build;
import android.os.Handler;
import android.os.HandlerThread;
import android.os.Looper;
import android.os.Process;
import android.os.SystemClock;
import android.util.Log;
import android.view.Choreographer;
import android.view.InputDevice;
import android.view.MotionEvent;
import android.view.Surface;
import android.view.View;

import java.io.File;
import java.util.ArrayList;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.locks.LockSupport;

/**
 * The native runtime: runs the stored game's JavaScript on V8 (libdyart) and draws its WebGL and
 * 2D canvases with GLES into one surface. All JavaScript runs on one thread ("dya-js"), which
 * also owns the GL context; Choreographer on that thread drives requestAnimationFrame.
 */
public final class NativeRuntime {

    private static final String TAG = "DYART";
    private static boolean loaded;

    /** Callbacks into the app (UI thread). */
    public interface Shell {
        /** The page navigated (location.href = ..., window.open, link). */
        void onNavigate(String url);
        /** The runtime could not start (no GLES 3, a previous runtime still alive, ...). */
        void onRuntimeFailed();
        /** The page has drawn for the first time. */
        void onFirstFrame();
    }

    final Activity activity;
    final Shell shell;
    final String siteDir;
    private final View view;   // whose touches these are
    private volatile boolean drawn;
    private Host host;   // UI thread; null until start()
    private final HandlerThread thread;
    final Handler js;
    private final Handler ui = new Handler(Looper.getMainLooper());
    private Choreographer choreographer;
    private boolean framePosted;
    private boolean wantsFrames;   // the last frame asked for another
    private boolean paused;
    private boolean destroyed;
    /** Set (UI thread) when destroy() starts; dialogs then return at once. */
    volatile boolean closing;
    /** The wait of the alert/confirm/prompt the JS thread is blocked in, and its dialog (UI thread). */
    volatile CountDownLatch dialogWait;
    android.app.Dialog dialog;
    private final ArrayList<Runnable> heldWhilePaused = new ArrayList<>();
    private final float density;
    private int viewW = -1, viewH = -1;   // viewport in CSS px last given to the page (UI thread)
    private final Runnable timerTask = this::runTimers;

    static synchronized boolean load() {
        if (!loaded) {
            try {
                System.loadLibrary("c++_shared");
                // V8 is linked into libdyart when built from source; the prebuilt is a library of its own
                try { System.loadLibrary("v8android"); } catch (UnsatisfiedLinkError absent) { Log.d(TAG, "V8 is part of libdyart"); }
                System.loadLibrary("dyart");
                loaded = true;
            } catch (UnsatisfiedLinkError e) {
                Log.e(TAG, "native runtime not available", e);
            }
        }
        return loaded;
    }

    public static boolean available() {
        return load();
    }

    public NativeRuntime(Activity activity, View view, String siteDir, Shell shell) {
        this.activity = activity;
        this.shell = shell;
        this.siteDir = siteDir;
        this.density = activity.getResources().getDisplayMetrics().density;
        this.view = view;
        this.thread = new HandlerThread("dya-js", Process.THREAD_PRIORITY_DISPLAY);
        thread.start();
        this.js = new Handler(thread.getLooper());
    }

    /** The surface to draw into, or its new size (UI thread). layers: where layers can be added over it, or null. */
    public void surfaceChanged(Surface s, Surface layers, int w, int h) {
        js.post(() -> setSurface(s, layers));
        // the viewport follows the window (split screen, folding): a resize event like the WebView's
        int cw = (int) Math.floor(w / density + 1e-4), ch = (int) Math.floor(h / density + 1e-4);
        if (viewW < 0) { viewW = cw; viewH = ch; }
        else if (cw != viewW || ch != viewH) { viewW = cw; viewH = ch; event("resize", cw + "," + ch); }
    }

    /**
     * Detaches before the surface goes away. Nothing to wait for when the JS thread has ended, and it cannot
     * answer while it is blocked in a dialog (which needs this thread); otherwise waits briefly.
     */
    public void surfaceDestroyed() {
        final CountDownLatch done = new CountDownLatch(1);
        if (!js.postAtFrontOfQueue(() -> { setSurface(null, null); done.countDown(); })) return;
        if (closing || dialogWait != null) return;
        await(done, 1);
    }

    private Surface surface, layers;   // JS thread
    private boolean created;

    /** The window's surface is usually there before the runtime is. */
    private void setSurface(Surface s, Surface l) {
        surface = s;
        layers = l;
        if (created && !destroyed) nSurface(s, l);
    }

    /** Whether the page has drawn anything yet. */
    public boolean hasDrawn() { return drawn; }

    /** Starts the page (UI thread). */
    public void start(Boot boot, boolean debug) {
        final Host h = host = new Host(this, boot, new File(siteDir));
        js.post(() -> {
            choreographer = Choreographer.getInstance();
            AssetManager am = activity.getAssets();
            if (!nCreate(am, h, siteDir, density, boot.json, debug, boot.v8Workers)) {
                Log.e(TAG, "runtime failed to start");
                destroyed = true;
                ui.post(shell::onRuntimeFailed);
                return;
            }
            created = true;
            if (surface != null) nSurface(surface, layers);
            int comp = nCompositorTid();
            int[] tids = comp > 0 ? new int[] {Process.myTid(), comp} : new int[] {Process.myTid()};
            hints = FrameHints.start(activity, tids);
            nStart();
        });
    }

    /** Waits for the latch (seconds 0: without limit). An interrupt ends the wait and stays set. */
    static boolean await(CountDownLatch latch, int seconds) {
        try {
            if (seconds > 0) return latch.await(seconds, TimeUnit.SECONDS);
            latch.await();
            return true;
        } catch (InterruptedException e) {
            Thread.currentThread().interrupt();
            return false;
        }
    }

    // ------------------------------------------------------------ lifecycle

    public void pause() {
        js.post(() -> {
            paused = true;
            nEvent("visibility", "hidden");
            nPause(true);
        });
    }

    public void resume() {
        js.post(() -> {
            if (!paused) return;
            paused = false;
            nPause(false);
            nEvent("visibility", "visible");
            ArrayList<Runnable> held = new ArrayList<>(heldWhilePaused);
            heldWhilePaused.clear();
            for (Runnable r : held) r.run();
            if (framePosted) { framePosted = false; requestFrame(); }
            runTimers();
        });
    }

    /** Ends the page (navigation away or app exit). Blocks until the JS thread is done. */
    public void destroy() {
        // a JS thread blocked in alert/confirm/prompt is released (the dialog counts as cancelled)
        closing = true;
        CountDownLatch w = dialogWait;
        if (w != null) w.countDown();
        if (dialog != null) {
            try { dialog.dismiss(); } catch (IllegalArgumentException e) { Log.d(TAG, "the dialog's window is already gone"); }
            dialog = null;
        }
        final CountDownLatch done = new CountDownLatch(1);
        js.post(() -> {
            if (!destroyed) {
                nEvent("unload", "");   // errors of the page stay in the page
                destroyed = true;
                if (hints != null) hints.close();
                js.removeCallbacks(timerTask);
                nDestroy();
            }
            done.countDown();
        });
        if (!await(done, 3)) Log.w(TAG, "the JS thread is still busy; it ends the page when it gets to it");
        if (host != null) host.close();
        thread.quitSafely();
    }

    /** Delivers a page event (online/offline, ...) on the JS thread. */
    public void event(String name, String payload) {
        post(() -> nEvent(name, payload));
    }

    /** Runs r on the JS thread; while paused (like WebView.pauseTimers) it waits for resume. */
    void post(Runnable r) {
        js.post(() -> {
            if (destroyed) return;
            if (paused) heldWhilePaused.add(r); else r.run();
        });
    }

    void postUi(Runnable r) { ui.post(r); }

    // ------------------------------------------------------------ frames and timers (JS thread)

    private final Choreographer.FrameCallback frameCallback = new Choreographer.FrameCallback() {
        @Override public void doFrame(long frameTimeNanos) { frame(frameTimeNanos, 0); }
    };
    // API 33+: the frame's vsync id goes with it (SurfaceControl transactions carry it, as the
    // system's own buffer queues do, so SurfaceFlinger shows each frame on the vsync it was made for)
    private Object vsyncCallback;

    private void frame(long frameTimeNanos, long vsyncId) {
        framePosted = false;
        if (destroyed) return;
        if (paused) { framePosted = true; return; }   // re-posted on resume
        double wait = nLateWait();
        if (wait > 0) {
            if (wantsFrames) requestFrame();   // now: this frame may still be at work at the next vsync
            long until = frameTimeNanos + (long) (wait * 1e6);
            for (long left; (left = until - System.nanoTime()) > 100_000; ) LockSupport.parkNanos(left);
        }
        long t0 = System.nanoTime();
        touches.deliverAll(touchSink);
        nVsync(vsyncId, frameTimeNanos / 1e6);
        int r = nFrame(frameTimeNanos / 1e6);
        if (hints != null && (r & 4) == 0) hints.report(System.nanoTime() - t0);   // 4: native ADPF switch (debuggable builds)
        if (!drawn && (r & 2) != 0) { drawn = true; ui.post(shell::onFirstFrame); }
        wantsFrames = (r & 1) != 0;
        if (wantsFrames) requestFrame();
    }

    private FrameHints hints;

    void requestFrame() {
        if (framePosted || choreographer == null) return;
        framePosted = true;
        if (Build.VERSION.SDK_INT >= 33) {
            if (vsyncCallback == null) {
                vsyncCallback = (Choreographer.VsyncCallback) data -> {
                    Choreographer.FrameTimeline ft = data.getPreferredFrameTimeline();
                    frame(data.getFrameTimeNanos(), ft.getVsyncId());
                };
            }
            choreographer.postVsyncCallback((Choreographer.VsyncCallback) vsyncCallback);
        } else {
            choreographer.postFrameCallback(frameCallback);
        }
    }

    void setWake(double delayMs) {
        js.removeCallbacks(timerTask);
        if (delayMs >= 0) js.postAtTime(timerTask, SystemClock.uptimeMillis() + (long) Math.ceil(delayMs));
    }

    private void runTimers() {
        js.removeCallbacks(timerTask);
        if (destroyed || paused) return;
        double next = nTimers();
        if (next >= 0) js.postAtTime(timerTask, SystemClock.uptimeMillis() + (long) Math.ceil(next));
    }

    // ------------------------------------------------------------ input (UI thread -> JS thread)

    /** Measurement (Android 11+): moves come batched (true) or not, also with the finger down. Null: as shipped. */
    private Boolean batchedMoves;

    private void batchMoves(boolean on) {
        if (Build.VERSION.SDK_INT < 30) return;
        batchedMoves = on;
        view.requestUnbufferedDispatch(on ? InputDevice.SOURCE_CLASS_NONE : InputDevice.SOURCE_CLASS_POINTER);
    }

    public void onTouch(MotionEvent e) {
        if (touchLog != null) touchLog.add(e, SystemClock.uptimeMillis());
        int action = e.getActionMasked();
        // Android holds moves back until the UI thread's next vsync callback; the JS thread's frame of that
        // vsync has begun by then, so they would be shown a whole frame late. Unbuffered they come as
        // they happen, and each frame takes the newest.
        if (action == MotionEvent.ACTION_DOWN && batchedMoves == null) view.requestUnbufferedDispatch(e);   // until the finger is up
        int type;
        switch (action) {
            case MotionEvent.ACTION_DOWN: case MotionEvent.ACTION_POINTER_DOWN: type = TouchQueue.START; break;
            case MotionEvent.ACTION_MOVE: type = TouchQueue.MOVE; break;
            case MotionEvent.ACTION_UP: case MotionEvent.ACTION_POINTER_UP: type = TouchQueue.END; break;
            case MotionEvent.ACTION_CANCEL: type = TouchQueue.CANCEL; break;
            default: return;
        }
        followFinger(e, type);
        int n = e.getPointerCount();
        final int[] ids = new int[n];
        final float[] xs = new float[n], ys = new float[n];
        for (int i = 0; i < n; i++) {
            ids[i] = e.getPointerId(i);
            xs[i] = e.getX(i) / density;
            ys[i] = e.getY(i) / density;
        }
        final int changed = type == TouchQueue.MOVE ? -1 : e.getPointerId(e.getActionIndex());
        if (type == TouchQueue.CANCEL) {
            // every pointer is cancelled
            long seq = -1;
            for (int i = 0; i < n; i++) seq = touches.add(type, ids, xs, ys, ids[i], e.getEventTime());
            final long last = seq;
            post(() -> touches.deliverThrough(last, touchSink));
            return;
        }
        final long seq = touches.add(type, ids, xs, ys, changed, e.getEventTime());
        if (type == TouchQueue.MOVE) {
            // Like Chrome's rAF-aligned input: moves are delivered once per frame, right before the
            // animation frame callbacks, with the latest positions.
            if (seq >= 0) post(this::requestFrame);
        } else {
            post(() -> touches.deliverThrough(seq, touchSink));   // a move that came before goes first
        }
    }

    /** Every sample of the first pointer, as soon as it is here: the cursor is drawn from them (finger.cc). */
    private void followFinger(MotionEvent e, int type) {
        if (type == TouchQueue.CANCEL || type == TouchQueue.END && e.getActionIndex() == 0) {
            nFinger(-1, null);
            return;
        }
        int past = e.getHistorySize();
        double[] samples = new double[(past + 1) * 3];
        for (int i = 0; i <= past; i++) {
            boolean now = i == past;
            samples[i * 3] = Build.VERSION.SDK_INT >= 34
                    ? (now ? e.getEventTimeNanos() : e.getHistoricalEventTimeNanos(i)) / 1e6
                    : now ? e.getEventTime() : e.getHistoricalEventTime(i);
            samples[i * 3 + 1] = (now ? e.getX(0) : e.getHistoricalX(0, i)) / density;
            samples[i * 3 + 2] = (now ? e.getY(0) : e.getHistoricalY(0, i)) / density;
        }
        nFinger(e.getPointerId(0), samples);
    }

    private final TouchQueue touches = new TouchQueue();
    private final TouchQueue.Sink touchSink = t -> nTouch(t.type, t.ids, t.xs, t.ys, t.changed, t.time);

    // ------------------------------------------------------------ debug channel helpers

    /** Evaluates code on the JS thread and returns the result (debuggable builds only). */
    public String evalBlocking(String code) {
        if (code.startsWith("//input ")) {
            int mode = Integer.parseInt(code.substring(8).trim());
            ui.post(() -> batchMoves(mode == 0));
            return "ok";
        }
        if (code.startsWith("//touchlog")) return touchLog("//touchlog on".equals(code));
        final String[] out = {null};
        final CountDownLatch done = new CountDownLatch(1);
        js.post(() -> {
            out[0] = destroyed ? "ERR destroyed" : nEval(code);   // JavaScript errors come back as "ERR ..."
            done.countDown();
        });
        return await(done, 30) ? out[0] : "ERR timeout";
    }

    private volatile TouchLog touchLog;

    /** "//touchlog on" starts it; "//touchlog" returns what came since. */
    private String touchLog(boolean start) {
        if (start) touchLog = new TouchLog();
        return touchLog != null ? touchLog.take() : "ERR off";
    }

    // ------------------------------------------------------------ natives (libdyart)

    static native boolean nCreate(AssetManager assets, Host host, String siteDir, float density, String bootJson, boolean debug, int v8Workers);
    static native void nStart();
    static native void nSurface(Surface surface, Surface layers);
    /** Bit 0: more frames wanted; bit 1: something was drawn (composited). */
    static native int nFrame(double frameTimeMs);
    static native void nVsync(long vsyncId, double frameMs);
    static native double nLateWait();
    static native double nTimers();
    static native void nTouch(int type, int[] ids, float[] xs, float[] ys, int changed, double timeMs);
    static native void nFinger(int pointer, double[] samples);
    static native void nFileDone(int id, int status, String headers, byte[] body);
    static native void nImageDone(int id, android.graphics.Bitmap bitmap);
    static native void nWsEvent(int id, int type, String data);
    static native void nEvent(String name, String payload);
    static native String nEval(String code);
    /** Decoded audio: about how much comes, the parts (16-bit samples in a direct buffer), and what of it counts. */
    static native void nAudioExpect(int id, int gen, int samples);
    static native void nAudioAdd(int id, int gen, java.nio.ByteBuffer samples, int offset, int size);
    static native void nAudioPcm(int id, int gen, int first, int count, int rate, int channels);
    static native void nPause(boolean paused);
    static native int nCompositorTid();
    static native void nDestroy();
}
