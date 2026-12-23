// SPDX-License-Identifier: GPL-3.0-or-later
package jp.dya.offline.rt;

import android.content.Context;
import android.util.Log;
import android.webkit.CookieManager;

import org.json.JSONException;
import org.json.JSONObject;

import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.util.Iterator;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import java.util.concurrent.Future;

import jp.dya.offline.StoredFiles;

/**
 * The page's cookies: the player's save data, the same in both engines. While the native runtime is the
 * engine they live in a file of its own, because asking the WebView's CookieManager loads the whole
 * WebView (100 to 300 ms of every start, and its memory). Before a page opens in the WebView they are
 * handed over to the CookieManager, and the next native page takes them from there again. Exactly one
 * of the two holds them: the file exists if and only if it is the newer one.
 */
public final class CookieStore {

    private static final String TAG = "DYART";
    private static final String URL = "https://dya.jp/d11/m.html";

    private static final ExecutorService WRITER = Executors.newSingleThreadExecutor(r -> new Thread(r, "cookies"));
    private static Future<?> lastWrite;   // guarded by the class

    private CookieStore() { }

    /** name -> {v: value, e: expiry in ms or 0, p: path}; what the native runtime saved last. */
    private static File ownFile(Context ctx) { return new File(ctx.getFilesDir(), "cookies.json"); }

    /** Beside the CookieManager's cookies: their expiry times, which it does not tell. */
    private static File expiryFile(Context ctx) { return new File(ctx.getFilesDir(), "rt_cookies.json"); }

    /** load() needs no WebView. */
    static boolean isOwn(Context ctx) { return ownFile(ctx).isFile(); }

    /** For a new page of the native runtime. */
    static synchronized JSONObject load(Context ctx) {
        flush();
        try {
            if (ownFile(ctx).isFile()) return read(ownFile(ctx));
        } catch (IOException | JSONException e) {
            // written whole or not at all, so this is a damaged disk: older cookies are better than none
            Log.e(TAG, "cookies not read, taking the WebView's", e);
        }
        try {
            JSONObject jar = fromWebView(ctx);
            write(ownFile(ctx), jar.toString());
            return jar;
        } catch (IOException | JSONException e) {
            Log.w(TAG, "cookies not taken over: " + e.getClass().getSimpleName());
            return new JSONObject();
        }
    }

    /** The page's whole jar after document.cookie changed. The disk is waited for in flush(), not here. */
    static synchronized void save(Context ctx, String json) {
        lastWrite = WRITER.submit(() -> {
            try {
                write(ownFile(ctx), json);
            } catch (IOException e) {
                Log.w(TAG, "cookies not saved", e);
            }
        });
    }

    /** Waits until everything saved is on the disk: the process may be killed once the app is paused. */
    public static synchronized void flush() {
        if (lastWrite == null) return;
        try {
            lastWrite.get();
            lastWrite = null;
        } catch (InterruptedException e) {
            Thread.currentThread().interrupt();
        } catch (java.util.concurrent.ExecutionException e) {
            Log.e(TAG, "cookies not saved", e);
            lastWrite = null;
        }
    }

    /** UI thread, no native page running: a page is about to open in the WebView. */
    public static synchronized void handOver(Context ctx) {
        flush();
        if (!ownFile(ctx).isFile()) return;   // the WebView has them already
        try {
            JSONObject jar = read(ownFile(ctx));
            toWebView(jar);
            write(expiryFile(ctx), jar.toString());
            // last: until here the file still holds them if the process ends
            if (!ownFile(ctx).delete()) Log.w(TAG, "the cookie file stays");
        } catch (IOException | JSONException e) {
            Log.w(TAG, "cookies not handed over", e);
        }
    }

    private static JSONObject read(File f) throws IOException, JSONException {
        try (FileInputStream in = new FileInputStream(f)) {
            return new JSONObject(new String(StoredFiles.readAll(in), StandardCharsets.UTF_8));
        }
    }

    /** All of it or none, also when the power goes. */
    private static void write(File f, String text) throws IOException {
        File tmp = new File(f.getPath() + ".tmp");
        try (FileOutputStream out = new FileOutputStream(tmp)) {
            out.write(text.getBytes(StandardCharsets.UTF_8));
            out.getFD().sync();
        }
        if (!tmp.renameTo(f)) throw new IOException("cannot replace " + f.getName());
    }

    /** The CookieManager's cookies, with the expiry times that still belong to their values. */
    private static JSONObject fromWebView(Context ctx) throws JSONException {
        JSONObject meta = new JSONObject();
        if (expiryFile(ctx).isFile()) {
            try {
                meta = read(expiryFile(ctx));
            } catch (IOException | JSONException e) {
                Log.w(TAG, "cookie expiry times not read: " + e.getClass().getSimpleName());
            }
        }
        return merge(CookieManager.getInstance().getCookie(URL), meta);
    }

    /** cookies: "name=value; ..." or null. */
    static JSONObject merge(String cookies, JSONObject meta) throws JSONException {
        JSONObject out = new JSONObject();
        if (cookies == null) return out;
        for (String part : cookies.split(";")) {
            String kv = part.trim();
            if (kv.isEmpty()) continue;
            int i = kv.indexOf('=');
            String name = i < 0 ? "" : kv.substring(0, i), value = i < 0 ? kv : kv.substring(i + 1);
            JSONObject c = new JSONObject();
            c.put("v", value);
            JSONObject m = meta.optJSONObject(name);
            c.put("e", m != null && value.equals(m.optString("v")) ? m.optDouble("e", 0) : 0);
            if (m != null && m.has("p")) c.put("p", m.optString("p"));
            out.put(name, c);
        }
        return out;
    }

    private static void toWebView(JSONObject jar) throws JSONException {
        CookieManager cm = CookieManager.getInstance();
        // cookies the page removed expire; the others are written with their expiry
        Iterator<String> it = merge(cm.getCookie(URL), new JSONObject()).keys();
        while (it.hasNext()) {
            String name = it.next();
            if (!jar.has(name)) cm.setCookie(URL, name + "=; Max-Age=0; Path=" + pathOf(null));
        }
        it = jar.keys();
        while (it.hasNext()) {
            String name = it.next();
            JSONObject c = jar.getJSONObject(name);
            StringBuilder sb = new StringBuilder();
            sb.append(name.isEmpty() ? "" : name + "=").append(c.optString("v"));
            sb.append("; Path=").append(pathOf(c.optString("p", null)));
            double e = c.optDouble("e", 0);
            if (e > 0) sb.append("; Max-Age=").append(Math.max(0, (long) ((e - System.currentTimeMillis()) / 1000)));
            cm.setCookie(URL, sb.toString());
        }
        cm.flush();
    }

    private static String pathOf(String p) {
        return p != null && p.startsWith("/") ? p : "/d11";
    }
}
