// SPDX-License-Identifier: GPL-3.0-or-later
package jp.dya.offline.rt;

import android.content.Context;
import android.content.SharedPreferences;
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

import jp.dya.offline.StoredFiles;

/**
 * The page's cookies: the game's save data, the same in both engines. The native engine keeps them in a file
 * and leaves the WebView alone (its CookieManager loads all of it); they change hands when the engine does:
 * giveToWebView before a page opens there, and load takes them back. The file also has the expiry times,
 * which the CookieManager does not tell.
 */
public final class CookieJar {

    private static final String TAG = "DYART";
    private static final String COOKIE_URL = "https://dya.jp/d11/m.html";
    /** Who has the current cookies: "file", or the CookieManager (anything else, also before 1.0.3). */
    private static final String OWNER = "cookiesIn";

    private final Context ctx;
    private final File file;

    CookieJar(Context ctx) {
        this.ctx = ctx.getApplicationContext();
        file = new File(ctx.getFilesDir(), "rt_cookies.json");
    }

    private static SharedPreferences facts(Context ctx) {
        return ctx.getSharedPreferences("webview_facts", Context.MODE_PRIVATE);
    }

    /** The CookieManager may have newer cookies than the file. */
    public static void webViewChanged(Context ctx) {
        facts(ctx).edit().remove(OWNER).commit();
    }

    /** Before a page runs in the WebView: it finds the cookies the native engine saved. */
    public static void giveToWebView(Context ctx) {
        if (!"file".equals(facts(ctx).getString(OWNER, null))) return;
        CookieJar jar = new CookieJar(ctx);
        try {
            jar.writeManager(jar.read());
        } catch (IOException | JSONException e) {
            // the CookieManager keeps what it had: older save data, but not none
            Log.w(TAG, "cookies not handed to the WebView: " + e.getClass().getSimpleName());
        }
        webViewChanged(ctx);
    }

    private JSONObject read() throws IOException, JSONException {
        try (FileInputStream in = new FileInputStream(file)) {
            return new JSONObject(new String(StoredFiles.readAll(in), StandardCharsets.UTF_8));
        }
    }

    private void write(JSONObject jar) throws IOException {
        File tmp = new File(file.getPath() + ".tmp");
        try (FileOutputStream out = new FileOutputStream(tmp)) { out.write(jar.toString().getBytes(StandardCharsets.UTF_8)); }
        if (!tmp.renameTo(file)) throw new IOException("rename");
    }

    /** name -> {v: value, e: expiry in ms or 0, p: path (optional)} */
    JSONObject load() throws JSONException {
        JSONObject meta = new JSONObject();
        boolean ours = "file".equals(facts(ctx).getString(OWNER, null));
        if (file.isFile()) {
            try {
                meta = read();
                if (ours) return meta;
            } catch (IOException | JSONException e) {
                Log.w(TAG, "cookie file not read: " + e.getClass().getSimpleName());
            }
        }
        JSONObject jar = readManager(meta);
        try {
            write(jar);
            facts(ctx).edit().putString(OWNER, "file").commit();
        } catch (IOException e) {
            Log.w(TAG, "cookies stay in the WebView: " + e.getMessage());
        }
        return jar;
    }

    /** Called with the prelude's whole jar after document.cookie changed. */
    void save(String json) {
        try {
            JSONObject jar = new JSONObject(json);
            try {
                write(jar);
                if (!"file".equals(facts(ctx).getString(OWNER, null))) facts(ctx).edit().putString(OWNER, "file").commit();
            } catch (IOException e) {   // no room for a file: as well as possible
                Log.w(TAG, "cookie file not saved: " + e.getMessage());
                writeManager(jar);
                webViewChanged(ctx);
            }
        } catch (JSONException e) {
            Log.w(TAG, "cookies not saved: " + e.getClass().getSimpleName());
        }
    }

    // ------------------------------------------------------------ the WebView's CookieManager

    /** With expiry times from meta where the values still match. */
    private static JSONObject readManager(JSONObject meta) throws JSONException {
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

    private static void writeManager(JSONObject jar) throws JSONException {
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
    }

    private static String pathOf(String p) {
        return p != null && p.startsWith("/") ? p : "/d11";
    }
}
