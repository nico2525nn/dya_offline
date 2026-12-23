// SPDX-License-Identifier: GPL-3.0-or-later
package jp.dya.offline;

import android.content.Context;
import android.util.Log;

import org.json.JSONArray;
import org.json.JSONException;
import org.json.JSONObject;

import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.InterruptedIOException;
import java.io.OutputStream;
import java.net.HttpURLConnection;
import java.net.URL;
import java.nio.charset.StandardCharsets;
import java.security.MessageDigest;
import java.security.NoSuchAlgorithmException;
import java.util.ArrayList;
import java.util.Iterator;
import java.util.List;
import java.util.Locale;

/**
 * Downloads the game and the manual from the official site into app-private
 * storage, then applies assets/setup/patches.json to them.
 *
 * Nothing from the site is shipped inside the APK. A run builds a complete copy
 * in a staging folder and only then swaps it in. The swap keeps the previous copy
 * until the new one is in place, and recover() finishes or undoes a swap that was
 * cut short by a crash or a kill. Runs are serialised per process.
 */
final class SiteSync {

    interface Listener {
        void onProgress(int done, int total);
    }

    private static final String TAG = "DYAOffline";

    /** One lock for the whole process, so two Activities never install at the same time. */
    private static final Object LOCK = new Object();

    static final String GAME_BASE = "https://dya.jp/d11/";
    private static final String MANUAL_BASE = "https://dya.jp/manual/";
    private static final int ATTEMPTS = 3;
    static final String USER_AGENT = "DYAOffline/1.0";

    /** Errors that retrying will not fix (404, HTML where a script was expected, empty file). */
    static final class FatalDownloadException extends IOException {
        FatalDownloadException(String message) {
            super(message);
        }
    }

    private SiteSync() {}

    static File siteDir(Context c) {
        return new File(c.getFilesDir(), "site");
    }

    static File gameDir(Context c) {
        return new File(siteDir(c), "game");
    }

    static File manualDir(Context c) {
        return new File(siteDir(c), "manual");
    }

    private static File previousDir(Context c) {
        return new File(c.getFilesDir(), "site.old");
    }

    private static File stagingDir(Context c) {
        return new File(c.getFilesDir(), "site.tmp");
    }

    /** The installed copy is there but could not be read this time (nothing says it is damaged). */
    static final class UnreadableException extends IOException {
        UnreadableException(IOException cause) {
            super(cause.getMessage(), cause);
        }
    }

    /**
     * The installed copy matches the current patch version. Read-only. A copy that cannot be read
     * is an error, not "not ready": fetching everything again is the user's decision then.
     */
    private static boolean isReady(Context c) throws IOException, JSONException {
        File site = siteDir(c);
        if (!hasCompleteCopy(site)) return false;
        int wanted = readSpec(c).optInt("patchVersion", 0);
        JSONObject ready;
        try {
            ready = readMarker(site);
        } catch (IOException e) {
            throw new UnreadableException(e);
        }
        return ready != null && ready.optInt("patchVersion", -1) == wanted;
    }

    /** Nothing to fetch, patch or repair (a swap cut short): the game can start. Read-only. */
    static boolean isInstalled(Context c) throws IOException, JSONException {
        return !previousDir(c).exists() && isReady(c);
    }

    /** Some complete copy exists, whatever its patch version. Read-only. */
    static boolean hasData(Context c) {
        return hasCompleteCopy(siteDir(c)) || hasCompleteCopy(previousDir(c));
    }

    /**
     * Makes sure a complete, patched copy is installed. Returns at once when the
     * installed copy already matches the patch version, unless force is set.
     * Honours thread interruption: a cancelled run leaves the installed copy alone.
     */
    static void prepare(Context c, boolean force, Listener listener) throws Exception {
        synchronized (LOCK) {
            recover(c);
            if (!force && isReady(c)) {
                return;
            }
            try {
                install(c, listener);
            } catch (Exception e) {
                deleteRecursively(stagingDir(c));   // a failed run leaves nothing behind (the copy in use stays)
                throw e;
            }
        }
    }

