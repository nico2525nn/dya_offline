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
import java.util.List;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import java.util.concurrent.Future;

import jp.dya.offline.NetPolicy;
import jp.dya.offline.StoredFiles;

/**
 * All cookies: the page's own (the player's save data) and those the online servers have set, the same in
 * both engines. While the native runtime is the engine they live in files of its own, because asking the
 * WebView's CookieManager loads the whole WebView (100 to 300 ms of every start, and 20 to 30 MB). Before a
 * page opens in the WebView they are handed over to the CookieManager, and the next native page takes them
 * from there again. Exactly one of the two holds them: cookies.json exists if and only if it is the newer one.
 */
public final class CookieStore {

    private static final String TAG = "DYART";
    private static final String URL = "https://dya.jp/d11/m.html";

    private static final ExecutorService WRITER = Executors.newSingleThreadExecutor(r -> new Thread(r, "cookies"));
    private static Future<?> lastWrite;   // guarded by the class
    private static CookieJar servers = new CookieJar();   // guarded by the class; as of the last load()

    private CookieStore() { }

    /** name -> {v: value, e: expiry in ms or 0, p: path, s: 1 for a copy of a server's}; what the native runtime saved last. */
    private static File ownFile(Context ctx) { return new File(ctx.getFilesDir(), "cookies.json"); }

    /** What the servers have set; it counts only beside cookies.json. */
    private static File serversFile(Context ctx) { return new File(ctx.getFilesDir(), "cookies_servers.txt"); }

    /** Beside the CookieManager's cookies: their expiry times, which it does not tell. */
    private static File expiryFile(Context ctx) { return new File(ctx.getFilesDir(), "rt_cookies.json"); }

    /** load() needs no WebView. */
    static boolean isOwn(Context ctx) { return ownFile(ctx).isFile(); }

    /** For a new page of the native runtime. */
    static synchronized JSONObject load(Context ctx) {
        flush();
        try {
            if (ownFile(ctx).isFile()) {
                readServers(ctx);
                return withServers(read(ownFile(ctx)));
            }
        } catch (IOException | JSONException e) {
            // written whole or not at all, so this is a damaged disk: older cookies are better than none
            Log.e(TAG, "cookies not read, taking the WebView's", e);
        }
        try {
            JSONObject jar = fromWebView(ctx);
            write(serversFile(ctx), servers.write());
            write(ownFile(ctx), jar.toString());
            return jar;
        } catch (IOException | JSONException e) {
            Log.w(TAG, "cookies not taken over: " + e.getClass().getSimpleName());
            return new JSONObject();
        }
    }

    /** A cookie that a server has set for the whole site is the page's too, from its next start on. */
    private static JSONObject withServers(JSONObject page) throws JSONException {
        for (Iterator<String> it = page.keys(); it.hasNext();) {
            if (page.getJSONObject(it.next()).has("s")) it.remove();   // as of the last start
        }
        for (CookieJar.Cookie c : servers.matching(URL, System.currentTimeMillis())) {
            if (!c.httpOnly && !page.has(c.name)) page.put(c.name, new JSONObject().put("v", c.value).put("e", c.expires).put("s", 1));
        }
        return page;
    }

    private static void readServers(Context ctx) {
        servers = new CookieJar();
        if (!serversFile(ctx).isFile()) return;
        try {
            servers = CookieJar.read(text(serversFile(ctx)), System.currentTimeMillis());
        } catch (IOException e) {
            Log.w(TAG, "the servers' cookies not read: " + e.getClass().getSimpleName());
        }
    }

    /** For the page's requests to the online servers. */
    static HttpRequest.Cookies forRequests(Context ctx) {
        return new HttpRequest.Cookies() {
            @Override public String get(String url) {
                synchronized (CookieStore.class) { return servers.header(url, System.currentTimeMillis()); }
            }
            @Override public void set(String url, List<String> setCookie) {
                synchronized (CookieStore.class) {
                    for (String line : setCookie) servers.set(url, line, System.currentTimeMillis());
                    writeLater(serversFile(ctx), servers.write());
                }
            }
        };
    }

