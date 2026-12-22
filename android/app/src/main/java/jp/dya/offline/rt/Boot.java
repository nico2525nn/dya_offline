// SPDX-License-Identifier: GPL-3.0-or-later
package jp.dya.offline.rt;

import android.content.Context;
import android.os.Build;
import android.util.Log;
import android.webkit.CookieManager;
import android.webkit.WebSettings;

import org.json.JSONArray;
import org.json.JSONException;
import org.json.JSONObject;

import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.util.Iterator;
import java.util.Locale;

import jp.dya.offline.NetPolicy;
import jp.dya.offline.StoredFiles;

/**
 * What the page sees of the device (viewport, user agent, language, network) and the cookie jar.
 * The cookies live in the WebView's CookieManager, as in the WebView build, so save data is the
 * same in both engines; a side file keeps the expiry times the CookieManager does not expose.
 */
public final class Boot {

    private static final String TAG = "DYART";
    private static final String COOKIE_URL = "https://dya.jp/d11/m.html";
    static String userAgent = "";
    private static File cookieFile;

    private Boot() { }

    static String acceptLanguage() {
        Locale l = Locale.getDefault();
        String tag = l.toLanguageTag();
        return l.getLanguage().equals(tag) ? tag : tag + "," + l.getLanguage() + ";q=0.9";
    }

    private static JSONObject diag;

    /** Debuggable builds: measurement switches for the next start (am start --es dyart_diag '{...}'). */
    public static void setDiag(String json) {
        try {
            diag = new JSONObject(json);
        } catch (JSONException e) {
            // measuring with switches that were not applied gives wrong numbers: say so
            Log.e(TAG, "dyart_diag is not a JSON object, ignored: " + e.getMessage());
            diag = null;
        }
    }

    /** V8's worker threads (the "v8workers" switch); 0: V8 decides. */
    static int v8Workers() {
        return diag != null ? diag.optInt("v8workers", 0) : 0;
    }

    /**
     * The boot JSON for the prelude. widthPx/heightPx: the view size in device pixels. url: the
     * m.html URL to open (with its query and fragment); null for the plain page.
     */
    public static String build(Context ctx, int widthPx, int heightPx, boolean online, boolean debug, String url) {
        float density = ctx.getResources().getDisplayMetrics().density;
        userAgent = WebSettings.getDefaultUserAgent(ctx);
        cookieFile = new File(ctx.getFilesDir(), "rt_cookies.json");
        JSONObject o = new JSONObject();
        try {
            o.put("dpr", (double) density);
            // The WebView's layout viewport in CSS px (width=device-width): floor(px / dpr)
            o.put("width", (int) Math.floor(widthPx / density + 1e-4));
            o.put("height", (int) Math.floor(heightPx / density + 1e-4));
            o.put("userAgent", userAgent);
            o.put("language", Locale.getDefault().toLanguageTag());
            o.put("online", online);
            o.put("debug", debug);
            if (url != null) o.put("url", url);
            if (debug && diag != null) o.put("diag", diag);
            o.put("onlineHosts", new JSONArray(NetPolicy.ONLINE_HOSTS));
            o.put("socketHost", NetPolicy.SOCKET_HOST);
            o.put("cpus", Runtime.getRuntime().availableProcessors());
            o.put("platform", Build.SUPPORTED_ABIS.length > 0 && Build.SUPPORTED_ABIS[0].startsWith("x86") ? "Linux x86_64" : "Linux armv8l");
            o.put("cookies", loadCookies().toString());
        } catch (JSONException e) {
            throw new IllegalStateException(e);
        }
        return o.toString();
    }

    /** Cookies from the CookieManager, with expiry times from the side file when they still match. */
    private static JSONObject loadCookies() throws JSONException {
        JSONObject meta = new JSONObject();
        if (cookieFile.isFile()) {
            try (FileInputStream in = new FileInputStream(cookieFile)) {
                meta = new JSONObject(new String(StoredFiles.readAll(in), StandardCharsets.UTF_8));
            } catch (IOException | JSONException e) {
                // the values are in the CookieManager; only the expiry times shown to the page are lost
                Log.w(TAG, "cookie expiry times not read: " + e.getClass().getSimpleName());
            }
        }
        JSONObject out = new JSONObject();
        String jar = CookieManager.getInstance().getCookie(COOKIE_URL);
        if (jar == null) return out;
        for (String part : jar.split(";")) {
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

    /** Called with the prelude's whole jar after document.cookie changed. */
    static void saveCookies(String json) {
        try {
            JSONObject jar = new JSONObject(json);
            CookieManager cm = CookieManager.getInstance();
            JSONObject old = new JSONObject();
            String current = cm.getCookie(COOKIE_URL);
            if (current != null) {
                for (String part : current.split(";")) {
                    String kv = part.trim();
                    int i = kv.indexOf('=');
                    if (!kv.isEmpty()) old.put(i < 0 ? "" : kv.substring(0, i), true);
                }
            }
            // removed cookies expire; others are written with their expiry
            Iterator<String> it = old.keys();
            while (it.hasNext()) {
                String name = it.next();
                if (!jar.has(name)) cm.setCookie(COOKIE_URL, name + "=; Max-Age=0; Path=" + pathOf(null));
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
                cm.setCookie(COOKIE_URL, sb.toString());
            }
            cm.flush();
            File tmp = new File(cookieFile.getPath() + ".tmp");
            try (FileOutputStream out = new FileOutputStream(tmp)) { out.write(json.getBytes(StandardCharsets.UTF_8)); }
            if (!tmp.renameTo(cookieFile)) Log.w(TAG, "cookie file not saved");
        } catch (JSONException | IOException e) {
            Log.w(TAG, "cookies not saved: " + e.getClass().getSimpleName());
        }
    }

    private static String pathOf(String p) {
        return p != null && p.startsWith("/") ? p : "/d11";
    }
}