    /** Finishes or undoes a swap that a crash or a kill cut short. Call under LOCK. */
    private static void recover(Context c) throws IOException {
        File previous = previousDir(c);
        if (!previous.exists()) {
            return;
        }
        if (hasCompleteCopy(siteDir(c))) {
            // The new copy is in place; the old one is only garbage now.
            deleteRecursively(previous);
        } else {
            // The swap stopped before the new copy arrived: put the old one back.
            deleteRecursively(siteDir(c));
            if (!previous.renameTo(siteDir(c))) {
                throw new IOException("could not restore the previous site files");
            }
        }
    }

    private static void install(Context c, Listener listener) throws Exception {
        JSONObject spec = readSpec(c);
        List<String> gameFiles = readList(c, "setup/game-files.txt");
        List<String> manualFiles = readList(c, "setup/manual-files.txt");
        int total = gameFiles.size() + manualFiles.size();

        File staging = stagingDir(c);
        deleteRecursively(staging);
        File stagedGame = new File(staging, "game");
        File stagedManual = new File(staging, "manual");

        int done = 0;
        listener.onProgress(done, total);
        JSONObject origin = new JSONObject();   // what the site served, for UpdateCheck
        for (String rel : gameFiles) {
            checkInterrupted();
            String[] validators = download(GAME_BASE + rel, new File(stagedGame, rel), rel);
            if (UpdateCheck.PAGE.equals(rel)) {
                origin.put("pageSha256", sha256(new File(stagedGame, rel)));
            } else if (UpdateCheck.SCRIPT.equals(rel)) {
                origin.put("scriptEtag", validators[0]);
                origin.put("scriptLastModified", validators[1]);
            }
            listener.onProgress(++done, total);
        }
        for (String rel : manualFiles) {
            checkInterrupted();
            download(MANUAL_BASE + rel, new File(stagedManual, rel), rel);
            listener.onProgress(++done, total);
        }

        JSONObject files = spec.getJSONObject("files");
        List<String> skipped = new ArrayList<>();
        Iterator<String> names = files.keys();
        while (names.hasNext()) {
            checkInterrupted();
            String name = names.next();
            File target = new File(stagedGame, name);
            String text = readFile(target);
            text = PatchEngine.apply(text, files.getJSONArray(name), name, skipped);
            writeFile(target, text);
        }

        JSONObject ready = new JSONObject();
        ready.put("patchVersion", spec.optInt("patchVersion", 0));
        ready.put("files", total);
        ready.put("origin", origin);
        ready.put("skipped", new JSONArray(skipped));
        writeFile(new File(staging, "ready.json"), ready.toString());

        // Swap: current -> previous, staging -> current, then drop previous.
        File site = siteDir(c);
        File previous = previousDir(c);
        deleteRecursively(previous);
        if (site.exists() && !site.renameTo(previous)) {
            throw new IOException("could not move the current site files aside");
        }
        if (!staging.renameTo(site)) {
            if (previous.exists()) {
                previous.renameTo(site);
            }
            throw new IOException("could not install the site files");
        }
        deleteRecursively(previous);
    }

