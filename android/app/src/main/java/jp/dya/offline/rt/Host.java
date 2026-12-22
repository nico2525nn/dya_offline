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
import java.util.HashMap;
import java.util.List;
import java.util.Map;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;

import jp.dya.offline.NetPolicy;
import jp.dya.offline.StoredFiles;

/**
 * Platform services for libdyart: the static methods native code calls on the JS thread (looked up by
 * name, host_fns.cc). Slow work runs on worker threads and reports back on the JS thread; what it
 * does is in HttpRequest, WsClient, AudioDecoder and TextRenderer.
 */
public final class Host {

    private static final String TAG = "DYART";
    private static volatile NativeRuntime rt;
    private static final ExecutorService io = Executors.newFixedThreadPool(3);
    private static final ExecutorService decode = Executors.newFixedThreadPool(2);
    private static final Map<Integer, WsClient> sockets = new HashMap<>();

    private Host() { }

    static void attach(NativeRuntime r) { rt = r; }
    static void detach(NativeRuntime r) {
        if (rt == r) rt = null;
        synchronized (sockets) {
            for (WsClient c : sockets.values()) c.close();
            sockets.clear();
        }
    }

    // ------------------------------------------------------------ frames, timers

    static void requestFrame() { NativeRuntime r = rt; if (r != null) r.requestFrame(); }
    static void setWake(double delayMs) { NativeRuntime r = rt; if (r != null) r.setWake(delayMs); }

    // ------------------------------------------------------------ files and network

    /** XHR to a stored game file: 200 with the bytes, or 404 (like the WebView's interceptor). */
    static void readFileAsync(int id, String rel) {
        final NativeRuntime r = rt;
        if (r == null) return;
        io.execute(() -> {
            byte[] body = readGameFile(r, rel);
            String headers = "Access-Control-Allow-Origin: " + NetPolicy.ORIGIN + "\r\nCache-Control: no-store\r\nContent-Type: " + StoredFiles.mimeTypeFor(rel);
            r.post(() -> NativeRuntime.nFileDone(id, body != null ? 200 : 404, headers, body != null ? body : new byte[0]));
        });
    }

    private static byte[] readGameFile(NativeRuntime r, String rel) {
        File f = StoredFiles.resolveInside(new File(r.siteDir, "game"), rel);
        if (f == null || !f.isFile()) return null;
        try (InputStream in = new FileInputStream(f)) {
            return StoredFiles.readAll(in);
        } catch (IOException e) {
            Log.w(TAG, "cannot read a stored file: " + e.getClass().getSimpleName());
            return null;
        }
    }

    /** XHR to the online hosts (NetPolicy); status 0 is a network error. */
    static void http(int id, String method, String url, String headers, byte[] body, boolean credentials) {
        final NativeRuntime r = rt;
        if (r == null) return;
        HttpRequest request = new HttpRequest(Boot.userAgent, Boot.acceptLanguage(), WEBVIEW_COOKIES, u -> (HttpURLConnection) u.openConnection());
        io.execute(() -> {
            HttpRequest.Response done;
            try {
                done = request.send(method, url, headers, body, credentials);
            } catch (IOException | RuntimeException e) {   // Runtime: HttpURLConnection refuses a method or header
                Log.d(TAG, "http failed: " + e.getClass().getSimpleName());
                done = new HttpRequest.Response(0, "", null);
            }
            final HttpRequest.Response d = done;
            r.post(() -> NativeRuntime.nFileDone(id, d.status, d.headers, d.body));
        });
    }

    private static final HttpRequest.Cookies WEBVIEW_COOKIES = new HttpRequest.Cookies() {
        @Override public String get(String url) { return CookieManager.getInstance().getCookie(url); }
        @Override public void set(String url, List<String> setCookie) {
            for (String c : setCookie) CookieManager.getInstance().setCookie(url, c);
            CookieManager.getInstance().flush();
        }
    };

    // ------------------------------------------------------------ images

    /** Decodes with the platform's Skia decoders, unpremultiplied RGBA in sRGB (like the browser). */
    static void decodeImage(int id, byte[] data) {
        final NativeRuntime r = rt;
        if (r == null) return;
        decode.execute(() -> {
            Bitmap b = data != null ? decodeRgba(data) : null;
            r.post(() -> {
                NativeRuntime.nImageDone(id, b);   // null: the image is broken
                if (b != null) b.recycle();
            });
        });
    }

    private static Bitmap decodeRgba(byte[] data) {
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

    static float measureText(String text, float px, boolean bold, float letter) {
        return TextRenderer.measure(text, px, bold, letter);
    }

    static Bitmap rasterText(String text, float px, boolean bold, float letter, float fx, float fy, float[] meta) {
        return TextRenderer.rasterize(text, px, bold, letter, fx, fy, meta);
    }

    // ------------------------------------------------------------ audio

    /** gen: the page the decode belongs to; native code drops results for an older one. */
    static void decodeAudio(int id, int gen, byte[] data) {
        final NativeRuntime r = rt;
        if (r == null) return;
        decode.execute(() -> {
            boolean ok = false;
            try {
                AudioDecoder.Pcm pcm = AudioDecoder.decode(data);
                NativeRuntime.nAudioPcm(id, gen, pcm.samples, pcm.rate, pcm.channels);
                ok = true;
            } catch (IOException | RuntimeException | OutOfMemoryError e) {   // a sound less, not the end of the app
                Log.w(TAG, "audio not decoded", e);
            }
            final String result = id + "," + (ok ? "1" : "0");
            r.post(() -> NativeRuntime.nEvent("audio", result));
        });
    }

    // ------------------------------------------------------------ WebSocket

    static void wsOpen(int id, String url) {
        final NativeRuntime r = rt;
        if (r == null) return;
        WsClient c = new WsClient(id, url, Boot.userAgent, Boot.acceptLanguage(), (sid, type, data) -> r.post(() -> {
            if (type == WsClient.CLOSE) synchronized (sockets) { sockets.remove(sid); }
            NativeRuntime.nWsEvent(sid, type, data);
        }));
        synchronized (sockets) { sockets.put(id, c); }
        c.connect();
    }

    private static WsClient socket(int id) {
        synchronized (sockets) { return sockets.get(id); }
    }

    static void wsSend(int id, String data) {
        WsClient c = socket(id);
        if (c != null) c.send(data);
    }

    static void wsClose(int id) {
        WsClient c = socket(id);
        if (c != null) c.closeGracefully();
    }

    // ------------------------------------------------------------ cookies, navigation, dialogs

    static void saveCookies(String json) { Boot.saveCookies(json); }

    static void navigate(String url) {
        final NativeRuntime r = rt;
        if (r != null) r.postUi(() -> r.shell.onNavigate(url));
    }

    /** alert (0), confirm (1), prompt (2): blocks the JS thread like the WebView does. Null: cancelled. */
    static String dialog(int kind, String message, String def) {
        final NativeRuntime r = rt;
        if (r == null || r.closing) return null;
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