    /** The page's whole jar after document.cookie changed. The disk is waited for in flush(), not here. */
    static void save(Context ctx, String json) { writeLater(ownFile(ctx), json); }

    private static synchronized void writeLater(File f, String text) {
        lastWrite = WRITER.submit(() -> {
            try {
                write(f, text);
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
            readServers(ctx);
            toWebView(jar);
            write(expiryFile(ctx), jar.toString());
            // last: until here the file still holds them if the process ends
            if (!ownFile(ctx).delete()) Log.w(TAG, "the cookie file stays");
        } catch (IOException | JSONException e) {
            Log.w(TAG, "cookies not handed over", e);
        }
    }

    private static String text(File f) throws IOException {
        try (FileInputStream in = new FileInputStream(f)) { return new String(StoredFiles.readAll(in), StandardCharsets.UTF_8); }
    }

    private static JSONObject read(File f) throws IOException, JSONException { return new JSONObject(text(f)); }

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
        CookieManager cm = CookieManager.getInstance();
        JSONObject page = merge(cm.getCookie(URL), meta);
        readServers(ctx);
        serversFromWebView(cm, page);
        for (CookieJar.Cookie c : servers.matching(URL, System.currentTimeMillis())) {
            if (page.has(c.name) && c.value.equals(page.getJSONObject(c.name).optString("v"))) page.remove(c.name);
        }
        return withServers(page);
    }

    /** servers: as they were handed over, which tells what the CookieManager does not: domain, path and expiry. */
    private static void serversFromWebView(CookieManager cm, JSONObject page) throws JSONException {
        CookieJar before = servers;
        long now = System.currentTimeMillis();
        servers = new CookieJar();
        for (CookieJar.Cookie c : before.all()) {
            JSONObject still = merge(cm.getCookie("https://" + c.host + c.path), new JSONObject()).optJSONObject(c.name);
            if (still != null && c.value.equals(still.optString("v"))) servers.add(c, now);
        }
        for (String host : NetPolicy.ONLINE_HOSTS) {
            String url = "https://" + host + "/";
            JSONObject theirs = merge(cm.getCookie(url), new JSONObject());
            for (CookieJar.Cookie c : servers.matching(url, now)) theirs.remove(c.name);
            for (Iterator<String> it = theirs.keys(); it.hasNext();) {
                String name = it.next();
                // the page's own stay with dya.jp: what a server's host sees as well, a server has set for the whole site
                boolean site = page.has(name) && host.endsWith("." + NetPolicy.SITE_HOST);
                servers.set(url, name + "=" + theirs.getJSONObject(name).optString("v") + "; Path=/; Secure; SameSite=None"
                        + (site ? "; Domain=" + NetPolicy.SITE_HOST : ""), now);
            }
        }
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
        long now = System.currentTimeMillis();
        for (CookieJar.Cookie c : servers.all()) cm.setCookie("https://" + c.host + "/", c.setCookie(now));
        // cookies the page removed expire; the others are written with their expiry
        Iterator<String> it = merge(cm.getCookie(URL), new JSONObject()).keys();
        while (it.hasNext()) {
            String name = it.next();
            if (!jar.has(name) || jar.getJSONObject(name).has("s")) cm.setCookie(URL, name + "=; Max-Age=0; Path=" + pathOf(null));
        }
        it = jar.keys();
        while (it.hasNext()) {
            String name = it.next();
            JSONObject c = jar.getJSONObject(name);
            if (c.has("s")) continue;
            StringBuilder sb = new StringBuilder();
            sb.append(name.isEmpty() ? "" : name + "=").append(c.optString("v"));
            sb.append("; Path=").append(pathOf(c.optString("p", null)));
            double e = c.optDouble("e", 0);
            if (e > 0) sb.append("; Max-Age=").append(Math.max(0, (long) ((e - now) / 1000)));
            cm.setCookie(URL, sb.toString());
        }
        cm.flush();
    }

    private static String pathOf(String p) {
        return p != null && p.startsWith("/") ? p : "/d11";
    }
}
