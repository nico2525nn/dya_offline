// SPDX-License-Identifier: GPL-3.0-or-later
package jp.dya.offline.rt;

import android.content.Context;
import android.content.SharedPreferences;
import android.content.pm.PackageInfo;
import android.os.Build;
import android.util.Log;
import android.webkit.WebSettings;
import android.webkit.WebView;

import org.json.JSONException;
import org.json.JSONObject;

import java.util.Locale;

/**
 * What the page sees of the device (viewport, user agent, language, network) and the cookie jar.
 */
public final class Boot {

    private static final String TAG = "DYART";

    final String userAgent;
    /** For the prelude. */
    final String json;
    /** V8's worker threads (the "v8workers" switch); 0: V8 decides. */
    final int v8Workers;
    final CookieJar cookies;

    static String acceptLanguage() {
        Locale l = Locale.getDefault();
        String tag = l.toLanguageTag();
        return l.getLanguage().equals(tag) ? tag : tag + "," + l.getLanguage() + ";q=0.9";
    }

    /**
     * The WebView's user agent. Asking the WebView loads it (20 to 30 MB that stay), so the answer is kept until
     * the WebView or the system is another one.
     */
    private static String userAgent(Context ctx) {
        PackageInfo webView = WebView.getCurrentWebViewPackage();
        String key = Build.FINGERPRINT + "|" + (webView != null ? webView.packageName + "|" + webView.versionName : "");
        SharedPreferences p = ctx.getSharedPreferences("webview_facts", Context.MODE_PRIVATE);
        String known = p.getString("userAgent", null);
        if (known != null && key.equals(p.getString("userAgentOf", null))) return known;
        String ua = WebSettings.getDefaultUserAgent(ctx);
        p.edit().putString("userAgent", ua).putString("userAgentOf", key).apply();
        return ua;
    }

    /**
     * widthPx/heightPx: the view size in device pixels. url: the m.html URL to open (with its query and
     * fragment); null for the plain page. diagJson: measurement switches (am start --es dyart_diag '{...}',
     * debuggable builds), or null.
     */
    public Boot(Context ctx, int widthPx, int heightPx, boolean online, boolean debug, String url, String diagJson) {
        float density = ctx.getResources().getDisplayMetrics().density;
        userAgent = userAgent(ctx);
        cookies = new CookieJar(ctx);
        JSONObject diag = debug && diagJson != null ? switches(diagJson) : null;
        v8Workers = diag != null ? diag.optInt("v8workers", 0) : 0;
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
            if (diag != null) o.put("diag", diag);
            o.put("cpus", Runtime.getRuntime().availableProcessors());
            o.put("platform", Build.SUPPORTED_ABIS.length > 0 && Build.SUPPORTED_ABIS[0].startsWith("x86") ? "Linux x86_64" : "Linux armv8l");
            o.put("cookies", cookies.load().toString());
        } catch (JSONException e) {
            throw new IllegalStateException(e);
        }
        json = o.toString();
    }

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
