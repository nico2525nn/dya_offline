// SPDX-License-Identifier: GPL-3.0-or-later
package jp.dya.offline.rt;

import android.content.Context;
import android.content.SharedPreferences;
import android.content.pm.PackageInfo;
import android.os.Build;
import android.util.Log;
import android.webkit.WebView;
import android.webkit.WebSettings;

import org.json.JSONException;
import org.json.JSONObject;

import java.util.Locale;

/**
 * What the page sees of the device (user agent, language, network, cookies). The viewport comes later, when
 * the view has been laid out (NativeRuntime.layout).
 */
public final class Boot {

    private static final String TAG = "DYART";

    final String userAgent;
    /** For the prelude. */
    final String json;
    /** V8's worker threads (the "v8workers" switch); 0: V8 decides. */
    public final int v8Workers;
    final Context ctx;

    static String acceptLanguage() {
        Locale l = Locale.getDefault();
        String tag = l.toLanguageTag();
        return l.getLanguage().equals(tag) ? tag : tag + "," + l.getLanguage() + ";q=0.9";
    }

    /**
     * url: the m.html URL to open (with its query and fragment); null for the plain page. diagJson: measurement switches (am start --es dyart_diag '{...}',
     * debuggable builds), or null.
     */
    public Boot(Context ctx, boolean online, boolean debug, String url, String diagJson) {
        float density = ctx.getResources().getDisplayMetrics().density;
        this.ctx = ctx.getApplicationContext() != null ? ctx.getApplicationContext() : ctx;
        userAgent = userAgent(ctx);
        JSONObject diag = debug && diagJson != null ? switches(diagJson) : null;
        v8Workers = diag != null ? diag.optInt("v8workers", 0) : 0;
        JSONObject o = new JSONObject();
        try {
            o.put("dpr", (double) density);
            o.put("userAgent", userAgent);
            o.put("language", Locale.getDefault().toLanguageTag());
            o.put("online", online);
            o.put("debug", debug);
            if (url != null) o.put("url", url);
            if (diag != null) o.put("diag", diag);
            o.put("cpus", Runtime.getRuntime().availableProcessors());
            o.put("platform", Build.SUPPORTED_ABIS.length > 0 && Build.SUPPORTED_ABIS[0].startsWith("x86") ? "Linux x86_64" : "Linux armv8l");
            o.put("cookies", CookieStore.load(ctx).toString());
        } catch (JSONException e) {
            throw new IllegalStateException(e);
        }
        json = o.toString();
    }

    /**
     * The WebView's user agent, which the page must see in both engines. Asking for it loads the WebView, so
     * the answer is kept; checkUserAgent() drops it when the WebView or the system has changed.
     */
    private static String userAgent(Context ctx) {
        SharedPreferences prefs = prefs(ctx);
        String ua = prefs.getString("userAgent", null);
        if (ua != null) return ua;
        ua = WebSettings.getDefaultUserAgent(ctx);
        prefs.edit().putString("userAgentOf", webViewKey()).putString("userAgent", ua).apply();
        return ua;
    }

    /** After a start, off the UI thread: another WebView than the kept user agent's makes the next start ask again. */
    static void checkUserAgent(Context ctx) {
        SharedPreferences prefs = prefs(ctx);
        String key = webViewKey();
        if (key == null || !key.equals(prefs.getString("userAgentOf", null))) prefs.edit().remove("userAgent").apply();
    }

    private static String webViewKey() {
        PackageInfo p = WebView.getCurrentWebViewPackage();
        return p == null ? null : p.packageName + " " + p.versionName + " " + p.lastUpdateTime + " " + Build.FINGERPRINT;
    }

    private static SharedPreferences prefs(Context ctx) { return ctx.getSharedPreferences("boot", Context.MODE_PRIVATE); }

    /** False: a Boot loads the WebView, which works only while the UI thread is not waiting for it. */
    public static boolean withoutWebView(Context ctx) {
        return CookieStore.isOwn(ctx) && prefs(ctx).getString("userAgent", null) != null;
    }

    /** The game view's size when the window was last like this (a description of it), {width, height}; or null. */
    public static int[] lastLayout(Context ctx, String window) {
        SharedPreferences prefs = prefs(ctx);
        return window.equals(prefs.getString("window", null)) ? new int[] {prefs.getInt("viewWidth", 1), prefs.getInt("viewHeight", 1)} : null;
    }

    public static void keepLayout(Context ctx, String window, int width, int height) {
        prefs(ctx).edit().putString("window", window).putInt("viewWidth", width).putInt("viewHeight", height).apply();
    }

    void saveCookies(String json) { CookieStore.save(ctx, json); }

    private static JSONObject switches(String json) {
        try {
            return new JSONObject(json);
        } catch (JSONException e) {
            // measuring with switches that were not applied gives wrong numbers: say so
            Log.e(TAG, "dyart_diag is not a JSON object, ignored: " + e.getMessage());
            return null;
        }
    }
}
