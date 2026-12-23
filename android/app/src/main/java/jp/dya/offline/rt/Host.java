// SPDX-License-Identifier: GPL-3.0-or-later
package jp.dya.offline.rt;

import android.app.AlertDialog;
import android.graphics.Bitmap;
import android.graphics.BitmapFactory;
import android.graphics.ColorSpace;
import android.util.Log;
import android.webkit.CookieManager;
import android.widget.EditText;

import java.io.File;
import java.io.FileInputStream;
import java.io.IOException;
import java.io.InputStream;
import java.net.HttpURLConnection;
import java.net.URL;
import java.nio.ByteBuffer;
import java.util.HashMap;
import java.util.List;
import java.util.Map;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import java.util.concurrent.RejectedExecutionException;

import jp.dya.offline.NetPolicy;
import jp.dya.offline.StoredFiles;

/**
 * Platform services for one page: the methods native code calls on the JS thread (looked up by name,
 * host_fns.cc). Slow work runs on worker threads and reports back on the JS thread; what it does is in
 * HttpRequest, WsClient, AudioDecoder and TextRenderer. Threads and sockets end with the page (close).
 */
public final class Host {

    private static final String TAG = "DYART";
    private final NativeRuntime rt;
    private final Boot boot;
    private final File siteDir;
    // slow servers do not hold up stored files
    private final ExecutorService network = Executors.newFixedThreadPool(3);
    private final ExecutorService files = Executors.newFixedThreadPool(2);
    private final ExecutorService decode = Executors.newFixedThreadPool(2);
    private final Map<Integer, WsClient> sockets = new HashMap<>();
    private boolean closed;   // guarded by sockets

    Host(NativeRuntime rt, Boot boot, File siteDir) {
        this.rt = rt;
        this.boot = boot;
        this.siteDir = siteDir;
    }

    /** The page is over (UI thread; the JS thread may still be busy with it). */
    void close() {
        synchronized (sockets) {
            closed = true;
            for (WsClient c : sockets.values()) c.close();
            sockets.clear();
        }
        network.shutdown();
        files.shutdown();
        decode.shutdown();
    }

    /** After close() nobody waits for the answer. */
    private static void run(ExecutorService threads, Runnable work) {
        try {
            threads.execute(work);
        } catch (RejectedExecutionException e) {
            Log.d(TAG, "the page is over");
        }
    }

    // ------------------------------------------------------------ frames, timers, memory

    void firstFrame() { rt.firstFrame(); }
    /** Loading is over: the files that went through the Java heap are garbage now. */
    void collectGarbage() { run(files, () -> Runtime.getRuntime().gc()); }

    void deliverTouches() { rt.deliverTouches(); }
    void reportWork(long nanos) { rt.reportWork(nanos); }
    void setWake(double delayMs) { rt.setWake(delayMs); }

    // ------------------------------------------------------------ files and network

    /** The title is there with everything it needs. */
    void loaded() {
        rt.postUi(() -> rt.activity.reportFullyDrawn());
        files.execute(() -> Boot.checkUserAgent(boot.ctx));
    }

    /** "width,height" in CSS px; the first call may wait for the layout. */
    String viewport() { return rt.viewport(); }

    /** The stored game file behind a URL (scripts, images: read at once by native code), or null. */
    String storedPath(String url) {
        NetPolicy.Route route = NetPolicy.decide(url).route;
        return route != null && !route.manual ? route.path : null;
    }

    /** For a request that a stored game file answers: its path and the answer's headers, "path\nheaders"; else null. */
    String storedAnswer(String url) {
        String path = storedPath(url);
        return path != null ? path + "\n" + ownHeaders(StoredFiles.mimeTypeFor(path)) : null;
    }

    /** Every other http(s) request of the page; NetPolicy says what becomes of it. Status 0 is a network error. */
    void request(int id, String method, String url, String headers, byte[] body, boolean credentials) {
        NetPolicy.Decision d = NetPolicy.decide(url);
        run(d.answer == NetPolicy.Answer.NETWORK ? network : files, () -> {
            HttpRequest.Response r;
            try {
                r = answer(d, method, url, headers, body, credentials);
            } catch (IOException | RuntimeException e) {   // Runtime: HttpURLConnection refuses a method or header
                Log.d(TAG, "http failed: " + e.getClass().getSimpleName());
                r = new HttpRequest.Response(0, "", null);
            }
            final HttpRequest.Response done = r;
            rt.post(() -> NativeRuntime.nFileDone(id, done.status, done.headers, done.body));
        });
    }

    private HttpRequest.Response answer(NetPolicy.Decision d, String method, String url, String headers, byte[] body, boolean credentials) throws IOException {
        switch (d.answer) {
            case STORED: {
                File f = StoredFiles.find(siteDir, d.route);
                if (f == null) return own(404, "text/plain", new byte[0]);
                try (InputStream in = new FileInputStream(f)) {
                    return own(200, StoredFiles.mimeTypeFor(d.route.path), StoredFiles.readAll(in));
                }
            }
            case EMPTY:
                return own(204, "text/plain", new byte[0]);
            case NETWORK:
                return new HttpRequest(boot.userAgent, Boot.acceptLanguage(), WEBVIEW_COOKIES, u -> (HttpURLConnection) u.openConnection())
                        .send(method, url, headers, body, credentials);
            default:
                throw new IOException("blocked");
        }
    }

    /** An answer from the app itself, like the WebView's interceptor gives. */
    private static HttpRequest.Response own(int status, String type, byte[] body) {
        return new HttpRequest.Response(status, ownHeaders(type), body);
    }