    /** Returns the response's ETag and Last-Modified (either may be null). */
    private static String[] download(String url, File dest, String rel) throws IOException {
        IOException last = null;
        for (int attempt = 1; attempt <= ATTEMPTS; attempt++) {
            checkInterrupted();
            HttpURLConnection conn = null;
            try {
                conn = (HttpURLConnection) new URL(url).openConnection();
                conn.setConnectTimeout(15000);
                conn.setReadTimeout(30000);
                conn.setRequestProperty("User-Agent", USER_AGENT);
                int code = conn.getResponseCode();
                if (code >= 400 && code < 500) {
                    throw new FatalDownloadException("HTTP " + code + " for " + rel);
                }
                if (code != HttpURLConnection.HTTP_OK) {
                    throw new IOException("HTTP " + code + " for " + rel);
                }
                boolean wantsHtml = rel.endsWith(".html") || rel.endsWith(".htm");
                String type = conn.getContentType();
                if (!wantsHtml && type != null && type.toLowerCase(Locale.ROOT).startsWith("text/html")) {
                    throw new FatalDownloadException("got an HTML page instead of " + rel);
                }
                File parent = dest.getParentFile();
                if (parent != null && !parent.isDirectory() && !parent.mkdirs()) {
                    throw new IOException("cannot create " + parent);
                }
                long bytes = 0;
                try (InputStream in = conn.getInputStream();
                     OutputStream out = new FileOutputStream(dest)) {
                    byte[] buf = new byte[32 * 1024];
                    int n;
                    while ((n = in.read(buf)) > 0) {
                        checkInterrupted();
                        out.write(buf, 0, n);
                        bytes += n;
                    }
                }
                if (bytes == 0) {
                    throw new FatalDownloadException("empty file " + rel);
                }
                return new String[] {conn.getHeaderField("ETag"), conn.getHeaderField("Last-Modified")};
            } catch (FatalDownloadException | InterruptedIOException e) {
                throw e;
            } catch (IOException e) {
                last = e;
            } finally {
                if (conn != null) {
                    conn.disconnect();
                }
            }
        }
        throw last != null ? last : new IOException("download failed: " + rel);
    }

    private static void checkInterrupted() throws InterruptedIOException {
        if (Thread.currentThread().isInterrupted()) {
            throw new InterruptedIOException("cancelled");
        }
    }

    /** The installed copy's ready.json, or null if there is none (or it is damaged). */
    static JSONObject readyInfo(Context c) throws IOException {
        File site = siteDir(c);
        return hasCompleteCopy(site) ? readMarker(site) : null;
    }

    /** ready.json, or null when its contents are damaged (the copy is then installed again). */
    private static JSONObject readMarker(File site) throws IOException {
        try {
            return new JSONObject(readFile(new File(site, "ready.json")));
        } catch (JSONException e) {
            Log.w(TAG, "ready.json is damaged", e);
            return null;
        }
    }

    static String sha256(byte[] data) {
        try {
            byte[] d = MessageDigest.getInstance("SHA-256").digest(data);
            StringBuilder sb = new StringBuilder();
            for (byte b : d) sb.append(String.format(Locale.ROOT, "%02x", b));
            return sb.toString();
        } catch (NoSuchAlgorithmException e) {
            throw new IllegalStateException(e);
        }
    }

    private static String sha256(File f) throws IOException {
        try (InputStream in = new FileInputStream(f)) {
            return sha256(StoredFiles.readAll(in));
        }
    }

    private static boolean hasCompleteCopy(File site) {
        return new File(site, "ready.json").isFile() && new File(site, "game/m.html").isFile();
    }

    private static JSONObject readSpec(Context c) throws IOException, JSONException {
        return new JSONObject(readAsset(c, "setup/patches.json"));
    }

    private static List<String> readList(Context c, String asset) throws IOException {
        List<String> out = new ArrayList<>();
        for (String line : readAsset(c, asset).split("\n")) {
            String t = line.trim();
            if (!t.isEmpty()) {
                out.add(t);
            }
        }
        return out;
    }

    private static String readAsset(Context c, String path) throws IOException {
        try (InputStream in = c.getAssets().open(path)) {
            return readAll(in);
        }
    }

    static String readFile(File f) throws IOException {
        try (InputStream in = new FileInputStream(f)) {
            return readAll(in);
        }
    }

    private static String readAll(InputStream in) throws IOException {
        return new String(StoredFiles.readAll(in), StandardCharsets.UTF_8);
    }

    private static void writeFile(File f, String text) throws IOException {
        File parent = f.getParentFile();
        if (parent != null && !parent.isDirectory() && !parent.mkdirs()) {
            throw new IOException("cannot create " + parent);
        }
        try (OutputStream out = new FileOutputStream(f)) {
            out.write(text.getBytes(StandardCharsets.UTF_8));
        }
    }

    private static void deleteRecursively(File f) {
        if (f.isDirectory()) {
            File[] children = f.listFiles();
            if (children != null) {
                for (File child : children) {
                    deleteRecursively(child);
                }
            }
        }
        //noinspection ResultOfMethodCallIgnored
        f.delete();
    }
}
