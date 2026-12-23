// SPDX-License-Identifier: GPL-3.0-or-later
package jp.dya.offline.rt;

import android.app.Activity;
import android.content.Context;
import android.content.res.AssetManager;
import android.os.Build;
import android.hardware.display.DisplayManager;
import android.os.Handler;
import android.os.HandlerThread;
import android.os.Looper;
import android.os.Process;
import android.os.SystemClock;
import android.util.Log;
import android.view.Choreographer;
import android.view.InputDevice;
import android.view.MotionEvent;
import android.view.Display;
import android.view.Surface;
import android.view.SurfaceHolder;
import android.view.SurfaceView;

import java.io.File;
import java.util.ArrayList;
import java.util.concurrent.CompletableFuture;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.locks.LockSupport;

/**
 * The native runtime: runs the stored game's JavaScript on V8 (libdyart) and draws its WebGL and
 * 2D canvases with GLES into one SurfaceView. All JavaScript runs on one thread ("dya-js"), which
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
    }

    private final Context app;
    // attach() sets these (UI thread): a page starts before there is a window for it
    Activity activity;
    Shell shell;
    public SurfaceView view;
    private final ArrayList<Runnable> untilAttached = new ArrayList<>();
    private boolean failed;   // UI thread: the start failed before attach()
    final String siteDir;
    /** The viewport in CSS px, "width,height"; the JS thread waits for it when the page first asks. */
    private final CompletableFuture<String> viewport = new CompletableFuture<>();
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

    public static synchronized boolean load() {
        if (!loaded) {
            try {
                System.loadLibrary("dyart");   // and what it needs: a prebuilt V8 is a library of its own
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

    /** Any thread. start() can follow at once, attach() when there is an Activity. */
    public NativeRuntime(Context context, String siteDir) {
        this.app = context.getApplicationContext();
        this.siteDir = siteDir;
        this.density = context.getResources().getDisplayMetrics().density;
        this.thread = new HandlerThread("dya-js", Process.THREAD_PRIORITY_DISPLAY);
        thread.start();
        this.js = new Handler(thread.getLooper());
    }

    /** Gives the page its window (UI thread); layout() must follow, the page waits for it. */
    public void attach(Activity activity, Shell shell) {
        this.activity = activity;
        this.shell = shell;
        for (Runnable r : untilAttached) ui.post(r);
        untilAttached.clear();
        if (failed) ui.post(shell::onRuntimeFailed);
        js.post(() -> {
            if (destroyed) return;
            int comp = nCompositorTid();
            hints = FrameHints.start(activity, comp > 0 ? new int[] {Process.myTid(), comp} : new int[] {Process.myTid()});
        });
        view = new SurfaceView(activity);
        view.getHolder().addCallback(new SurfaceHolder.Callback() {
            @Override public void surfaceCreated(SurfaceHolder h) { }
            @Override public void surfaceChanged(SurfaceHolder h, int format, int w, int hgt) {
                final Surface s = h.getSurface();
                js.post(() -> { if (!destroyed) nSurface(s); });
                // the viewport follows the view (split screen, folding): a resize event like the WebView's
                int cw = (int) Math.floor(w / density + 1e-4), ch = (int) Math.floor(hgt / density + 1e-4);
                if (viewport.isDone() && (cw != viewW || ch != viewH)) { viewW = cw; viewH = ch; event("resize", cw + "," + ch); }
            }
            @Override public void surfaceDestroyed(SurfaceHolder h) {
                // Detach before the surface goes away. Nothing to wait for when the JS thread has
                // ended, and it cannot answer while it is blocked in a dialog (which needs this
                // thread); otherwise wait briefly.
                final CountDownLatch done = new CountDownLatch(1);
                if (!js.postAtFrontOfQueue(() -> { if (!destroyed) nSurface(null); done.countDown(); })) return;
                if (closing || dialogWait != null) return;
                await(done, 1);
            }
        });
        view.setOnTouchListener((v, e) -> { onTouch(e); return true; });
    }

    public float density() { return density; }

    /** The view's size in device pixels (UI thread), as the WebView makes its layout viewport of it. */
    public void layout(int widthPx, int heightPx) {
        if (viewport.isDone()) return;
        viewW = (int) Math.floor(widthPx / density + 1e-4);
        viewH = (int) Math.floor(heightPx / density + 1e-4);
        viewport.complete(viewW + "," + viewH);
    }

    /** JS thread: blocks until the view has been laid out. */
    String viewport() {
        if (!viewport.isDone()) BootTrace.mark("waiting for the layout");
        return viewport.join();
    }

    /** From start(); null: it ends without one. */
    private final CompletableFuture<Host> page = new CompletableFuture<>();
    private String bootJson;   // set before page is complete

    /**
     * Begins with everything that can be made before the page is known, then waits for start() or destroy().
     * One task, so that whatever else is posted to the JS thread finds the page there.
     */
    public void prepare(boolean debug, int v8Workers) {
        js.post(() -> {
            choreographer = Choreographer.getInstance();
            boolean ok = !closing && load()
                    && nPrepare(app.getAssets(), siteDir, new File(app.getCodeCacheDir(), "start").getPath(), density, displayHz(), debug, v8Workers);
            Host h = page.join();
            if (h == null) {   // destroy() came first
                destroyed = true;
                if (ok) nDestroy();
            } else if (!ok || !nCreate(h, bootJson)) {
                Log.e(TAG, "runtime failed to start");
                destroyed = true;
                ui.post(() -> {
                    failed = true;
                    if (shell != null) shell.onRuntimeFailed();
                });
            } else {
                nStart();
            }
        });
    }

    private float displayHz() {
        Display d = app.getSystemService(DisplayManager.class).getDisplay(Display.DEFAULT_DISPLAY);
        return d != null ? d.getRefreshRate() : 0;
    }

    /** Starts the page, after prepare(); any thread. */
    public void start(Boot boot) {
        Host h = new Host(this, boot, new File(siteDir));
        bootJson = boot.json;
        if (!page.complete(h)) h.close();
    }

    /** Any thread: nobody will start() this one, and no more is made of it than has been. destroy() must follow. */
    public void abandon() {
        closing = true;
        page.complete(null);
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
        abandon();
        viewport.complete("1,1");   // a page still waiting for it ends
        CountDownLatch w = dialogWait;
        if (w != null) w.countDown();
        if (dialog != null) {
            try { dialog.dismiss(); } catch (IllegalArgumentException e) { Log.d(TAG, "the dialog's window is already gone"); }
            dialog = null;
        }
        final CountDownLatch done = new CountDownLatch(1);
        js.post(() -> {
            if (!destroyed) {
                destroyed = true;
                nEvent("unload", "");   // errors of the page stay in the page
                if (hints != null) hints.close();
                js.removeCallbacks(timerTask);
                nDestroy();
            }
            done.countDown();
        });
        if (!await(done, 3)) Log.w(TAG, "the JS thread is still busy; it ends the page when it gets to it");
        Host h = page.join();
        if (h != null) h.close();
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

    /** Runs r on the UI thread, when there is an Activity to run it for. */
    void postUi(Runnable r) {
        ui.post(() -> { if (activity != null) r.run(); else untilAttached.add(r); });
    }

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

    private void onTouch(MotionEvent e) {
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

    static native boolean nPrepare(AssetManager assets, String siteDir, String keepDir, float density, float hz, boolean debug, int v8Workers);
    static native boolean nCreate(Host host, String bootJson);
    static native void nStart();
    static native void nSurface(Surface surface);
    /** Bit 0: more frames wanted; bit 1: something was drawn (composited). */
    static native int nFrame(double frameTimeMs);
    static native void nVsync(long vsyncId, double frameMs);
    static native double nLateWait();
    static native double nTimers();
    static native void nTouch(int type, int[] ids, float[] xs, float[] ys, int changed, double timeMs);
    static native void nFinger(int pointer, double[] samples);
    static native void nFileDone(int id, int status, String headers, byte[] body);
    static native void nImageDone(int id, int page);
    static native void nWsEvent(int id, int type, String data);
    static native void nEvent(String name, String payload);
    static native String nEval(String code);
    static native void nAudioPcm(int id, int gen, short[] pcm, int rate, int channels);
    static native void nPause(boolean paused);
    static native int nCompositorTid();
    static native void nDestroy();
}