    private static String ownHeaders(String type) {
        return "Access-Control-Allow-Origin: " + NetPolicy.ORIGIN + "\r\nCache-Control: no-store\r\nContent-Type: " + type;
    }

    private static final HttpRequest.Cookies WEBVIEW_COOKIES = new HttpRequest.Cookies() {
        @Override public String get(String url) { return CookieManager.getInstance().getCookie(url); }
        @Override public void set(String url, List<String> setCookie) {
            for (String c : setCookie) CookieManager.getInstance().setCookie(url, c);
            CookieManager.getInstance().flush();
        }
    };

    // ------------------------------------------------------------ images

    /** Any thread: native code has decoded an image (or could not). */
    void imageReady(int id, int page) { rt.post(() -> NativeRuntime.nImageDone(id, page)); }

    /**
     * Unpremultiplied RGBA in sRGB with the platform's Skia decoders, like the browser: for native code before
     * Android 11, which has them itself since.
     */
    static Bitmap decodeRgba(byte[] data) {
        BitmapFactory.Options o = new BitmapFactory.Options();
        o.inPremultiplied = false;
        o.inPreferredConfig = Bitmap.Config.ARGB_8888;
        o.inScaled = false;
        o.inPreferredColorSpace = ColorSpace.get(ColorSpace.Named.SRGB);
        try {
            Bitmap b = BitmapFactory.decodeByteArray(data, 0, data.length, o);
            if (b == null || b.getConfig() == Bitmap.Config.ARGB_8888) return b;
            Bitmap c = b.copy(Bitmap.Config.ARGB_8888, false);
            b.recycle();
            return c;
        } catch (RuntimeException | OutOfMemoryError e) {
            Log.w(TAG, "image not decoded", e);
            return null;
        }
    }

    // ------------------------------------------------------------ text (Canvas2D fillText / measureText)

    float measureText(String text, float px, boolean bold, float letter) {
        return TextRenderer.measure(text, px, bold, letter);
    }

    Bitmap rasterText(String text, float px, boolean bold, float letter, float fx, float fy, float[] meta) {
        return TextRenderer.rasterize(text, px, bold, letter, fx, fy, meta);
    }

    // ------------------------------------------------------------ audio

    /** gen: the page the decode belongs to; native code drops results for an older one. */
    void decodeAudio(int id, int gen, byte[] data) {
        run(decode, () -> {
            boolean ok = false;
            try {
                BootTrace.mark("decode audio");
                AudioDecoder.Pcm pcm = AudioDecoder.decode(data, new AudioDecoder.Sink() {
                    @Override public void expect(int samples) { NativeRuntime.nAudioExpect(id, gen, samples); }
                    @Override public void add(ByteBuffer out, int offset, int size) { NativeRuntime.nAudioAdd(id, gen, out, offset, size); }
                });
                BootTrace.mark("decoded audio");
                NativeRuntime.nAudioPcm(id, gen, pcm.first, pcm.count, pcm.rate, pcm.channels);
                ok = true;
            } catch (IOException | RuntimeException | OutOfMemoryError e) {   // a sound less, not the end of the app
                Log.w(TAG, "audio not decoded", e);
            }
            final String result = id + "," + (ok ? "1" : "0");
            rt.post(() -> NativeRuntime.nEvent("audio", result));
        });
    }

    // ------------------------------------------------------------ WebSocket

    void wsOpen(int id, String url) {
        WsClient c = new WsClient(id, url, boot.userAgent, Boot.acceptLanguage(), (sid, type, data) -> rt.post(() -> {
            if (type == WsClient.CLOSE) synchronized (sockets) { sockets.remove(sid); }
            NativeRuntime.nWsEvent(sid, type, data);
        }));
        synchronized (sockets) {
            if (closed) return;
            sockets.put(id, c);
        }
        c.connect();
    }

    private WsClient socket(int id) {
        synchronized (sockets) { return sockets.get(id); }
    }

    void wsSend(int id, String data) {
        WsClient c = socket(id);
        if (c != null) c.send(data);
    }

    void wsClose(int id) {
        WsClient c = socket(id);
        if (c != null) c.closeGracefully();
    }

    // ------------------------------------------------------------ cookies, navigation, dialogs

    void saveCookies(String json) { boot.saveCookies(json); }

    void navigate(String url) {
        rt.postUi(() -> rt.shell.onNavigate(url));
    }

    /** alert (0), confirm (1), prompt (2): blocks the JS thread like the WebView does. Null: cancelled. */
    String dialog(int kind, String message, String def) {
        final NativeRuntime r = rt;
        if (r.closing) return null;
        final String[] result = {null};
        final CountDownLatch done = new CountDownLatch(1);
        r.dialogWait = done;
        if (r.closing) { r.dialogWait = null; return null; }   // destroy() started meanwhile
        r.postUi(() -> {
            if (r.closing || r.activity.isFinishing() || r.activity.isDestroyed()) { done.countDown(); return; }
            AlertDialog.Builder b = new AlertDialog.Builder(r.activity).setMessage(message).setCancelable(false);
            final EditText input = kind == 2 ? new EditText(r.activity) : null;
            if (input != null) { input.setText(def != null ? def : ""); input.setSingleLine(false); b.setView(input); }
            b.setPositiveButton("OK", (d, w) -> { result[0] = input != null ? input.getText().toString() : ""; r.dialog = null; done.countDown(); });
            if (kind != 0) b.setNegativeButton("キャンセル", (d, w) -> { r.dialog = null; done.countDown(); });
            r.dialog = b.show();
        });
        NativeRuntime.await(done, 0);
        r.dialogWait = null;
        return r.closing ? null : result[0];
    }
}
