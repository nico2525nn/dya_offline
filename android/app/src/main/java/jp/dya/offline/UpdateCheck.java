// SPDX-License-Identifier: GPL-3.0-or-later
package jp.dya.offline;

import android.content.Context;

import org.json.JSONObject;

import java.io.File;
import java.io.IOException;
import java.io.InputStream;
import java.net.HttpURLConnection;
import java.net.URL;
import java.nio.charset.StandardCharsets;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

/**
 * Tells whether the official site has a newer game than the stored copy, without downloading the
 * game: m.html (about 4 KB) is fetched and compared with the one stored at the last fetch, and
 * dya.js is asked for with its validators (ETag / Last-Modified, a one-byte range), so an
 * unchanged script costs a few hundred bytes. Nothing is changed on the device; the user decides
 * whether to fetch again (SiteSync with force).
 */
final class UpdateCheck {

    static final String PAGE = "m.html";
    static final String SCRIPT = "dya.js";

    private static final Pattern SCRIPT_VERSION = Pattern.compile("src=\"dya\\.js\\?v=([^\"&]+)\"");
    private static final int MAX_PAGE = 256 * 1024;

    private UpdateCheck() {}

    /**
     * Network; call off the UI thread. Returns a key for the newer site version (the same key for
     * the same remote version, so a dismissed prompt is not repeated), or null when the stored copy
     * is current or there is no way to tell.
     */
    static String newerVersion(Context c) throws IOException {
        JSONObject ready = SiteSync.readyInfo(c);
        if (ready == null) return null;
        byte[] page = fetchPage(SiteSync.GAME_BASE + PAGE);
        String pageSha = SiteSync.sha256(page);
        JSONObject origin = ready.optJSONObject("origin");
        if (origin != null && origin.has("pageSha256")) {
            if (!pageSha.equals(origin.optString("pageSha256"))) return pageSha;
            // the same m.html: the script may still have changed without a new ?v=
            String script = changedScript(SiteSync.GAME_BASE + SCRIPT,
                    origin.isNull("scriptEtag") ? null : origin.optString("scriptEtag", null),
                    origin.isNull("scriptLastModified") ? null : origin.optString("scriptLastModified", null));
            return script != null ? pageSha + "|" + script : null;
        }
        // A copy fetched before the fingerprint was kept: compare the dya.js?v= of the two pages.
        String remote = scriptVersion(new String(page, StandardCharsets.UTF_8));
        String local;
        try {
            local = scriptVersion(SiteSync.readFile(new File(SiteSync.gameDir(c), PAGE)));
        } catch (IOException e) {
            return null;
        }
        if (remote == null || local == null || remote.equals(local)) return null;
        return pageSha;
    }

    static String scriptVersion(String html) {
        Matcher m = SCRIPT_VERSION.matcher(html);
        return m.find() ? m.group(1) : null;
    }

    private static HttpURLConnection open(String url) throws IOException {
        HttpURLConnection conn = (HttpURLConnection) new URL(url).openConnection();
        conn.setConnectTimeout(10000);
        conn.setReadTimeout(15000);
        conn.setUseCaches(false);
        conn.setInstanceFollowRedirects(false);
        conn.setRequestProperty("User-Agent", SiteSync.USER_AGENT);
        return conn;
    }

    private static byte[] fetchPage(String url) throws IOException {
        HttpURLConnection conn = open(url);
        try {
            int code = conn.getResponseCode();
            if (code != HttpURLConnection.HTTP_OK) throw new IOException("HTTP " + code + " for " + PAGE);
            try (InputStream in = conn.getInputStream()) {
                byte[] data = SiteSync.readBytes(in);
                if (data.length == 0 || data.length > MAX_PAGE) throw new IOException("unexpected " + PAGE);
                return data;
            }
        } finally {
            conn.disconnect();
        }
    }

    /** The script's current validators ("etag|last-modified") if it changed, else null. */
    private static String changedScript(String url, String etag, String lastModified) throws IOException {
        if (etag == null && lastModified == null) return null;   // nothing to compare with
        HttpURLConnection conn = open(url);
        try {
            if (etag != null) conn.setRequestProperty("If-None-Match", etag);
            if (lastModified != null) conn.setRequestProperty("If-Modified-Since", lastModified);
            conn.setRequestProperty("Range", "bytes=0-0");   // headers are what matters
            int code = conn.getResponseCode();
            if (code == HttpURLConnection.HTTP_NOT_MODIFIED) return null;
            if (code != HttpURLConnection.HTTP_OK && code != HttpURLConnection.HTTP_PARTIAL) {
                throw new IOException("HTTP " + code + " for " + SCRIPT);
            }
            String e = conn.getHeaderField("ETag"), lm = conn.getHeaderField("Last-Modified");
            boolean same = (etag == null || etag.equals(e)) && (lastModified == null || lastModified.equals(lm));
            return same ? null : e + "|" + lm;
        } finally {
            conn.disconnect();   // the (at most one byte) body is not read
        }
    }
}
